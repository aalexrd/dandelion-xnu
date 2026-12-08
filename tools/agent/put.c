/*
 * Phone side helper, sent as part of an agent job:
 *   put <file> <path>   install a copy of <file> at <path> (a new inode: a signed
 *                       library must not be overwritten in place)
 *   put -rm <path>      remove a file
 *   put -kill <name>    kill the processes of that name (launchd restarts them)
 *   put -cat <path>     print a file
 *   put -ls <dir>       list a directory (size and name)
 *   put -mobile <prog>  run a program as the "mobile" user, as the UI daemons do
 *   put -sync x         write everything out to storage
 *
 * An installed file is flushed before put returns: what is only in memory is
 * gone when the phone is powered off for fastboot (it came back as 0 bytes).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int proc_listallpids(void *buffer, int buffersize);	/* libproc */
int proc_name(int pid, void *buffer, uint32_t buffersize);

int main(int argc, char **argv)
{
	static char buf[65536];
	char tmp[1024], *slash;
	long total = 0;
	ssize_t n;

	if (argc != 3)
		return 2;
	if (strcmp(argv[1], "-rm") == 0) {
		if (unlink(argv[2]) != 0 && errno != ENOENT) {
			perror(argv[2]);
			return 1;
		}
		return 0;
	}
	if (strcmp(argv[1], "-sync") == 0) {
		sync();
		sleep(3);
		return 0;
	}
	if (strcmp(argv[1], "-cat") == 0) {
		int fd = open(argv[2], O_RDONLY);

		if (fd < 0) {
			perror(argv[2]);
			return 1;
		}
		while ((n = read(fd, buf, sizeof(buf))) > 0)
			write(1, buf, (size_t)n);
		return 0;
	}
	if (strcmp(argv[1], "-ls") == 0) {
		DIR *d = opendir(argv[2]);
		struct dirent *e;
		struct stat st;

		if (d == NULL) {
			perror(argv[2]);
			return 1;
		}
		while ((e = readdir(d)) != NULL) {
			snprintf(tmp, sizeof(tmp), "%s/%s", argv[2], e->d_name);
			if (e->d_name[0] != '.' && stat(tmp, &st) == 0)
				printf("%lld %s\n", (long long)st.st_size, e->d_name);
		}
		closedir(d);
		return 0;
	}
	if (strcmp(argv[1], "-mobile") == 0) {
		/* the job directory is closed to others: run a copy */
		if (setgid(501) != 0 || setuid(501) != 0) {
			perror("mobile");
			return 1;
		}
		execl(argv[2], argv[2], (char *)NULL);
		perror(argv[2]);
		return 1;
	}
	if (strcmp(argv[1], "-kill") == 0) {
		static int pids[4096];
		int count = proc_listallpids(pids, sizeof(pids)), killed = 0;

		for (int i = 0; i < count; i++) {
			char name[64] = "";

			if (proc_name(pids[i], name, sizeof(name)) > 0 && strcmp(name, argv[2]) == 0 &&
			    kill(pids[i], SIGKILL) == 0) {
				printf("killed %s[%d]\n", name, pids[i]);
				killed++;
			}
		}
		return killed ? 0 : 1;
	}
	snprintf(tmp, sizeof(tmp), "%s", argv[2]);
	if ((slash = strrchr(tmp, '/')) != NULL && slash != tmp) {
		*slash = 0;
		mkdir(tmp, 0755);
	}
	snprintf(tmp, sizeof(tmp), "%s.new", argv[2]);
	unlink(tmp);
	struct stat st;
	int in = -1, out = -1, moved = 0;

	/* A file of the job (./name) is thrown away after: move it, if it can be. */
	if (strncmp(argv[1], "./", 2) == 0 && stat(argv[1], &st) == 0 && S_ISREG(st.st_mode)) {
		if (rename(argv[1], tmp) == 0) {
			total = st.st_size;
			moved = 1;
		} else if (errno != EXDEV) {
			perror("rename");
			return 1;
		}
	}
	if (!moved) {
		in = open(argv[1], O_RDONLY);
		out = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0755);
		if (in < 0 || out < 0) {
			perror("open");
			return 1;
		}
		while ((n = read(in, buf, sizeof(buf))) > 0) {
			if (write(out, buf, (size_t)n) != n) {
				perror("write");
				return 1;
			}
			total += n;
		}
		if (n < 0 || close(out) != 0) {
			perror("write");
			return 1;
		}
		close(in);
	}
	int fd = open(tmp, O_RDONLY);

	if (fd < 0 || (fcntl(fd, F_FULLFSYNC) != 0 && fsync(fd) != 0)) {
		perror("fsync");
		return 1;
	}
	close(fd);
	if (rename(tmp, argv[2]) != 0) {
		perror(argv[2]);
		return 1;
	}
	sync();
	printf("%s: %ld bytes\n", argv[2], total);
	return 0;
}
