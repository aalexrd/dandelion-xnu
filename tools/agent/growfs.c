// Grow the mounted HFS+ root to the partition size minus a tail the kernel
// uses (msdclog: last 1 MiB + 1 sector; DMA write self-test: 2 MiB before the
// end). Without "go" it only prints what it would do.
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ioccom.h>
#include <sys/mount.h>
#include <unistd.h>

#define DKIOCGETBLOCKSIZE _IOR('d', 24, uint32_t)
#define DKIOCGETBLOCKCOUNT _IOR('d', 25, uint64_t)
#define HFSIOC_RESIZE_VOLUME _IOW('h', 2, uint64_t)
int fsctl(const char *, unsigned long, void *, unsigned int);

static uint64_t show(const char *tag)
{
	struct statfs f;
	if (statfs("/", &f)) { perror("statfs"); return 0; }
	printf("%s: blocks=%llu bsize=%u (%.2f GiB) free=%.2f GiB\n", tag, f.f_blocks, f.f_bsize,
	    f.f_blocks * (double)f.f_bsize / (1 << 30), f.f_bfree * (double)f.f_bsize / (1 << 30));
	return f.f_blocks * f.f_bsize;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	int fd = open("/dev/rmsdcroot0", O_RDONLY);
	uint32_t ss = 0; uint64_t n = 0;
	if (fd < 0 || ioctl(fd, DKIOCGETBLOCKSIZE, &ss) || ioctl(fd, DKIOCGETBLOCKCOUNT, &n)) { perror("device"); return 1; }
	close(fd);
	uint64_t part = n * ss, want = (part - (8 << 20)) & ~4095ULL;
	uint64_t cur = show("before");
	printf("partition=%llu bytes, new size=%llu bytes (%.2f GiB)\n", part, want, want / (double)(1 << 30));
	if (!cur || want <= cur || argc < 2 || strcmp(argv[1], "go"))
		return 0;
	if (fsctl("/", HFSIOC_RESIZE_VOLUME, &want, 0)) { printf("resize: %s\n", strerror(errno)); return 1; }
	printf("resize: ok\n");
	sync();
	show("after");
	return 0;
}
