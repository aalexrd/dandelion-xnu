/*
 * Development agent for the bring-up phone: a LaunchDaemon (root) that asks a
 * server on the developer's PC for a test job over TCP, runs it and streams the
 * output back. It executes whatever the server sends, so every job must carry
 * HMAC-SHA256(key, nonce || job) made with the key installed next to it, with a
 * fresh nonce per connection. Development images only.
 *
 *   /usr/local/dandelion/agent       this program
 *   /usr/local/dandelion/agent-key   shared secret
 *   /usr/local/dandelion/agent-conf  "host port" lines, tried in turn
 *
 * With /dev/dandelion-usb (kernel boot-arg dusb=1) the same protocol also runs
 * over the cable: the agent speaks usbmux (usbmux.c) and listens on
 * 127.0.0.1:8766, which server.py --usb reaches through the PC's usbmuxd.
 *
 * server -> "NONE\n" or "JOB <id>\n" {"ARG <text>\n" | "FILE <name> <size>\n" bytes}
 *           "END <hex hmac>\n"
 * The built-in argv[0] "klog" sends the kernel message buffer.
 */
#include <CommonCrypto/CommonHMAC.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int proc_kmsgbuf(void *buffer, uint32_t buffersize);	/* libsystem_kernel */

#ifndef HOME_DIR	/* overridden for host testing */
#define HOME_DIR	"/usr/local/dandelion"
#define JOB_DIR		"/private/var/tmp/dandelion-job"
#endif
#define MAX_JOB		(64u << 20)
#define MAX_ARGS	32
#define MAX_FILES	32
#define POLL_SECONDS	5
#define USB_DEVICE	"/dev/dandelion-usb"
#define USB_PORT	8766
#define TYPE_PORT	8767	/* stands in for lockdownd's on USB */

int usbmux_run(const char *device);			/* usbmux.c */

static char key[256];
static size_t key_len;

struct reader {
	int fd;
	CCHmacContext mac;
};

static int read_all(int fd, void *buf, size_t n)
{
	char *p = buf;

	while (n) {
		ssize_t r = read(fd, p, n);

		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return -1;
		}
		p += r;
		n -= (size_t)r;
	}
	return 0;
}

static void write_all(int fd, const void *buf, size_t n)
{
	const char *p = buf;

	while (n) {
		ssize_t r = write(fd, p, n);

		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return;
		}
		p += r;
		n -= (size_t)r;
	}
}

static int read_line(int fd, char *line, size_t size)
{
	size_t n = 0;

	while (n + 1 < size) {
		if (read_all(fd, line + n, 1) != 0)
			return -1;
		if (line[n] == '\n') {
			line[n] = 0;
			return 0;
		}
		n++;
	}
	return -1;
}

static void hex(const unsigned char *in, size_t n, char *out)
{
	for (size_t i = 0; i < n; i++)
		sprintf(out + 2 * i, "%02x", in[i]);
}

static int safe_name(const char *s)
{
	return s[0] && s[0] != '.' && strchr(s, '/') == NULL && strlen(s) < 128;
}

static void clear_job_dir(void)
{
	/* jobs are flat directories */
	char path[512];
	struct dirent_name { char name[128]; } names[MAX_FILES];
	FILE *list = fopen(JOB_DIR "/.files", "r");
	int n = 0;

	if (list) {
		while (n < MAX_FILES && fgets(names[n].name, sizeof(names[n].name), list)) {
			names[n].name[strcspn(names[n].name, "\n")] = 0;
			n++;
		}
		fclose(list);
	}
	for (int i = 0; i < n; i++) {
		snprintf(path, sizeof(path), JOB_DIR "/%s", names[i].name);
		unlink(path);
	}
	unlink(JOB_DIR "/.files");
	mkdir(JOB_DIR, 0700);
}

static void send_klog(int sock)
{
	int size = 0, n;
	size_t len = sizeof(size);
	char *buf;

	/* kern.msgbuf is only the size of the ring; proc_kmsgbuf reads it */
	if (sysctlbyname("kern.msgbuf", &size, &len, NULL, 0) != 0 || size <= 0 ||
	    (buf = malloc(size)) == NULL) {
		dprintf(sock, "kern.msgbuf: %s\n", strerror(errno));
		return;
	}
	n = proc_kmsgbuf(buf, size);
	if (n <= 0) {
		dprintf(sock, "proc_kmsgbuf: %s\n", strerror(errno));
	} else {
		int out = 0;

		for (int i = 0; i < n; i++)	/* the ring holds NULs */
			if (buf[i])
				buf[out++] = buf[i];
		write_all(sock, buf, out);
	}
	free(buf);
}

static void send_msdc_stats(int sock)
{
	char buf[2048];
	size_t len = sizeof(buf);

	if (sysctlbyname("kern.dandelion_msdc", buf, &len, NULL, 0) != 0) {
		dprintf(sock, "kern.dandelion_msdc: %s\n", strerror(errno));
		return;
	}
	if (len > 0 && buf[len - 1] == '\0')
		len--;
	write_all(sock, buf, len);
	write_all(sock, "\n", 1);
}

static double elapsed_sec(const struct timespec *t0, const struct timespec *t1)
{
	double dt = (double)(t1->tv_sec - t0->tv_sec) + (double)(t1->tv_nsec - t0->tv_nsec) / 1e9;
	return dt > 0.0 ? dt : 1e-6;
}

static int bench_write_file(const char *path, const uint8_t *buf, size_t chunk_sz, size_t total,
			    int nocache, double *wr_dt, double *sync_dt)
{
	struct timespec t0 = { 0 }, t1 = { 0 }, t2 = { 0 };
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

	if (fd < 0)
		return -1;
	if (nocache && fcntl(fd, F_NOCACHE, 1) < 0) {
		close(fd);
		return -1;
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (size_t done = 0; done < total;) {
		size_t n = total - done < chunk_sz ? total - done : chunk_sz;
		ssize_t w = write(fd, buf, n);
		if (w <= 0) {
			close(fd);
			return -1;
		}
		done += (size_t)w;
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	if (fcntl(fd, F_FULLFSYNC) < 0) {
		close(fd);
		return -1;
	}
	clock_gettime(CLOCK_MONOTONIC, &t2);
	close(fd);
	*wr_dt = elapsed_sec(&t0, &t1);
	*sync_dt = elapsed_sec(&t1, &t2);
	return 0;
}

static void run_emmcbench(int sock, int mb)
{
	const size_t chunk_sz = 256 * 1024;
	size_t total = (size_t)mb << 20;
	const char *path = JOB_DIR "/.emmcbench.tmp";
	uint8_t *buf = malloc(chunk_sz);
	double wr_dt = 0, sync_dt = 0, rd_dt = 0;

	if (!buf) {
		dprintf(sock, "emmcbench: malloc failed\n");
		return;
	}
	uint32_t *w = (uint32_t *)(void *)buf;
	for (size_t i = 0; i < chunk_sz / 4; i++)
		w[i] = 0x5a3c0001u + (uint32_t)i * 0x9e3779b9u;
	uint32_t want_first = w[0], want_last = w[chunk_sz / 4 - 1];

	dprintf(sock, "[before]\n");
	send_msdc_stats(sock);
	unlink(path);

	if (bench_write_file(path, buf, chunk_sz, total, 0, &wr_dt, &sync_dt) == 0) {
		double mib = (double)total / (1024.0 * 1024.0);
		dprintf(sock, "[buf_wr] %.2f MB in %.2f s (%.2f MB/s), fullfsync %.0f ms, combined %.2f MB/s\n",
		    mib, wr_dt, mib / wr_dt, sync_dt * 1000.0, mib / (wr_dt + sync_dt));
	} else {
		dprintf(sock, "[buf_wr] failed: %s\n", strerror(errno));
	}

	int rfd = open(path, O_RDONLY);
	if (rfd >= 0) {
		struct timespec r0 = { 0 }, r1 = { 0 };
		size_t bad = 0, done = 0;

		fcntl(rfd, F_NOCACHE, 1);
		clock_gettime(CLOCK_MONOTONIC, &r0);
		while (done < total) {
			memset(buf, 0, chunk_sz);
			size_t got = 0;
			while (got < chunk_sz && done + got < total) {
				ssize_t n = read(rfd, buf + got, chunk_sz - got);
				if (n <= 0)
					break;
				got += (size_t)n;
			}
			if (got == 0)
				break;
			if (got == chunk_sz && (w[0] != want_first || w[chunk_sz / 4 - 1] != want_last))
				bad++;
			done += got;
		}
		clock_gettime(CLOCK_MONOTONIC, &r1);
		close(rfd);
		rd_dt = elapsed_sec(&r0, &r1);
		double mib = (double)done / (1024.0 * 1024.0);
		dprintf(sock, "[nocache_rd] %.2f MB in %.2f s (%.2f MB/s), mismatch %zu\n",
		    mib, rd_dt, mib / rd_dt, bad);
	} else {
		dprintf(sock, "[nocache_rd] open failed: %s\n", strerror(errno));
	}

	if (bench_write_file(path, buf, chunk_sz, total, 1, &wr_dt, &sync_dt) == 0) {
		double mib = (double)total / (1024.0 * 1024.0);
		dprintf(sock, "[nocache_wr] %.2f MB in %.2f s (%.2f MB/s), fullfsync %.0f ms, combined %.2f MB/s\n",
		    mib, wr_dt, mib / wr_dt, sync_dt * 1000.0, mib / (wr_dt + sync_dt));
	} else {
		dprintf(sock, "[nocache_wr] failed: %s\n", strerror(errno));
	}

	unlink(path);
	free(buf);
	dprintf(sock, "[after]\n");
	send_msdc_stats(sock);
}

/* run argv in the job directory, forwarding its output as it arrives */
static void run(int sock, char **argv)
{
	char *env[] = {
		"PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1",
		"PATH=" JOB_DIR ":/usr/bin:/bin:/usr/sbin:/sbin",
		"HOME=" JOB_DIR, "TMPDIR=" JOB_DIR, "MESA_VK_ABORT_ON_DEVICE_LOSS=0", NULL
	};
	posix_spawn_file_actions_t fa;
	int out[2], status = 0, rc, timeout = 180;
	time_t start = time(NULL);
	char buf[4096];
	pid_t pid;

	if (pipe(out) != 0)
		return;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, out[1], 1);
	posix_spawn_file_actions_adddup2(&fa, out[1], 2);
	posix_spawn_file_actions_addclose(&fa, out[0]);
	posix_spawn_file_actions_addclose(&fa, sock);
	if (chdir(JOB_DIR) != 0)
		return;
	rc = posix_spawn(&pid, argv[0], &fa, NULL, argv, env);
	posix_spawn_file_actions_destroy(&fa);
	close(out[1]);
	if (rc != 0) {
		dprintf(sock, "spawn %s: %s\n", argv[0], strerror(rc));
		close(out[0]);
		return;
	}
	for (;;) {
		struct pollfd p = { out[0], POLLIN, 0 };

		if (poll(&p, 1, 1000) > 0) {
			ssize_t n = read(out[0], buf, sizeof(buf));

			if (n <= 0)
				break;
			write_all(sock, buf, (size_t)n);
		}
		if (time(NULL) - start > timeout) {
			dprintf(sock, "\n[timeout after %d s, killing]\n", timeout);
			kill(pid, SIGKILL);
			break;
		}
	}
	close(out[0]);
	/* a process stuck in the kernel must not hang the agent */
	for (int i = 0; i < 50; i++) {
		if (waitpid(pid, &status, WNOHANG) == pid) {
			if (WIFSIGNALED(status))
				dprintf(sock, "\n[killed by signal %d]\n", WTERMSIG(status));
			else
				dprintf(sock, "\n[exit %d]\n", WEXITSTATUS(status));
			return;
		}
		usleep(100000);
	}
	dprintf(sock, "\n[process %d does not exit]\n", pid);
}

/*
 * Write a file of the job as it arrives: launchd kills the agent above 6 MB, so
 * nothing is held in memory. It is not executable until the job is verified.
 */
static int receive_file(int sock, const char *name, size_t size, CCHmacContext *mac)
{
	static char chunk[256 * 1024];
	char path[512];
	int fd = -1;
	int sink = strcmp(name, "_sink") == 0;

	if (!sink) {
		snprintf(path, sizeof(path), JOB_DIR "/%s", name);
		unlink(path);	/* a new inode: old code signatures stay cached */
		fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
		if (fd < 0) {
			dprintf(sock, "%s: %s\n", path, strerror(errno));
			return -1;
		}
	}
	while (size) {
		size_t n = size < sizeof(chunk) ? size : sizeof(chunk);

		if (read_all(sock, chunk, n) != 0)
			break;
		if (fd >= 0 && write(fd, chunk, n) != (ssize_t)n)
			break;
		CCHmacUpdate(mac, chunk, n);
		size -= n;
	}
	if (fd >= 0)
		close(fd);
	return size ? -1 : 0;
}

/* receive one job, verify it, then run it */
static void serve(int sock, const char *nonce)
{
	static char args[MAX_ARGS][512];
	char *argv[MAX_ARGS + 1], line[600], id[128] = "", want[65], path[512];
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];
	char files[MAX_FILES][128];
	int nargs = 0, nfiles = 0, verified = 0, diff = 0;
	size_t total = 0;
	struct timespec t0 = { 0 }, t1 = { 0 };
	CCHmacContext mac;

	CCHmacInit(&mac, kCCHmacAlgSHA256, key, key_len);
	CCHmacUpdate(&mac, nonce, strlen(nonce));
	if (read_line(sock, line, sizeof(line)) != 0 || strncmp(line, "JOB ", 4) != 0)
		return;
	strlcpy(id, line + 4, sizeof(id));
	clear_job_dir();
	FILE *list = fopen(JOB_DIR "/.files", "w");
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		size_t len = strlen(line);

		if (strncmp(line, "END ", 4) == 0)
			break;
		CCHmacUpdate(&mac, line, len);
		CCHmacUpdate(&mac, "\n", 1);
		if (strncmp(line, "ARG ", 4) == 0 && nargs < MAX_ARGS) {
			strlcpy(args[nargs], line + 4, sizeof(args[0]));
			argv[nargs] = args[nargs];
			nargs++;
		} else if (strncmp(line, "FILE ", 5) == 0 && nfiles < MAX_FILES) {
			unsigned long size;

			if (sscanf(line + 5, "%127s %lu", files[nfiles], &size) != 2 ||
			    !safe_name(files[nfiles]) || size > MAX_JOB - total)
				goto out;
			total += size;
			int sink = strcmp(files[nfiles], "_sink") == 0;
			if (!sink && list) {	/* before writing: a partial file is cleared too */
				fprintf(list, "%s\n", files[nfiles]);
				fflush(list);
			}
			if (receive_file(sock, files[nfiles], size, &mac) != 0)
				goto out;
			if (!sink)
				nfiles++;
		} else if (strncmp(line, "JOB ", 4) != 0) {
			goto out;
		}
		if (read_line(sock, line, sizeof(line)) != 0)
			goto out;
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	CCHmacFinal(&mac, digest);
	hex(digest, sizeof(digest), want);
	if (strlen(line + 4) != 64)
		goto out;
	for (int i = 0; i < 64; i++)
		diff |= line[4 + i] ^ want[i];
	verified = diff == 0;
	if (!verified || nargs == 0) {
		dprintf(sock, "[job refused: bad signature or no command]\n");
		goto out;
	}

	argv[nargs] = NULL;
	dprintf(sock, "[running %s]\n", id);
	if (total >= 256 * 1024) {
		double dt = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
		if (dt <= 0.0) dt = 1e-6;
		dprintf(sock, "[rx %zu bytes in %.2f s (%.2f MB/s)]\n",
		    total, dt, (double)total / (1024.0 * 1024.0) / dt);
	}
	printf("DANDELION AGENT: running %s\n", id);
	if (strcmp(argv[0], "klog") == 0) {
		send_klog(sock);
		goto out;
	}
	if (strcmp(argv[0], "msdc") == 0) {
		send_msdc_stats(sock);
		goto out;
	}
	if (strcmp(argv[0], "emmcbench") == 0) {
		int mb = nargs > 1 ? atoi(argv[1]) : 16;
		if (mb < 1)
			mb = 1;
		else if (mb > 64)
			mb = 64;
		run_emmcbench(sock, mb);
		goto out;
	}
	if (strcmp(argv[0], "usbtx") == 0) {
		static char zbuf[64 * 1024];
		unsigned long want_tx = nargs > 1 ? strtoul(argv[1], NULL, 10) : (4u << 20);
		struct timespec tx0 = { 0 }, tx1 = { 0 };

		if (want_tx > MAX_JOB)
			want_tx = MAX_JOB;
		clock_gettime(CLOCK_MONOTONIC, &tx0);
		unsigned long left = want_tx;
		while (left) {
			size_t n = left < sizeof(zbuf) ? left : sizeof(zbuf);
			write_all(sock, zbuf, n);
			left -= n;
		}
		clock_gettime(CLOCK_MONOTONIC, &tx1);
		double tdt = (double)(tx1.tv_sec - tx0.tv_sec) + (double)(tx1.tv_nsec - tx0.tv_nsec) / 1e9;
		if (tdt <= 0.0) tdt = 1e-6;
		dprintf(sock, "\n[tx %lu bytes in %.2f s (%.2f MB/s)]\n",
		    want_tx, tdt, (double)want_tx / (1024.0 * 1024.0) / tdt);
		goto out;
	}
	if (list)
		fclose(list);	/* the job must not inherit it */
	list = NULL;
	for (int i = 0; i < nfiles; i++) {
		snprintf(path, sizeof(path), JOB_DIR "/%s", files[i]);
		chmod(path, 0755);
	}
	run(sock, argv);
out:
	if (list)
		fclose(list);
	if (!verified)
		for (int i = 0; i < nfiles; i++) {
			snprintf(path, sizeof(path), JOB_DIR "/%s", files[i]);
			unlink(path);
		}
}

/* one connection to the PC, over either link: greet, then take one job */
static void session(int sock)
{
	static pthread_mutex_t one_job = PTHREAD_MUTEX_INITIALIZER;
	struct timeval boot = { 0 }, tv = { 30, 0 };
	size_t len = sizeof(boot);
	unsigned char raw[16];
	char nonce[33];
	int on = 1, bufsz = 262144;

	setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
	setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
	setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	fcntl(sock, F_SETFD, FD_CLOEXEC);
	pthread_mutex_lock(&one_job);	/* one job directory */
	sysctlbyname("kern.boottime", &boot, &len, NULL, 0);
	arc4random_buf(raw, sizeof(raw));
	hex(raw, sizeof(raw), nonce);
	dprintf(sock, "DAGENT1 %s %ld\n", nonce, (long)boot.tv_sec);
	serve(sock, nonce);
	pthread_mutex_unlock(&one_job);
}

static void *usb_mux_thread(void *unused)
{
	usbmux_run(USB_DEVICE);
	return unused;
}

static int listen_loopback(int port)
{
	struct sockaddr_in sin = {
		.sin_len = sizeof(sin), .sin_family = AF_INET, .sin_port = htons(port),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
	};
	int on = 1, l = socket(AF_INET, SOCK_STREAM, 0);

	fcntl(l, F_SETFD, FD_CLOEXEC);
	setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	while (bind(l, (struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(l, 4) != 0)
		sleep(POLL_SECONDS);
	return l;
}

static void *usb_listen_thread(void *unused)
{
	int l = listen_loopback(USB_PORT);

	for (;;) {
		int sock = accept(l, NULL, NULL);

		if (sock < 0) {
			sleep(1);
			continue;
		}
		session(sock);
		close(sock);
	}
	return unused;
}

/*
 * usbmuxd shows a device only after asking its lockdownd what it is. Anything
 * but "com.apple.mobile.lockdown" is listed at once, with no pairing.
 */
static void *usb_type_thread(void *unused)
{
	static const char reply[] =
	    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>"
	    "<key>Request</key><string>QueryType</string><key>Result</key><string>Success</string>"
	    "<key>Type</key><string>com.dandelion.agent</string></dict></plist>\n";
	int l = listen_loopback(TYPE_PORT);

	for (;;) {
		int sock = accept(l, NULL, NULL), on = 1;
		struct timeval tv = { 5, 0 };
		char request[2048];
		uint32_t size;

		if (sock < 0) {
			sleep(1);
			continue;
		}
		fcntl(sock, F_SETFD, FD_CLOEXEC);
		setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		while (recv(sock, &size, 4, MSG_WAITALL) == 4 && ntohl(size) <= sizeof(request) &&
		    recv(sock, request, ntohl(size), MSG_WAITALL) == (ssize_t)ntohl(size)) {
			size = htonl(sizeof(reply) - 1);
			if (write(sock, &size, 4) != 4 || write(sock, reply, sizeof(reply) - 1) < 0)
				break;
		}
		close(sock);
	}
	return unused;
}

static void start_usb(void)
{
	pthread_t mux, in, type;

	if (access(USB_DEVICE, F_OK) != 0)
		return;
	if (pthread_create(&in, NULL, usb_listen_thread, NULL) != 0 ||
	    pthread_create(&type, NULL, usb_type_thread, NULL) != 0 ||
	    pthread_create(&mux, NULL, usb_mux_thread, NULL) != 0)
		printf("DANDELION AGENT: no USB threads\n");
	else
		printf("DANDELION AGENT: also on USB\n");
}

static int dial(const char *host, const char *port)
{
	struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res, *a;
	struct timeval tv = { 30, 0 };
	int sock = -1;

	if (getaddrinfo(host, port, &hints, &res) != 0)
		return -1;
	for (a = res; a; a = a->ai_next) {
		int on = 1;

		sock = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
		if (sock < 0)
			continue;
		setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		int cto = 5;
		setsockopt(sock, IPPROTO_TCP, TCP_CONNECTIONTIMEOUT, &cto, sizeof(cto));
		if (connect(sock, a->ai_addr, a->ai_addrlen) == 0)
			break;
		close(sock);
		sock = -1;
	}
	freeaddrinfo(res);
	return sock;
}

int main(void)
{
	FILE *f = fopen(HOME_DIR "/agent-key", "r");

	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	if (f == NULL || (key_len = fread(key, 1, sizeof(key), f)) < 32) {
		printf("DANDELION AGENT: no key, exiting\n");
		return 0;
	}
	fclose(f);
	printf("DANDELION AGENT: started\n");
	start_usb();

	for (;;) {
		char host[256], port[16], line[300];
		int sock = -1;

		f = fopen(HOME_DIR "/agent-conf", "r");
		while (f && sock < 0 && fgets(line, sizeof(line), f))
			if (sscanf(line, "%255s %15s", host, port) == 2)
				sock = dial(host, port);
		if (f)
			fclose(f);
		if (sock >= 0) {
			session(sock);
			close(sock);
		}
		sleep(POLL_SECONDS);
	}
}
