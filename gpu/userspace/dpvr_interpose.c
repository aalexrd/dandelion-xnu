/*
 * Linked into the driver image only: its own references to these libc names
 * bind here (two-level namespace), the rest of the process is unaffected.
 * Build with -fvisibility=hidden so nothing is exported.
 */
#include <fcntl.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dpvr_shim.h"

#define HIDDEN __attribute__((visibility("hidden")))

HIDDEN int open(const char *path, int flags, ...)
{
	mode_t mode = 0;

	if (flags & O_CREAT) {
		va_list ap;

		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
	}
	return dpvr_open(path, flags, mode);
}

HIDDEN int ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	void *arg;

	va_start(ap, request);
	arg = va_arg(ap, void *);
	va_end(ap);
	return dpvr_ioctl(fd, request, arg);
}

HIDDEN int fcntl(int fd, int cmd, ...)
{
	va_list ap;
	long arg;

	va_start(ap, cmd);
	arg = va_arg(ap, long);
	va_end(ap);
	return dpvr_fcntl(fd, cmd, arg);
}

HIDDEN int close(int fd) { return dpvr_close(fd); }
HIDDEN int access(const char *path, int amode) { return dpvr_access(path, amode); }
HIDDEN int stat(const char *path, struct stat *st) { return dpvr_stat(path, st); }
HIDDEN int poll(struct pollfd *fds, nfds_t nfds, int timeout) { return dpvr_poll(fds, nfds, timeout); }
HIDDEN int munmap(void *addr, size_t len) { return dpvr_munmap(addr, len); }
HIDDEN void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
	return dpvr_mmap(addr, len, prot, flags, fd, offset);
}
