/*
 * img-pvr's winsys expects a DRM render node, /dev/pvr_sync, sync file
 * descriptors and mmap of PMR handles. This provides them from the DandelionPVR
 * IOKit service, so the driver sources need no changes.
 *
 * Fake descriptors never reach the kernel's file table:
 *   DEVICE_BASE + n               render node (one IOKit connection each)
 *   DANDELION_PVR_TIMELINE_BASE   timelines (open of /dev/pvr_sync)
 *   DANDELION_PVR_FENCE_BASE      fences (also returned by job kicks)
 *
 * Not provided: display nodes, dumb buffers, PRIME/dma-buf, placed mappings.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "dpvr_shim.h"
#include "dandelion_pvr_abi.h"
#include "surface_fd.h"

/* IOKit, declared here: the iOS SDK does not ship its headers */
typedef unsigned int dpvr_port_t;
extern void *IOServiceMatching(const char *name);
extern dpvr_port_t IOServiceGetMatchingService(dpvr_port_t main_port, void *matching);
extern int IOServiceOpen(dpvr_port_t service, dpvr_port_t task, uint32_t type, dpvr_port_t *connect);
extern int IOServiceClose(dpvr_port_t connect);
extern int IOObjectRelease(dpvr_port_t object);
extern int IOConnectCallMethod(dpvr_port_t connect, uint32_t selector,
    const uint64_t *in, uint32_t in_count, const void *in_struct, size_t in_struct_size,
    uint64_t *out, uint32_t *out_count, void *out_struct, size_t *out_struct_size);
extern dpvr_port_t mach_task_self_;

#define DEVICE_BASE	0x50000000
#define MAX_DEVICES	16
#define MAX_MAPS	8192

/*
 * The kernel and the GPU heaps use 4 KiB pages (Cortex-A53), whatever iOS tells
 * a program. The driver is built with the same value (build-mesa-ios.sh).
 */
#define DPVR_PAGE_SIZE	4096u

#define RENDER_NODE	"/dev/dri/renderD128"
#define SYNC_NODE	"/dev/pvr_sync"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static dpvr_port_t devices[MAX_DEVICES];
static int newest = -1;
static int timeline_owner[256];		/* device index + 1 */
static struct {
	void *addr;
	int dev;
} maps[MAX_MAPS];

#define REAL(name, type) \
	static __typeof__(type) real_##name; \
	if (!real_##name) \
		real_##name = (__typeof__(type))dlsym(RTLD_NEXT, #name)

static int is_device(int fd)
{
	return fd >= DEVICE_BASE && fd < DEVICE_BASE + MAX_DEVICES && devices[fd - DEVICE_BASE];
}

static int is_fence(int fd)
{
	return fd >= DANDELION_PVR_FENCE_BASE && fd < DANDELION_PVR_TIMELINE_BASE;
}

static int is_timeline(int fd)
{
	return fd >= DANDELION_PVR_TIMELINE_BASE && fd < DANDELION_PVR_TIMELINE_BASE + 256;
}

static int fail(int err)
{
	errno = err;
	return -1;
}

static int call(dpvr_port_t conn, uint32_t selector, const uint64_t *in, uint32_t in_count,
    uint64_t *out, uint32_t out_count)
{
	uint32_t count = out_count;

	return IOConnectCallMethod(conn, selector, in, in_count, NULL, 0, out, &count, NULL, NULL);
}

static dpvr_port_t service_open(void)
{
	dpvr_port_t service, conn = 0;
	uint64_t info[2] = { 0, 0 };

	service = IOServiceGetMatchingService(0, IOServiceMatching(DANDELION_PVR_SERVICE));
	if (!service)
		return 0;
	if (IOServiceOpen(service, mach_task_self_, 0, &conn) != 0)
		conn = 0;
	IOObjectRelease(service);
	if (conn && (call(conn, kDandelionPVRInfo, NULL, 0, info, 2) != 0 ||
	    info[0] != DANDELION_PVR_ABI)) {
		IOServiceClose(conn);
		conn = 0;
	}
	return conn;
}

/*
 * A fence belongs to the connection whose job created it, which we do not see;
 * try each open one. Returns 0 on the first that accepts the call.
 */
static int fence_call(uint32_t selector, const uint64_t *in, uint32_t in_count,
    uint64_t *out, uint32_t out_count)
{
	int i;

	for (i = 0; i < MAX_DEVICES; i++) {
		if (!devices[i] || call(devices[i], selector, in, in_count, out, out_count) != 0)
			continue;
		/* wait reports an unknown fence as state 2 */
		if (selector == kDandelionPVRFenceWait && out[0] == 2)
			continue;
		return 0;
	}
	return -1;
}

int dpvr_open(const char *path, int flags, mode_t mode)
{
	REAL(open, int (*)(const char *, int, ...));
	uint64_t out = 0;
	int i, fd = -1;

	if (strcmp(path, RENDER_NODE) == 0) {
		dpvr_port_t conn = service_open();

		if (!conn)
			return fail(ENOENT);
		pthread_mutex_lock(&lock);
		for (i = 0; i < MAX_DEVICES && devices[i]; i++)
			;
		if (i < MAX_DEVICES) {
			devices[i] = conn;
			newest = i;
			fd = DEVICE_BASE + i;
		}
		pthread_mutex_unlock(&lock);
		if (fd < 0) {
			IOServiceClose(conn);
			return fail(EMFILE);
		}
		return fd;
	}
	if (strcmp(path, SYNC_NODE) == 0) {
		/* Linux timelines are not tied to a device; ours go to the newest one */
		pthread_mutex_lock(&lock);
		if (newest >= 0 && call(devices[newest], kDandelionPVRTimelineCreate,
		    NULL, 0, &out, 1) == 0 && is_timeline((int)out)) {
			fd = (int)out;
			timeline_owner[fd - DANDELION_PVR_TIMELINE_BASE] = newest + 1;
		}
		pthread_mutex_unlock(&lock);
		return fd >= 0 ? fd : fail(ENODEV);
	}
	return real_open(path, flags, mode);
}

int dpvr_close(int fd)
{
	REAL(close, int (*)(int));
	uint64_t in = (uint64_t)fd;
	int i;

	if (is_fence(fd))
		return fence_call(kDandelionPVRFenceClose, &in, 1, NULL, 0) ? fail(EBADF) : 0;
	if (is_timeline(fd)) {
		i = fd - DANDELION_PVR_TIMELINE_BASE;
		pthread_mutex_lock(&lock);
		if (timeline_owner[i] && devices[timeline_owner[i] - 1])
			call(devices[timeline_owner[i] - 1], kDandelionPVRTimelineDestroy,
			    &in, 1, NULL, 0);
		timeline_owner[i] = 0;
		pthread_mutex_unlock(&lock);
		return 0;
	}
	if (is_device(fd)) {
		dpvr_port_t conn;

		pthread_mutex_lock(&lock);
		i = fd - DEVICE_BASE;
		conn = devices[i];
		devices[i] = 0;
		if (newest == i)
			for (newest = MAX_DEVICES - 1; newest >= 0 && !devices[newest]; newest--)
				;
		/* the kernel drops the connection's timelines and mappings */
		for (int t = 0; t < 256; t++)
			if (timeline_owner[t] == i + 1)
				timeline_owner[t] = 0;
		for (int m = 0; m < MAX_MAPS; m++)
			if (maps[m].addr && maps[m].dev == i)
				maps[m].addr = NULL;
		pthread_mutex_unlock(&lock);
		IOServiceClose(conn);
		return 0;
	}
	return real_close(fd);
}

int dpvr_access(const char *path, int amode)
{
	REAL(access, int (*)(const char *, int));
	dpvr_port_t conn;

	if (strcmp(path, RENDER_NODE) != 0)
		return real_access(path, amode);
	conn = service_open();
	if (!conn)
		return fail(ENOENT);
	IOServiceClose(conn);
	return 0;
}

int dpvr_stat(const char *path, struct stat *st)
{
	REAL(stat, int (*)(const char *, struct stat *));

	if (strcmp(path, RENDER_NODE) != 0)
		return real_stat(path, st);
	memset(st, 0, sizeof(*st));
	st->st_mode = S_IFCHR | 0666;
	st->st_rdev = makedev(226, 128);
	return 0;
}

/* the sync_file ioctls of util/libsync.h, matched on group and number */
struct merge_data {
	char name[32];
	int32_t fd2, fence;
	uint32_t flags, pad;
};

int dpvr_ioctl(int fd, unsigned long request, void *arg)
{
	REAL(ioctl, int (*)(int, unsigned long, ...));
	unsigned int group = (request >> 8) & 0xff, nr = request & 0xff;

	if (is_fence(fd)) {
		if (group == '>' && nr == 3) {
			struct merge_data *m = arg;
			uint64_t in[2] = { (uint64_t)fd, (uint64_t)m->fd2 }, out = 0;

			if (fence_call(kDandelionPVRFenceMerge, in, 2, &out, 1) != 0)
				return fail(EINVAL);
			m->fence = (int32_t)out;
			return 0;
		}
		if (group == '>' && nr == 4) {
			/* struct sync_file_info: report no per-fence entries */
			memset(arg, 0, 56);
			return 0;
		}
		return fail(ENOTTY);
	}
	if (is_timeline(fd))
		return (group == 'W' && nr == 5) ? 0 : fail(ENOTTY);	/* force software */
	if (is_device(fd))
		return fail(ENOTTY);	/* services commands arrive through drmIoctl */
	return real_ioctl(fd, request, arg);
}

int dpvr_fcntl(int fd, int cmd, long arg)
{
	REAL(fcntl, int (*)(int, int, ...));
	uint64_t in = (uint64_t)fd, out = 0;

	if (is_fence(fd)) {
		if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC)
			return fence_call(kDandelionPVRFenceDup, &in, 1, &out, 1) ?
			       fail(EBADF) : (int)out;
		return 0;	/* close-on-exec flags mean nothing here */
	}
	if (is_device(fd) || is_timeline(fd))
		return (cmd == F_GETFD || cmd == F_SETFD) ? 0 : fail(EINVAL);
	return real_fcntl(fd, cmd, arg);
}

int dpvr_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
	REAL(poll, int (*)(struct pollfd *, nfds_t, int));
	uint64_t in[2], out = 1;
	long long left = timeout;

	/* only sync_wait() polls fences, one at a time */
	if (nfds != 1 || !is_fence(fds[0].fd))
		return real_poll(fds, nfds, timeout);

	in[0] = (uint64_t)fds[0].fd;
	for (;;) {
		/* the kernel bounds one wait to 10 s */
		in[1] = (left < 0 || left > 10000) ? 10000 : (uint64_t)left;
		if (fence_call(kDandelionPVRFenceWait, in, 2, &out, 1) != 0)
			out = 2;
		if (out != 1)
			break;
		if (left >= 0 && (left -= (long long)in[1]) <= 0) {
			fds[0].revents = 0;
			return 0;
		}
	}
	fds[0].revents = out == 0 ? POLLIN : POLLERR;
	return 1;
}

void *dpvr_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
	REAL(mmap, void *(*)(void *, size_t, int, int, int, off_t));
	uint64_t in, out[2] = { 0, 0 };
	int dev, i, slot = -1;

	if (!is_device(fd)) {
		/* a reservation placed over one of our mappings drops it first */
		if ((flags & MAP_FIXED) && addr)
			dpvr_munmap(addr, 0);
		return real_mmap(addr, len, prot, flags, fd, offset);
	}
	if (flags & MAP_FIXED) {
		errno = ENOTSUP;
		return MAP_FAILED;
	}
	dev = fd - DEVICE_BASE;
	in = (uint64_t)offset / DPVR_PAGE_SIZE;	/* offset = handle * page size */

	pthread_mutex_lock(&lock);
	for (i = 0; i < MAX_MAPS && slot < 0; i++)
		if (!maps[i].addr)
			slot = i;
	if (slot >= 0 && call(devices[dev], kDandelionPVRMap, &in, 1, out, 2) == 0 && out[1] >= len) {
		maps[slot].addr = (void *)(uintptr_t)out[0];
		maps[slot].dev = dev;
	} else {
		slot = -1;
	}
	pthread_mutex_unlock(&lock);
	if (slot < 0) {
		errno = ENOMEM;
		return MAP_FAILED;
	}
	return maps[slot].addr;
}

int dpvr_munmap(void *addr, size_t len)
{
	REAL(munmap, int (*)(void *, size_t));
	uint64_t in = (uint64_t)(uintptr_t)addr;
	int i;

	pthread_mutex_lock(&lock);
	for (i = 0; i < MAX_MAPS; i++) {
		if (maps[i].addr == addr && addr) {
			maps[i].addr = NULL;
			call(devices[maps[i].dev], kDandelionPVRUnmap, &in, 1, NULL, 0);
			pthread_mutex_unlock(&lock);
			return 0;
		}
	}
	pthread_mutex_unlock(&lock);
	return len ? real_munmap(addr, len) : 0;
}

/* ---- the parts of libdrm the driver uses --------------------------------- */

struct dpvr_drm_version *drmGetVersion(int fd)
{
	static char name[] = "pvr", date[] = "0", desc[] = "DandelionPVR";
	struct dpvr_drm_version *v;

	if (!is_device(fd) || !(v = calloc(1, sizeof(*v))))
		return NULL;
	v->version_major = 1;
	v->version_minor = 11;
	v->name = name;
	v->name_len = sizeof(name) - 1;
	v->date = date;
	v->date_len = sizeof(date) - 1;
	v->desc = desc;
	v->desc_len = sizeof(desc) - 1;
	return v;
}

void drmFreeVersion(struct dpvr_drm_version *v)
{
	free(v);
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
	uint64_t err = 0;
	uint32_t count = 1;
	struct dandelion_pvr_bridge local;
	void *input = NULL;

	/* DRM_IOCTL_SRVKM_CMD; its struct matches dandelion_pvr_bridge */
	if (!is_device(fd) || ((request >> 8) & 0xff) != 'd' || (request & 0xff) != 0x40)
		return fail(ENOTTY);
	local = *(struct dandelion_pvr_bridge *)arg;
	/* DDK 1.11 DMA_BUF import, whose packed input starts with the fd. */
	if (local.bridge_id == 11 && local.func_id == 0 &&
	    local.in_size >= sizeof(int32_t) && local.in_size <= 256) {
		int32_t source_fd;
		struct dandelion_surface_fd surface;

		memcpy(&source_fd, (const void *)(uintptr_t)local.in_ptr, sizeof(source_fd));
		if (pread(source_fd, &surface, sizeof(surface), 0) == sizeof(surface) &&
		    surface.magic == DANDELION_SURFACE_FD_MAGIC && surface.reserved == 0 &&
		    surface.surface_id > 0 && surface.surface_id < DANDELION_SURFACE_ID_LIMIT) {
			input = malloc(local.in_size);
			if (input == NULL)
				return fail(ENOMEM);
			memcpy(input, (const void *)(uintptr_t)local.in_ptr, local.in_size);
			int32_t token = (int32_t)(DANDELION_SURFACE_FD_BASE + surface.surface_id);
			memcpy(input, &token, sizeof(token));
			local.in_ptr = (uintptr_t)input;
		}
	}
	if (IOConnectCallMethod(devices[fd - DEVICE_BASE], kDandelionPVRBridge, NULL, 0,
	    &local, sizeof(local), &err, &count, NULL, NULL) != 0 || err != 0) {
		free(input);
		return fail(EFAULT);
	}
	free(input);
	return 0;
}

/* no enumeration: the driver then opens the render node by path */
int drmGetDevices2(uint32_t flags, void **list, int max) { return 0; }
int drmGetDevice2(int fd, uint32_t flags, void **device) { return -ENODEV; }
void drmFreeDevice(void **device) {}
void drmFreeDevices(void **list, int count) {}
int drmGetCap(int fd, uint64_t cap, uint64_t *value) { return fail(ENOTSUP); }
int drmIsKMS(int fd) { return 0; }
int drmDropMaster(int fd) { return 0; }
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime) { return fail(ENOTSUP); }

/*
 * Referenced by the upstream powervr DRM winsys, which is linked in but never
 * used: the kernel only identifies itself as pvr, the services driver.
 */
int drmPrimeFDToHandle(int fd, int prime, uint32_t *handle) { return fail(ENOTSUP); }
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle) { return fail(ENOTSUP); }
int drmSyncobjDestroy(int fd, uint32_t handle) { return fail(ENOTSUP); }
int drmSyncobjTransfer(int fd, uint32_t dst, uint64_t dst_point, uint32_t src,
		uint64_t src_point, uint32_t flags) { return fail(ENOTSUP); }
void vk_drm_syncobj_finish(void) { abort(); }
void vk_drm_syncobj_get_type(void) { abort(); }
