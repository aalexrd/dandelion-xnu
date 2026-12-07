/*
 * First userspace check, without Mesa: open the service, connect to the
 * services the way img-pvr does and ask for the GPU's BVNC. Needs dgpu=6.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

#include "dpvr_shim.h"
#include "dandelion_pvr_abi.h"

extern int drmIoctl(int fd, unsigned long request, void *arg);

static int bridge(int fd, uint32_t group, uint32_t func, void *in, uint32_t in_size,
    void *out, uint32_t out_size)
{
	struct dandelion_pvr_bridge b = {
		.bridge_id = group, .func_id = func,
		.in_ptr = (uintptr_t)in, .out_ptr = (uintptr_t)out,
		.in_size = in_size, .out_size = out_size,
	};

	return drmIoctl(fd, _IOWR('d', 0x40, struct dandelion_pvr_bridge), &b);
}

int main(void)
{
	struct { uint32_t flags, build_options, version, build; } __attribute__((packed)) in = {
		1u << 5, 0x80002810, 0x0001000b, 5425693
	};
	struct { uint8_t arch; uint32_t caps, pvr_bridges, rgx_bridges, error; }
	    __attribute__((packed)) out = { .error = ~0u };
	struct { char bvnc[24]; uint32_t features; uint8_t units[4]; uint32_t error; }
	    __attribute__((packed)) bvnc = { .error = ~0u };
	uint32_t zero = 0, gone = ~0u;
	int fd, timeline;

	fd = dpvr_open("/dev/dri/renderD128", O_RDWR, 0);
	if (fd < 0) {
		printf("open: %s (service " DANDELION_PVR_SERVICE " missing or refused)\n",
		    strerror(errno));
		return 1;
	}
	if (bridge(fd, 1, 0, &in, sizeof(in), &out, sizeof(out)) != 0 || out.error != 0) {
		printf("connect failed: errno %d, services error %u\n", errno, out.error);
		return 1;
	}
	printf("connected, capability flags 0x%x\n", out.caps);
	if (bridge(fd, 134, 4, &zero, sizeof(zero), &bvnc, sizeof(bvnc)) != 0 || bvnc.error != 0) {
		printf("BVNC query failed: errno %d, services error %u\n", errno, bvnc.error);
		return 1;
	}
	printf("BVNC %.24s\n", bvnc.bvnc);
	timeline = dpvr_open("/dev/pvr_sync", O_RDWR, 0);
	printf("timeline %s\n", timeline >= 0 ? "ok" : "FAILED");
	if (timeline >= 0)
		dpvr_close(timeline);
	bridge(fd, 1, 1, &zero, sizeof(zero), &gone, sizeof(gone));
	dpvr_close(fd);
	return timeline >= 0 && gone == 0 ? 0 : 1;
}
