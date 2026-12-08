/* Verify IOSurface PMR import and lifetime through the PowerVR bridge. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

#include "dpvr_shim.h"
#include "dandelion_pvr_abi.h"
#include "surface_fd.h"

extern int drmIoctl(int fd, unsigned long request, void *arg);

static int bridge(int fd, uint32_t group, uint32_t function, void *input,
    uint32_t input_size, void *output, uint32_t output_size)
{
	struct dandelion_pvr_bridge request = {
		.bridge_id = group, .func_id = function,
		.in_ptr = (uintptr_t)input, .out_ptr = (uintptr_t)output,
		.in_size = input_size, .out_size = output_size,
	};
	return drmIoctl(fd, _IOWR('d', 0x40, struct dandelion_pvr_bridge), &request);
}

static void set_number(CFMutableDictionaryRef dict, CFStringRef key, int number)
{
	CFNumberRef value = CFNumberCreate(NULL, kCFNumberIntType, &number);
	CFDictionarySetValue(dict, key, value);
	CFRelease(value);
}

int main(void)
{
	struct { uint32_t flags, build_options, version, build; } __attribute__((packed)) connect_in = {
		1u << 5, 0x80002810, 0x0001000b, 5425693
	};
	struct { uint8_t arch; uint32_t caps, pvr_bridges, rgx_bridges, error; }
	    __attribute__((packed)) connect_out = { .error = ~0u };
	struct { int32_t fd; uint32_t flags, name_size; uint64_t name; }
	    __attribute__((packed)) import_in = { 0 };
	struct { uint64_t handle, size, alignment; uint32_t error; }
	    __attribute__((packed)) import_out = { .error = ~0u };
	uint32_t error = ~0u;
	int gpu;
	CFMutableDictionaryRef dict;
	IOSurfaceRef surface;

	setvbuf(stdout, NULL, _IONBF, 0);
	gpu = dpvr_open("/dev/dri/renderD128", O_RDWR, 0);
	if (gpu < 0 || bridge(gpu, 1, 0, &connect_in, sizeof(connect_in),
	    &connect_out, sizeof(connect_out)) || connect_out.error) {
		printf("GPU connect failed, errno %d error %u\n", errno, connect_out.error);
		return 1;
	}
	dict = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	set_number(dict, kIOSurfaceWidth, 64);
	set_number(dict, kIOSurfaceHeight, 64);
	set_number(dict, kIOSurfaceBytesPerElement, 4);
	set_number(dict, kIOSurfacePixelFormat, 'BGRA');
	surface = IOSurfaceCreate(dict);
	CFRelease(dict);
	if (!surface) {
		puts("IOSurfaceCreate failed");
		return 1;
	}

	import_in.fd = DANDELION_SURFACE_FD_BASE + IOSurfaceGetID(surface);
	if (bridge(gpu, 11, 0, &import_in, sizeof(import_in), &import_out, sizeof(import_out)) ||
	    import_out.error || !import_out.handle ||
	    import_out.size != IOSurfaceGetAllocSize(surface) || import_out.alignment != 4096) {
		printf("PMR import failed, errno %d error %u size %llu alignment %llu\n",
		    errno, import_out.error, import_out.size, import_out.alignment);
		return 1;
	}
	printf("Imported IOSurface %u, %llu bytes, PMR %#llx\n",
	    IOSurfaceGetID(surface), import_out.size, import_out.handle);
	/* Drop the user's reference while the PMR retains the surface. */
	CFRelease(surface);
	if (bridge(gpu, 6, 7, &import_out.handle, sizeof(import_out.handle),
	    &error, sizeof(error)) || error) {
		printf("PMR release failed, errno %d error %u\n", errno, error);
		return 1;
	}
	dpvr_close(gpu);
	puts("IOSurface PMR import and release passed");
	return 0;
}
