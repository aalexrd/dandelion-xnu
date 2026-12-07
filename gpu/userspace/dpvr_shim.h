/* The Linux calls img-pvr makes on the PowerVR device, on top of DandelionPVR. */
#ifndef DPVR_SHIM_H
#define DPVR_SHIM_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

int dpvr_open(const char *path, int flags, mode_t mode);
int dpvr_close(int fd);
int dpvr_access(const char *path, int amode);
int dpvr_stat(const char *path, struct stat *st);
int dpvr_ioctl(int fd, unsigned long request, void *arg);
int dpvr_fcntl(int fd, int cmd, long arg);
int dpvr_poll(struct pollfd *fds, nfds_t nfds, int timeout);
void *dpvr_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset);
int dpvr_munmap(void *addr, size_t len);

/* same layout as drmVersion in xf86drm.h */
struct dpvr_drm_version {
	int version_major, version_minor, version_patchlevel;
	int name_len;
	char *name;
	int date_len;
	char *date;
	int desc_len;
	char *desc;
};

#endif
