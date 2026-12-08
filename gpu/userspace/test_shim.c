/* Linux host test of dpvr_shim.c against a fake IOKit. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dpvr_shim.h"
#include "dandelion_pvr_abi.h"
#include "surface_fd.h"

unsigned int mach_task_self_ = 1;
static int opened, closed, waits_left, fences_closed;
static int expected_import_fd = -1;
static char backing[65536];

void *IOServiceMatching(const char *n) { assert(!strcmp(n, DANDELION_PVR_SERVICE)); return (void *)1; }
unsigned int IOServiceGetMatchingService(unsigned int p, void *m) { return 7; }
int IOServiceOpen(unsigned int s, unsigned int t, uint32_t type, unsigned int *c) { *c = 100 + opened++; return 0; }
int IOServiceClose(unsigned int c) { closed++; return 0; }
int IOObjectRelease(unsigned int o) { return 0; }
int IOConnectCallMethod(unsigned int c, uint32_t sel, const uint64_t *in, uint32_t ni,
    const void *is, size_t iss, uint64_t *out, uint32_t *no, void *os, size_t *oss)
{
	switch (sel) {
	case kDandelionPVRBridge: {
		const struct dandelion_pvr_bridge *b = is;

		assert(iss == sizeof(*b));
		if (expected_import_fd >= 0) {
			int32_t input_fd;
			memcpy(&input_fd, (const void *)(uintptr_t)b->in_ptr, sizeof(input_fd));
			assert(input_fd == expected_import_fd);
		}
		out[0] = b->bridge_id == 99 ? 5 : 0;
		return 0;
	}
	case kDandelionPVRMap: out[0] = (uintptr_t)backing; out[1] = sizeof(backing); assert(in[0] == 3); return 0;
	case kDandelionPVRUnmap: assert(in[0] == (uintptr_t)backing); return 0;
	case kDandelionPVRTimelineCreate: out[0] = DANDELION_PVR_TIMELINE_BASE + 2; return 0;
	case kDandelionPVRTimelineDestroy: return 0;
	case kDandelionPVRFenceWait: out[0] = waits_left > 0 ? (waits_left--, 1) : 0; return 0;
	case kDandelionPVRFenceMerge: out[0] = DANDELION_PVR_FENCE_BASE + 9; return 0;
	case kDandelionPVRFenceDup: out[0] = in[0] + 1; return 0;
	case kDandelionPVRFenceClose: fences_closed++; return 0;
	case kDandelionPVRInfo: out[0] = DANDELION_PVR_ABI; out[1] = 14; return 0;
	}
	return -1;
}

extern int drmIoctl(int, unsigned long, void *);
extern struct dpvr_drm_version *drmGetVersion(int);
extern void drmFreeVersion(struct dpvr_drm_version *);

int main(void)
{
	struct dandelion_pvr_bridge b = { .bridge_id = 1 };
	unsigned long cmd = _IOWR('d', 0x40, struct dandelion_pvr_bridge);
	struct pollfd p = { .fd = DANDELION_PVR_FENCE_BASE + 1, .events = POLLIN };
	struct { char name[32]; int fd2, fence; unsigned int flags, pad; } merge = { .fd2 = DANDELION_PVR_FENCE_BASE + 2 };
	struct dpvr_drm_version *v;
	struct stat st;
	void *m;
	int fd, tl, devnull;

	assert(dpvr_access("/dev/dri/renderD128", F_OK) == 0);
	assert(dpvr_stat("/dev/dri/renderD128", &st) == 0 && S_ISCHR(st.st_mode));
	fd = dpvr_open("/dev/dri/renderD128", O_RDWR, 0);
	assert(fd >= 0x50000000);
	v = drmGetVersion(fd);
	assert(v && !strcmp(v->name, "pvr") && v->version_minor == 11);
	drmFreeVersion(v);
	assert(drmIoctl(fd, cmd, &b) == 0);
	{
		char path[] = "/tmp/dpvr-surface-test-XXXXXX";
		struct dandelion_surface_fd surface = {
			.magic = DANDELION_SURFACE_FD_MAGIC,
			.surface_id = 17,
		};
		int surface_fd = mkstemp(path);
		int32_t input_fd = surface_fd;
		assert(surface_fd >= 0);
		unlink(path);
		assert(write(surface_fd, &surface, sizeof(surface)) == sizeof(surface));
		b.bridge_id = 11;
		b.func_id = 0;
		b.in_ptr = (uintptr_t)&input_fd;
		b.in_size = sizeof(input_fd);
		expected_import_fd = DANDELION_SURFACE_FD_BASE + 17;
		assert(drmIoctl(fd, cmd, &b) == 0);
		assert(input_fd == surface_fd);
		surface.magic = 0;
		assert(pwrite(surface_fd, &surface, sizeof(surface), 0) == sizeof(surface));
		expected_import_fd = surface_fd;
		assert(drmIoctl(fd, cmd, &b) == 0);
		expected_import_fd = -1;
		close(surface_fd);
	}
	b.bridge_id = 99;
	assert(drmIoctl(fd, cmd, &b) == -1 && errno == EFAULT);
	tl = dpvr_open("/dev/pvr_sync", O_RDWR, 0);
	assert(tl == DANDELION_PVR_TIMELINE_BASE + 2);
	assert(dpvr_ioctl(tl, _IO('W', 5), NULL) == 0);

	m = dpvr_mmap(NULL, 16384, PROT_READ, MAP_SHARED, fd, (off_t)3 * 4096);
	assert(m == backing);
	assert(dpvr_munmap(m, 16384) == 0);

	waits_left = 2;
	assert(dpvr_poll(&p, 1, -1) == 1 && p.revents == POLLIN);
	waits_left = 5;
	assert(dpvr_poll(&p, 1, 0) == 0);
	waits_left = 0;
	assert(dpvr_ioctl(p.fd, _IOWR('>', 3, merge), &merge) == 0 && merge.fence == DANDELION_PVR_FENCE_BASE + 9);
	assert(dpvr_fcntl(p.fd, F_DUPFD_CLOEXEC, 3) == p.fd + 1);
	assert(dpvr_close(p.fd) == 0 && fences_closed == 1);

	/* ordinary files pass through */
	devnull = dpvr_open("/dev/null", O_RDONLY, 0);
	assert(devnull >= 0 && devnull < 1024 && dpvr_close(devnull) == 0);

	assert(dpvr_close(tl) == 0 && dpvr_close(fd) == 0);
	assert(opened == closed);
	puts("shim test passed");
	return 0;
}
