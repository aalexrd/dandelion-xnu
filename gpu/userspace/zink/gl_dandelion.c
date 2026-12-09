/*
 * What eagl.c (Yousef13710/IOS-for-Merlinx, MIT) asks of the OpenGL ES library
 * behind it, for dandelion: Mesa's Zink over the PowerVR Vulkan driver, through
 * the off-screen interface. Takes the place of its gl_osmesa.c (after it). Built
 * first on the link line, so setup() runs before eagl.c's constructor.
 *
 * An IOSurface can be the GPU's own memory (redwood_gl_surface_texture()): a
 * frame is then copied into it by the GPU, and the CPU does not read it back.
 */
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/sysctl.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "redwood_gl.h"
#include "../surface_fd.h"

#define DIR_GL	"/private/var/dandelion-gl"
#define LOG_GL	"/private/var/tmp/dandelion-gl.log"

#define OSMESA_RGBA			0x1908
#define OSMESA_FORMAT			0x22
#define OSMESA_DEPTH_BITS		0x30
#define OSMESA_STENCIL_BITS		0x31
#define OSMESA_PROFILE			0x33
#define OSMESA_CONTEXT_MAJOR_VERSION	0x36
#define OSMESA_CONTEXT_MINOR_VERSION	0x37
#define OSMESA_ES_PROFILE		0x38
#define GL_UNSIGNED_BYTE		0x1401
#define GL_EXTENSIONS			0x1f03
#define GL_TEXTURE_2D			0x0de1
#define GL_TEXTURE_TILING_EXT		0x9580
#define GL_LINEAR_TILING_EXT		0x9585
#define GL_HANDLE_TYPE_OPAQUE_FD_EXT	0x9586
#define GL_BGRA8_EXT			0x93a1
#define WINDOW				16

typedef struct osmesa_context *OSMesaContext;
extern OSMesaContext OSMesaCreateContextAttribs(const int *attributes, OSMesaContext share);
extern unsigned char OSMesaMakeCurrent(OSMesaContext context, void *buffer, unsigned type, int width, int height);
extern OSMesaContext OSMesaGetCurrentContext(void);
extern void OSMesaDestroyContext(OSMesaContext context);
extern void (*OSMesaGetProcAddress(const char *name))(void);
extern const unsigned char *glGetString(unsigned name);
extern unsigned glGetError(void);
extern void glTexParameteri(unsigned target, unsigned pname, int value);

/*
 * The window server starts before the kernel has the GPU up (dgpu=6, about 35 s
 * after power on), and Mesa does not look for it a second time.
 */
static void
wait_for_gpu(void)
{
	for (unsigned tenths = 0; tenths < 600; tenths += 5) {
		io_service_t gpu = IOServiceGetMatchingService(0, IOServiceMatching("DandelionPVR"));

		if (gpu != 0) {
			IOObjectRelease(gpu);
			dprintf(2, "GPU there after %u.%u s\n", tenths / 10, tenths % 10);
			return;
		}
		usleep(500000);
	}
	dprintf(2, "no GPU after 60 s\n");
}

/*
 * A library that makes the window server crash leaves the phone without a
 * screen. After three starts that did not last, step aside: no context is made
 * and CoreAnimation draws in software. Removing the file arms it again.
 */
#define STARTS	"/private/var/tmp/dandelion-gl.starts"
static int stand_aside;

static void *
survived(void *unused)
{
	sleep(90);
	unlink(STARTS);
	return unused;
}

static void
crash_loop_guard(void)
{
	int fd = open(STARTS, O_WRONLY | O_CREAT | O_APPEND, 0666);
	struct stat st;
	pthread_t thread;

	if (fd < 0) {
		return;
	}
	(void)write(fd, "x", 1);
	stand_aside = fstat(fd, &st) == 0 && st.st_size > 3;
	close(fd);
	if (stand_aside) {
		dprintf(2, "%lld starts that did not last: standing aside, delete %s to try again\n",
		    (long long)st.st_size - 1, STARTS);
	} else if (pthread_create(&thread, NULL, survived, NULL) == 0) {
		pthread_detach(thread);
	}
}

/*
 * CoreAnimation asks surfaces for their colour attachments. Some here have no
 * record shared with the kernel (the pointer at 0x70 of the client structure is
 * empty, 16.7.16) and IOSurface reads through it. Give those an empty one.
 *
 * The call is a direct branch inside the shared cache, out of dyld interposing's
 * reach, so the start of the function is overwritten with a branch to ours. The
 * function only fetches the client structure and tail-calls the client version.
 */
static int (*client_get_bulk)(void *client, void *out, size_t *size);
static Ivar surface_impl;

static int
my_IOSurfaceGetBulkAttachments(IOSurfaceRef surface, void *out, size_t *size)
{
	static unsigned said;
	uint8_t *client;

	if (surface == NULL) {
		return (int)0xe00002c2;		/* kIOReturnBadArgument, as the original */
	}
	client = *(uint8_t **)((uint8_t *)surface + ivar_getOffset(surface_impl));
	if (client != NULL && *(void **)(client + 0x70) == NULL) {
		uint8_t *record = calloc(1, 0x1000);

		if (said++ < 12) {
			dprintf(2, "surface %u (%zu x %zu, format %#x, base %p, pixels %p) has no shared record\n",
			    IOSurfaceGetID(surface), IOSurfaceGetWidth(surface), IOSurfaceGetHeight(surface),
			    (unsigned)IOSurfaceGetPixelFormat(surface), IOSurfaceGetBaseAddress(surface),
			    *(void **)(client + 0x68));
		}
		*(void **)(client + 0x70) = record;
		if (*(void **)(client + 0x78) == NULL) {
			*(void **)(client + 0x78) = record + 0x800;
		}
	}
	return client_get_bulk(client, out, size);
}

/* overwrite the start of a function of the shared cache */
static int
patch(const char *name, const void *code, size_t length)
{
	uint8_t *target = dlsym(RTLD_DEFAULT, name);
	size_t page = (size_t)getpagesize();

	if (target == NULL) {
		dprintf(2, "hook: no %s\n", name);
		return 0;
	}
	vm_address_t start = (vm_address_t)target & ~(page - 1);
	vm_size_t size = (((vm_address_t)target + length + page - 1) & ~(page - 1)) - start;
	kern_return_t kr = vm_protect(mach_task_self(), start, size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);

	if (kr != KERN_SUCCESS) {
		dprintf(2, "hook: %s: vm_protect %d\n", name, kr);
		return 0;
	}
	memcpy(target, code, length);
	kr = vm_protect(mach_task_self(), start, size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	sys_icache_invalidate(target, length);
	dprintf(2, "hook: %s replaced (%d)\n", name, kr);
	return kr == KERN_SUCCESS;
}

/*
 * The GL layer takes its diagnostic switches (glcensus=1, glshaders=1, ...)
 * from the kernel's boot-args. Add the ones in this file, so that trying one
 * does not take a reboot with another image. (build-eagl.sh points the layer's
 * sysctlbyname here.)
 */
#define SWITCHES	"/private/var/dandelion-gl/switches"

int
dandelion_sysctlbyname(const char *name, void *old, size_t *oldlen, void *new, size_t newlen)
{
	size_t room = oldlen != NULL ? *oldlen : 0;
	int ret = sysctlbyname(name, old, oldlen, new, newlen);

	if (ret == 0 && old != NULL && room != 0 && strcmp(name, "kern.bootargs") == 0) {
		size_t used = strnlen(old, *oldlen);
		int fd = open(SWITCHES, O_RDONLY);

		if (fd >= 0 && used + 2 < room) {
			ssize_t n = read(fd, (char *)old + used + 1, room - used - 2);

			if (n > 0) {
				((char *)old)[used] = ' ';
				((char *)old)[used + 1 + n] = 0;
				*oldlen = used + 2 + (size_t)n;
			}
		}
		if (fd >= 0) {
			close(fd);
		}
	}
	return ret;
}

extern void redwood_gl_function_values(void *context, unsigned function, unsigned index,
    size_t components, size_t count, const float *values);

static void (*orig_function_uniform)(void *context, unsigned index, size_t components,
    size_t count, const float *values);

static void
my_function_uniform(void *context, unsigned index, size_t components, size_t count,
    const float *values)
{
	static int logged;

	if (context != NULL) {
		uint8_t *inner = *(uint8_t **)((char *)context + 0x10);

		if (inner != NULL) {
			uint8_t function = inner[0x10];

			if (!logged) {
				logged = 1;
				dprintf(2, "hook: first function_uniform func=%u idx=%u comp=%zu count=%zu\n",
				    function, index, components, count);
			}
			redwood_gl_function_values(context, function, index, components, count, values);
		}
	}
	orig_function_uniform(context, index, components, count, values);
}

static int
is_qc_vtable(uintptr_t cand, const uint8_t *sec_start, unsigned long sec_sz,
    const uint8_t *text, unsigned long text_sz)
{
	uintptr_t text_lo = (uintptr_t)text;
	uintptr_t text_hi = text_lo + text_sz;
	uintptr_t *fn_table;

	if ((cand & 7) != 0)
		return 0;
	if (cand < (uintptr_t)sec_start + 16 || cand + 0x390 > (uintptr_t)sec_start + sec_sz)
		return 0;
	fn_table = (uintptr_t *)cand;
	if (fn_table[-2] != 0)
		return 0;
	if (fn_table[0] < text_lo || fn_table[0] >= text_hi ||
	    fn_table[0x060 / 8] < text_lo || fn_table[0x060 / 8] >= text_hi ||
	    fn_table[0x378 / 8] < text_lo || fn_table[0x378 / 8] >= text_hi ||
	    fn_table[0x388 / 8] < text_lo || fn_table[0x388 / 8] >= text_hi)
		return 0;
	return 1;
}

void
dandelion_hook_gles_from_caller(void *caller_pc)
{
	static int done;
	const struct mach_header_64 *mh = NULL;
	uint32_t count;

	if (done || strcmp(getprogname(), "backboardd") != 0)
		return;
	done = 1;

	count = _dyld_image_count();
	for (uint32_t i = 0; i < count; i++) {
		const char *name = _dyld_get_image_name(i);
		size_t nlen;

		if (name == NULL)
			continue;
		nlen = strlen(name);
		if (nlen >= 11 && strcmp(name + nlen - 11, "/QuartzCore") == 0) {
			mh = (const struct mach_header_64 *)_dyld_get_image_header(i);
			break;
		}
	}
	if (mh == NULL) {
		dprintf(2, "hook: QuartzCore image not loaded\n");
		return;
	}

	unsigned long text_sz = 0, dc_sz = 0, d_sz = 0;
	const uint8_t *text = getsectiondata(mh, "__TEXT", "__text", &text_sz);
	const uint8_t *dconst = getsectiondata(mh, "__DATA_CONST", "__const", &dc_sz);
	const uint8_t *dataconst = getsectiondata(mh, "__DATA", "__const", &d_sz);
	uintptr_t pc = (uintptr_t)caller_pc & ~3UL;

	if (text == NULL || pc < (uintptr_t)text || pc >= (uintptr_t)text + text_sz) {
		dprintf(2, "hook: glGetString(0x8a1e) caller %p outside QuartzCore __TEXT,__text\n", caller_pc);
		return;
	}

	uint32_t *cur = (uint32_t *)pc;
	uint32_t *min_p = (uint32_t *)text;

	for (unsigned step = 0; step < 160 && cur > min_p; step++) {
		uint32_t insn;
		unsigned rd;
		int64_t imm;
		uintptr_t page;

		cur--;
		insn = *cur;
		if ((insn & 0x9f000000U) != 0x90000000U)
			continue;
		rd = insn & 31U;
		imm = ((int64_t)(((int32_t)(insn << 8)) >> 13) << 2) | ((insn >> 29) & 3U);
		page = ((uintptr_t)cur & ~0xfffUL) + (uintptr_t)(imm << 12);

		for (unsigned k = 1; k <= 4 && cur + k < (uint32_t *)pc; k++) {
			uint32_t i2 = cur[k];
			uintptr_t cand;

			if ((i2 & 0xffc00000U) != 0x91000000U ||
			    ((i2 >> 5) & 31U) != rd || ((i2 >> 22) & 1U) != 0)
				continue;
			cand = page + ((i2 >> 10) & 0xfffU);
			if (!((dconst && is_qc_vtable(cand, dconst, dc_sz, text, text_sz)) ||
			      (dataconst && is_qc_vtable(cand, dataconst, d_sz, text, text_sz))))
				continue;

			uintptr_t *fn_table = (uintptr_t *)cand;
			uintptr_t *slot = &fn_table[0x388 / 8];
			uintptr_t fn_addr = *slot;
			size_t page_sz = (size_t)getpagesize();
			vm_address_t pg = (vm_address_t)slot & ~(vm_address_t)(page_sz - 1);
			kern_return_t kr = vm_protect(mach_task_self(), pg, page_sz, FALSE,
			    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);

			if (kr != KERN_SUCCESS) {
				dprintf(2, "hook: function_uniform vm_protect %d\n", kr);
				return;
			}
			orig_function_uniform = (void (*)(void *, unsigned, size_t, size_t, const float *))fn_addr;
			*slot = (uintptr_t)my_function_uniform;
			vm_protect(mach_task_self(), pg, page_sz, FALSE, VM_PROT_READ);
			dprintf(2, "hook: CA::OGL::GLESContext::function_uniform replaced (vt=%#lx fn=%#lx)\n",
			    cand - 0x10, fn_addr);
			return;
		}
	}
	dprintf(2, "hook: CA::OGL::GLESContext vtable not found near caller %p\n", caller_pc);
}

static void
hook_iosurface(void)
{
	uint32_t jump[4] = { 0x58000050, 0xd61f0200 };	/* ldr x16, .+8; br x16; address */
	const void *mine = (const void *)my_IOSurfaceGetBulkAttachments;

	client_get_bulk = (int (*)(void *, void *, size_t *))dlsym(RTLD_DEFAULT, "IOSurfaceClientGetBulkAttachments");
	surface_impl = class_getInstanceVariable(objc_getClass("IOSurface"), "_impl");
	if (client_get_bulk == NULL || surface_impl == NULL) {
		dprintf(2, "hook: IOSurface is not what was expected\n");
		return;
	}
	memcpy(&jump[2], &mine, sizeof(mine));
	patch("IOSurfaceGetBulkAttachments", jump, sizeof(jump));
}

__attribute__((constructor)) static void
setup(void)
{
	/* a launchd job's standard error goes nowhere: keep ours */
	int log = open(LOG_GL, O_WRONLY | O_CREAT | O_APPEND, 0666);

	if (log >= 0) {
		(void)fchmod(log, 0666);	/* root tests and the UI both write it */
		dup2(log, 2);
		close(log);
	}
	dprintf(2, "---- %s[%d]: dandelion GL\n", getprogname(), getpid());
	setenv("GALLIUM_DRIVER", "zink", 1);
	if (getenv("ZINK_VULKAN_LIBRARY") == NULL)
		setenv("ZINK_VULKAN_LIBRARY", DIR_GL "/libvulkan_powervr_mesa.dylib", 1);
	setenv("PVR_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 1);
	setenv("MESA_VK_ABORT_ON_DEVICE_LOSS", "0", 1);
	(void)mkdir("/private/var/tmp/dandelion-gl-cache", 0777);
	(void)chmod("/private/var/tmp/dandelion-gl-cache", 0777);
	setenv("MESA_SHADER_CACHE_DIR", "/private/var/tmp/dandelion-gl-cache", 1);
	setenv("MESA_SHADER_CACHE_DISABLE", "false", 1);
	if (strcmp(getprogname(), "backboardd") == 0) {
		crash_loop_guard();
	}
	wait_for_gpu();
	hook_iosurface();
	/* EAGLContext has to exist when eagl.c replaces its methods */
	if (dlopen("/System/Library/Frameworks/OpenGLES.framework/OpenGLES", RTLD_NOW) == NULL) {
		dprintf(2, "OpenGLES: %s\n", dlerror());
	}
}

struct redwood_gl {
	OSMesaContext context;
	unsigned char window[WINDOW * WINDOW * 4];	/* nothing draws into it */
};

struct redwood_gl *
redwood_gl_create(int version)
{
	const int attributes[] = {
		OSMESA_FORMAT, OSMESA_RGBA, OSMESA_DEPTH_BITS, 24, OSMESA_STENCIL_BITS, 8,
		OSMESA_PROFILE, OSMESA_ES_PROFILE, OSMESA_CONTEXT_MAJOR_VERSION, version,
		OSMESA_CONTEXT_MINOR_VERSION, 0, 0
	};
	struct redwood_gl *gl = stand_aside ? NULL : calloc(1, sizeof(*gl));

	if (gl != NULL && (gl->context = OSMesaCreateContextAttribs(attributes, NULL)) == NULL) {
		dprintf(2, "no OpenGL ES %d context\n", version);
		free(gl);
		gl = NULL;
	}
	return gl;
}

int
redwood_gl_make_current(struct redwood_gl *gl)
{
	if (gl == NULL) {
		return OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
	}
	return OSMesaMakeCurrent(gl->context, gl->window, GL_UNSIGNED_BYTE, WINDOW, WINDOW);
}

void
redwood_gl_destroy(struct redwood_gl *gl)
{
	OSMesaDestroyContext(gl->context);
	free(gl);
}

static int
has_extension(const char *extensions, const char *name)
{
	size_t length = strlen(name);
	const char *at = extensions;

	while ((at = strstr(at, name)) != NULL) {
		if ((at == extensions || at[-1] == ' ') &&
		    (at[length] == ' ' || at[length] == '\0')) {
			return 1;
		}
		at += length;
	}
	return 0;
}

const char *
redwood_gl_library(void)
{
	return "Mesa Zink on PowerVR, off-screen";
}

int
redwood_gl_surface_texture(struct redwood_gl *gl, uint32_t surface)
{
	IOSurfaceRef io_surface;
	const char *extensions;
	struct dandelion_surface_fd descriptor = {
		.magic = DANDELION_SURFACE_FD_MAGIC,
		.surface_id = surface,
	};
	char path[] = "/private/var/tmp/dandelion-surface-XXXXXX";
	unsigned memory = 0;
	int fd;
	unsigned error;
	int has_memory_object, has_memory_object_fd;
	const unsigned char *(*get_string)(unsigned);
	unsigned (*get_error)(void);
	void (*texture_parameter)(unsigned, unsigned, int);
	void (*create_memory)(int, unsigned *);
	void (*delete_memory)(int, const unsigned *);
	void (*import_fd)(unsigned, uint64_t, unsigned, int);
	void (*texture_storage)(unsigned, int, unsigned, int, int, unsigned, uint64_t);

	if (gl == NULL || surface == 0 || surface >= DANDELION_SURFACE_ID_LIMIT)
		return 0;
	get_string = (const unsigned char *(*)(unsigned))OSMesaGetProcAddress("glGetString");
	get_error = (unsigned (*)(void))OSMesaGetProcAddress("glGetError");
	texture_parameter = (void (*)(unsigned, unsigned, int))OSMesaGetProcAddress("glTexParameteri");
	if (!get_string || !get_error || !texture_parameter)
		return 0;
	extensions = (const char *)get_string(GL_EXTENSIONS);
	has_memory_object = extensions != NULL && has_extension(extensions, "GL_EXT_memory_object");
	has_memory_object_fd = extensions != NULL && has_extension(extensions, "GL_EXT_memory_object_fd");
	if (!has_memory_object || !has_memory_object_fd) {
		dprintf(2, "surface %u: missing GL_EXT_memory_object support (memory=%d fd=%d)\n",
		    surface, has_memory_object, has_memory_object_fd);
		return 0;
	}
	dprintf(2, "surface %u: GL context current=%p expected=%p version=%s memobj=%d fd=%d\n",
	    surface, OSMesaGetCurrentContext(), gl->context,
	    get_string(0x1f02) != NULL ? (const char *)get_string(0x1f02) : "(null)",
	    has_memory_object, has_memory_object_fd);
	for (unsigned i = 0; i < 8 && (error = get_error()) != 0; i++)
		dprintf(2, "surface %u: clearing earlier GL error %#x\n", surface, error);
	create_memory = (void (*)(int, unsigned *))OSMesaGetProcAddress("glCreateMemoryObjectsEXT");
	delete_memory = (void (*)(int, const unsigned *))OSMesaGetProcAddress("glDeleteMemoryObjectsEXT");
	import_fd = (void (*)(unsigned, uint64_t, unsigned, int))OSMesaGetProcAddress("glImportMemoryFdEXT");
	texture_storage = (void (*)(unsigned, int, unsigned, int, int, unsigned, uint64_t))
	    OSMesaGetProcAddress("glTexStorageMem2DEXT");
	if (!create_memory || !delete_memory || !import_fd || !texture_storage)
		return 0;
	io_surface = IOSurfaceLookup(surface);
	if (io_surface == NULL)
		return 0;
	if (IOSurfaceGetPlaneCount(io_surface) != 0 ||
	    IOSurfaceGetBytesPerElement(io_surface) != 4 ||
	    IOSurfaceGetBytesPerRow(io_surface) % 4 != 0) {
		CFRelease(io_surface);
		return 0;
	}
	fd = mkstemp(path);
	if (fd < 0) {
		CFRelease(io_surface);
		return 0;
	}
	unlink(path);
	if (write(fd, &descriptor, sizeof(descriptor)) != sizeof(descriptor)) {
		close(fd);
		CFRelease(io_surface);
		return 0;
	}
	create_memory(1, &memory);
	error = get_error();
	if (error != 0) {
		dprintf(2, "surface %u: memory object creation failed, GL error %#x\n", surface, error);
		goto failed;
	}
	import_fd(memory, IOSurfaceGetAllocSize(io_surface),
	    GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
	error = get_error();
	if (error != 0) {
		dprintf(2, "surface %u: external memory import failed, GL error %#x\n", surface, error);
		goto failed;
	}
	fd = -1; /* GL owns the descriptor after a successful opaque-fd import. */
	texture_parameter(GL_TEXTURE_2D, GL_TEXTURE_TILING_EXT, GL_LINEAR_TILING_EXT);
	error = get_error();
	if (error != 0) {
		dprintf(2, "surface %u: linear tiling selection failed, GL error %#x\n", surface, error);
		goto failed;
	}
	/*
	 * A linear image's rows are as long as it is wide, so it is made as wide as
	 * the surface's rows, padding included. Drawing stays in the left part;
	 * eagl.c does not sample a padded surface (eagl-pitch.diff).
	 */
	texture_storage(GL_TEXTURE_2D, 1, GL_BGRA8_EXT,
	    (int)(IOSurfaceGetBytesPerRow(io_surface) / 4), (int)IOSurfaceGetHeight(io_surface), memory, 0);
	error = get_error();
	if (error != 0) {
		dprintf(2, "surface %u: memory-backed texture storage failed, GL error %#x\n", surface, error);
		goto failed;
	}
	delete_memory(1, &memory);
	CFRelease(io_surface);
	return 1;

failed:
	if (fd >= 0)
		close(fd);
	delete_memory(1, &memory);
	CFRelease(io_surface);
	return 0;
}
