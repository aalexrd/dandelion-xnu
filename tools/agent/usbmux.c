/*
 * The phone's end of usbmux over /dev/dandelion-usb (bsd/dev/dandelion_usb.c):
 * connections the PC's usbmuxd opens are carried to 127.0.0.1:<port>.
 * Problems are printed and kept in /private/var/tmp/dandelion-usbmux.log.
 * Part of the test agent. Adapted from usbmux_relay.c of
 * Yousef13710/IOS-for-Merlinx (MIT).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MUX_LOG "/private/var/tmp/dandelion-usbmux.log"

#define MUX_PROTO_VERSION 0
#define MUX_PROTO_CONTROL 1
#define MUX_PROTO_SETUP   2
#define MUX_PROTO_TCP     6
#define MUX_MAGIC         0xfeedfaceu
#define MUX_TX_MAX        16340 /* 16 + 20 + 16340 = 16376 <= 16384 (mod 512 != 0) */

#define TH_FIN 0x01
#define TH_SYN 0x02
#define TH_RST 0x04
#define TH_PSH 0x08
#define TH_ACK 0x10

struct __attribute__((packed)) mux_hdr {
	uint32_t protocol;
	uint32_t length;
};

struct __attribute__((packed)) mux_v2_hdr {
	uint32_t protocol;
	uint32_t length;
	uint32_t magic;
	uint16_t tx_seq;
	uint16_t rx_seq;
};

struct __attribute__((packed)) mux_ver {
	struct mux_hdr hdr;
	uint32_t major;
	uint32_t minor;
	uint32_t padding;
};

struct __attribute__((packed)) mux_tcp_hdr {
	uint16_t sport;
	uint16_t dport;
	uint32_t seq;
	uint32_t ack;
	uint8_t off;
	uint8_t flags;
	uint16_t win;
	uint16_t csum;
	uint16_t urp;
};

#define MAX_CONNS 32
struct mux_conn {
	int used;
	int fd;
	uint16_t host_port; /* network byte order */
	uint16_t dev_port;  /* network byte order */
	uint32_t seq;       /* host byte order */
	uint32_t ack;       /* host byte order */
	uint32_t id;        /* tells a reused slot from the one before */
};

static struct mux_conn conns[MAX_CONNS];
static uint32_t next_id;
static uint64_t usb_rx_bytes;
static int usb_fd = -1;
static uint16_t dev_tx_seq = 0;
static uint16_t dev_rx_seq = 0;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t usb_wmu = PTHREAD_MUTEX_INITIALIZER;

/* at most 8 lines in 5 s: a broken stream must not flood the log */
static void __attribute__((format(printf, 1, 2)))
mux_log(const char *fmt, ...)
{
	static pthread_mutex_t lmu = PTHREAD_MUTEX_INITIALIZER;
	static time_t window;
	static unsigned lines, dropped;
	char msg[256], out[360];
	struct stat sb;
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);

	pthread_mutex_lock(&lmu);
	time_t now = time(NULL);
	if (now - window >= 5 || now < window) {
		window = now;
		lines = 0;
	}
	if (lines++ >= 8) {
		dropped++;
		pthread_mutex_unlock(&lmu);
		return;
	}
	int n = snprintf(out, sizeof(out), "%ld usbmux: %s (%u lines dropped)\n", (long)now, msg, dropped);
	printf("DANDELION AGENT: %s", out);
	int fd = open(MUX_LOG, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd >= 0) {
		if (fstat(fd, &sb) == 0 && sb.st_size > 128 * 1024) (void)ftruncate(fd, 0);
		(void)write(fd, out, (size_t)n);
		close(fd);
	}
	pthread_mutex_unlock(&lmu);
}

static int
write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, p + off, len - off);
		if (n < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		off += (size_t)n;
	}
	return 0;
}

/* on failure part of the packet may be out: the PC drops it, so say so */
static int
usb_write_pkt(const void *buf, size_t len)
{
	pthread_mutex_lock(&usb_wmu);
	int rc = write_all(usb_fd, buf, len);
	int err = errno;
	pthread_mutex_unlock(&usb_wmu);
	if (rc != 0) mux_log("USB write of a %zu byte packet failed: %s", len, strerror(err));
	return rc;
}

static int
send_tcp(struct mux_conn *c, uint8_t flags, const uint8_t *data, size_t len)
{
	static uint8_t pkt[sizeof(struct mux_v2_hdr) + sizeof(struct mux_tcp_hdr) + MUX_TX_MAX];
	if (len > MUX_TX_MAX) len = MUX_TX_MAX;

	uint32_t seq = c->seq;
	uint32_t ack = c->ack;
	if (flags & (TH_SYN | TH_FIN)) c->seq += 1;
	c->seq += (uint32_t)len;

	pthread_mutex_lock(&usb_wmu);
	struct mux_v2_hdr *mh = (struct mux_v2_hdr *)pkt;
	struct mux_tcp_hdr *th = (struct mux_tcp_hdr *)(pkt + sizeof(*mh));
	uint32_t total = (uint32_t)(sizeof(*mh) + sizeof(*th) + len);

	mh->protocol = htonl(MUX_PROTO_TCP);
	mh->length = htonl(total);
	mh->magic = htonl(MUX_MAGIC);
	mh->tx_seq = htons(dev_tx_seq++);
	mh->rx_seq = htons(dev_rx_seq);
	memset(th, 0, sizeof(*th));
	th->sport = c->dev_port;
	th->dport = c->host_port;
	th->seq = htonl(seq);
	th->ack = htonl(ack);
	th->off = (uint8_t)((sizeof(*th) / 4) << 4);
	th->flags = flags;
	/*
	 * Apple usbmux v2 scales th->win left by 8 bits in usbmuxd (2048 << 8 =
	 * 512 KiB). 65535 advertised 16 MiB, causing usbmuxd to exceed Linux's
	 * 16 MiB usbfs_memory_mb limit (LIBUSB_ERROR_NO_MEM) on large uploads.
	 */
	th->win = htons(2048);
	if (len > 0) {
		memcpy(pkt + sizeof(*mh) + sizeof(*th), data, len);
	}
	int rc = write_all(usb_fd, pkt, total);
	int err = errno;
	pthread_mutex_unlock(&usb_wmu);
	if (rc != 0) mux_log("USB write of a %u byte packet failed: %s", total, strerror(err));
	return rc;
}

static struct mux_conn *
find_conn(uint16_t host_port, uint16_t dev_port)
{
	for (int i = 0; i < MAX_CONNS; i++) {
		if (conns[i].used && conns[i].host_port == host_port && conns[i].dev_port == dev_port) {
			return &conns[i];
		}
	}
	return NULL;
}

static void
close_conn(struct mux_conn *c)
{
	if (c->fd >= 0) close(c->fd);
	memset(c, 0, sizeof(*c));
	c->fd = -1;
}

/* the connection lost data: tell the PC rather than carry on with a hole */
static void
reset_conn(struct mux_conn *c, const char *why)
{
	mux_log("reset connection to port %u: %s", ntohs(c->dev_port), why);
	(void)send_tcp(c, TH_RST | TH_ACK, NULL, 0);
	close_conn(c);
}

static void
handle_usb_pkt(const uint8_t *buf, size_t len)
{
	if (len < sizeof(struct mux_hdr)) return;
	const struct mux_hdr *mh = (const struct mux_hdr *)buf;
	uint32_t proto = ntohl(mh->protocol);

	if (proto == MUX_PROTO_VERSION) {
		pthread_mutex_lock(&mu);
		for (int i = 0; i < MAX_CONNS; i++) {
			if (conns[i].used) close_conn(&conns[i]);
		}
		dev_tx_seq = 0;
		dev_rx_seq = 0;
		pthread_mutex_unlock(&mu);
		struct mux_ver rep;
		memset(&rep, 0, sizeof(rep));
		rep.hdr.protocol = htonl(MUX_PROTO_VERSION);
		rep.hdr.length = htonl(sizeof(rep));
		rep.major = htonl(2);
		rep.minor = htonl(0);
		usb_write_pkt(&rep, sizeof(rep));
		return;
	}
	if (len < sizeof(struct mux_v2_hdr)) return;

	const struct mux_v2_hdr *v2h = (const struct mux_v2_hdr *)buf;
	if (ntohl(v2h->magic) != MUX_MAGIC) {
		mux_log("bad magic %#x (protocol %u, length %zu)", ntohl(v2h->magic), proto, len);
	}
	dev_rx_seq = ntohs(v2h->tx_seq);
	if (proto == MUX_PROTO_SETUP) return;
	if (proto != MUX_PROTO_TCP || len < sizeof(struct mux_v2_hdr) + sizeof(struct mux_tcp_hdr)) {
		return;
	}

	const struct mux_tcp_hdr *th = (const struct mux_tcp_hdr *)(buf + sizeof(*v2h));
	size_t hdr_bytes = (size_t)((th->off >> 4) & 0x0f) * 4;
	if (hdr_bytes < sizeof(*th) || sizeof(*v2h) + hdr_bytes > len) return;

	const uint8_t *payload = buf + sizeof(*v2h) + hdr_bytes;
	size_t plen = len - (sizeof(*v2h) + hdr_bytes);
	uint32_t h_seq = ntohl(th->seq);

	pthread_mutex_lock(&mu);
	struct mux_conn *c = find_conn(th->sport, th->dport);
	if (th->flags & TH_RST) {
		if (c) close_conn(c);
		pthread_mutex_unlock(&mu);
		return;
	}
	if ((th->flags & TH_SYN) && !(th->flags & TH_ACK)) {
		if (c) close_conn(c);
		for (int i = 0; i < MAX_CONNS; i++) {
			if (!conns[i].used) { c = &conns[i]; break; }
		}
		if (!c) {
			pthread_mutex_unlock(&mu);
			return;
		}
		int s = socket(AF_INET, SOCK_STREAM, 0);
		struct sockaddr_in sin;
		memset(&sin, 0, sizeof(sin));
		sin.sin_family = AF_INET;
		sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		/* the pairing service's port: the agent answers it (see agent.c) */
		sin.sin_port = th->dport == htons(62078) ? htons(8767) : th->dport;
		if (s >= 0) (void)fcntl(s, F_SETFD, FD_CLOEXEC);
		if (s < 0 || connect(s, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
			if (s >= 0) close(s);
			struct mux_conn tmp = { .host_port = th->sport, .dev_port = th->dport, .seq = 0, .ack = h_seq + 1 };
			send_tcp(&tmp, TH_RST | TH_ACK, NULL, 0);
			pthread_mutex_unlock(&mu);
			return;
		}
		int one = 1;
		int bufsz = 262144;
		(void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		(void)setsockopt(s, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof(bufsz));
		(void)setsockopt(s, SOL_SOCKET, SO_RCVBUF, &bufsz, sizeof(bufsz));
		/* a program that stops reading must not stop the whole link */
		struct timeval tv = { 60, 0 };
		(void)setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		c->id = ++next_id;
		c->used = 1;
		c->fd = s;
		c->host_port = th->sport;
		c->dev_port = th->dport;
		c->seq = 0;
		c->ack = h_seq + 1;
		send_tcp(c, TH_SYN | TH_ACK, NULL, 0);
		pthread_mutex_unlock(&mu);
		return;
	}
	if (!c) {
		pthread_mutex_unlock(&mu);
		return;
	}
	if (plen > 0) {
		if (h_seq != c->ack) {
			mux_log("port %u: sequence %u, expected %u: data lost or repeated",
			    ntohs(c->dev_port), h_seq, c->ack);
		}
		/*
		 * The write may block until the program reads, and it may be
		 * waiting for us to carry its output: no lock meanwhile. The
		 * duplicate keeps the descriptor ours if the slot is closed.
		 */
		uint32_t id = c->id;
		int fd = fcntl(c->fd, F_DUPFD_CLOEXEC, 0);
		if (fd < 0) {
			reset_conn(c, strerror(errno));
			pthread_mutex_unlock(&mu);
			return;
		}
		pthread_mutex_unlock(&mu);
		int rc = write_all(fd, payload, plen);
		int err = errno;
		close(fd);
		pthread_mutex_lock(&mu);
		if (!c->used || c->id != id) {
			if (rc != 0) mux_log("connection closed, %zu bytes not delivered: %s", plen, strerror(err));
			pthread_mutex_unlock(&mu);
			return;
		}
		if (rc != 0) {
			reset_conn(c, strerror(err));
			pthread_mutex_unlock(&mu);
			return;
		}
		c->ack = h_seq + (uint32_t)plen;
		if (send_tcp(c, TH_ACK, NULL, 0) != 0) {
			reset_conn(c, "ACK not sent");
			pthread_mutex_unlock(&mu);
			return;
		}
	}
	if (th->flags & TH_FIN) {
		c->ack = h_seq + (uint32_t)plen + 1;
		send_tcp(c, TH_FIN | TH_ACK, NULL, 0);
		close_conn(c);
	}
	pthread_mutex_unlock(&mu);
}

/* four buffered bytes as they came, for the log */
static uint32_t
word_at(const uint8_t *buf, size_t len, size_t off)
{
	uint32_t w = 0;

	if (off + sizeof(w) <= len) memcpy(&w, buf + off, sizeof(w));
	return ntohl(w);
}

static void *
usb_reader_thread(void *arg)
{
	(void)arg;
	static uint8_t rxbuf[262144];
	size_t rxoff = 0, rxlen = 0;

	for (;;) {
		ssize_t n = read(usb_fd, rxbuf + rxlen, sizeof(rxbuf) - rxlen);
		if (n == 0) {
			/* the driver: the bus was reset */
			if (rxlen > rxoff) mux_log("bus reset, %zu bytes of a packet dropped", rxlen - rxoff);
			rxoff = rxlen = 0;
			continue;
		}
		if (n < 0) {
			if (errno == EINTR) continue;
			mux_log("USB read: %s", strerror(errno));
			usleep(10000);
			continue;
		}
		rxlen += (size_t)n;
		usb_rx_bytes += (uint64_t)n;
		while (rxlen - rxoff >= sizeof(struct mux_hdr)) {
			struct mux_hdr *mh = (struct mux_hdr *)(rxbuf + rxoff);
			uint32_t pkt_len = ntohl(mh->length);
			uint32_t proto = ntohl(mh->protocol);
			if (pkt_len < sizeof(struct mux_hdr) || pkt_len > 65536 ||
			    (proto != MUX_PROTO_VERSION && proto != MUX_PROTO_CONTROL &&
			    proto != MUX_PROTO_SETUP && proto != MUX_PROTO_TCP)) {
				size_t avail = rxlen - rxoff;
				/* the byte stream is broken: look below this program */
				mux_log("BAD PACKET: protocol %#x length %u, %zu buffered, %llu received, "
				    "bytes %08x %08x %08x %08x", proto, pkt_len, avail,
				    (unsigned long long)usb_rx_bytes,
				    word_at(rxbuf + rxoff, avail, 0), word_at(rxbuf + rxoff, avail, 4),
				    word_at(rxbuf + rxoff, avail, 8), word_at(rxbuf + rxoff, avail, 12));
				pthread_mutex_lock(&mu);
				for (int i = 0; i < MAX_CONNS; i++) {
					if (conns[i].used) reset_conn(&conns[i], "bad packet");
				}
				pthread_mutex_unlock(&mu);
				rxoff = rxlen = 0;
				break;
			}
			if (rxlen - rxoff < pkt_len) break;
			handle_usb_pkt(rxbuf + rxoff, pkt_len);
			rxoff += pkt_len;
		}
		if (rxoff == rxlen) {
			rxoff = rxlen = 0;
		} else if (sizeof(rxbuf) - rxlen < 65536) {
			size_t rem = rxlen - rxoff;
			memmove(rxbuf, rxbuf + rxoff, rem);
			rxoff = 0;
			rxlen = rem;
		}
	}
	return NULL;
}

int
usbmux_run(const char *device)
{
	for (int i = 0; i < MAX_CONNS; i++) conns[i].fd = -1;
	usb_fd = open(device, O_RDWR | O_CLOEXEC);
	if (usb_fd < 0) {
		perror(device);
		return 1;
	}

	pthread_t th;
	if (pthread_create(&th, NULL, usb_reader_thread, NULL) != 0) {
		perror("pthread_create");
		return 1;
	}
	pthread_detach(th);

	for (;;) {
		struct pollfd pfds[MAX_CONNS];
		int idx_map[MAX_CONNS];
		nfds_t nfds = 0;

		pthread_mutex_lock(&mu);
		for (int i = 0; i < MAX_CONNS; i++) {
			if (conns[i].used && conns[i].fd >= 0) {
				pfds[nfds].fd = conns[i].fd;
				pfds[nfds].events = POLLIN;
				idx_map[nfds++] = i;
			}
		}
		pthread_mutex_unlock(&mu);

		if (nfds == 0) {
			usleep(20000);
			continue;
		}
		int prc = poll(pfds, nfds, 20);
		if (prc < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if (prc == 0) continue;
		for (nfds_t p = 0; p < nfds; p++) {
			if (!(pfds[p].revents & (POLLIN | POLLHUP | POLLERR))) continue;
			pthread_mutex_lock(&mu);
			struct mux_conn *c = &conns[idx_map[p]];
			if (!c->used || c->fd != pfds[p].fd) {
				pthread_mutex_unlock(&mu);
				continue;
			}
			static uint8_t tbuf[MUX_TX_MAX];
			/* never block here: the slot's descriptor may be a new one */
			for (int chunk = 0; chunk < 4; chunk++) {
				ssize_t n = recv(c->fd, tbuf, sizeof(tbuf), MSG_DONTWAIT);
				if (n > 0) {
					if (send_tcp(c, TH_ACK, tbuf, (size_t)n) != 0) {
						reset_conn(c, "data not sent");
						break;
					}
					if ((size_t)n < sizeof(tbuf)) break;
				} else {
					if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
						send_tcp(c, TH_FIN | TH_ACK, NULL, 0);
						close_conn(c);
					}
					break;
				}
			}
			pthread_mutex_unlock(&mu);
		}
	}
	return 0;
}
