/*
 * The OpenGL ES layer without touching the screen: Apple's EAGLContext and gl*
 * functions, drawing into an IOSurface as the window server does.
 *
 *   ./eagltest [libdandelion-gl.dylib]
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * CoreAnimation does not use the gl* functions: it asks the context for its table
 * of entries and calls entry(table[0], arguments...) at the offsets of iOS's
 * OpenGLES (checked on 16.7.16). So does this.
 */
static void **table;
#define glGenTextures(...) glGenTextures_(table[0], ##__VA_ARGS__)
#define glBindTexture(...) glBindTexture_(table[0], ##__VA_ARGS__)
#define glGenFramebuffers(...) glGenFramebuffers_(table[0], ##__VA_ARGS__)
#define glBindFramebuffer(...) glBindFramebuffer_(table[0], ##__VA_ARGS__)
#define glFramebufferTexture2D(...) glFramebufferTexture2D_(table[0], ##__VA_ARGS__)
#define glCheckFramebufferStatus(...) glCheckFramebufferStatus_(table[0], ##__VA_ARGS__)
#define glViewport(...) glViewport_(table[0], ##__VA_ARGS__)
#define glClearColor(...) glClearColor_(table[0], ##__VA_ARGS__)
#define glClear(...) glClear_(table[0], ##__VA_ARGS__)
#define glDrawArrays(...) glDrawArrays_(table[0], ##__VA_ARGS__)
#define glFlush(...) glFlush_(table[0], ##__VA_ARGS__)
#define glGetError(...) glGetError_(table[0], ##__VA_ARGS__)
#define glGetString(...) glGetString_(table[0], ##__VA_ARGS__)
#define glCreateShader(...) glCreateShader_(table[0], ##__VA_ARGS__)
#define glShaderSource(...) glShaderSource_(table[0], ##__VA_ARGS__)
#define glCompileShader(...) glCompileShader_(table[0], ##__VA_ARGS__)
#define glCreateProgram(...) glCreateProgram_(table[0], ##__VA_ARGS__)
#define glAttachShader(...) glAttachShader_(table[0], ##__VA_ARGS__)
#define glBindAttribLocation(...) glBindAttribLocation_(table[0], ##__VA_ARGS__)
#define glLinkProgram(...) glLinkProgram_(table[0], ##__VA_ARGS__)
#define glUseProgram(...) glUseProgram_(table[0], ##__VA_ARGS__)
#define glVertexAttribPointer(...) glVertexAttribPointer_(table[0], ##__VA_ARGS__)
#define glEnableVertexAttribArray(...) glEnableVertexAttribArray_(table[0], ##__VA_ARGS__)

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void set(CFMutableDictionaryRef d, CFStringRef key, int value)
{
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);

	CFDictionarySetValue(d, key, n);
	CFRelease(n);
}

static IOSurfaceRef surface(int w, int h)
{
	CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	set(d, kIOSurfaceWidth, w);
	set(d, kIOSurfaceHeight, h);
	set(d, kIOSurfaceBytesPerElement, 4);
	set(d, kIOSurfacePixelFormat, 'BGRA');
	IOSurfaceRef s = IOSurfaceCreate(d);
	CFRelease(d);
	return s;
}

static int draw(id context, int w, int h, int frames)
{
	void (*glGenTextures_)(void *, int, unsigned *) = (void (*)(void *, int, unsigned *))table[0x0318 / 8];
	void (*glBindTexture_)(void *, unsigned, unsigned) = (void (*)(void *, unsigned, unsigned))table[0x0030 / 8];
	void (*glGenFramebuffers_)(void *, int, unsigned *) = (void (*)(void *, int, unsigned *))table[0x1518 / 8];
	void (*glBindFramebuffer_)(void *, unsigned, unsigned) = (void (*)(void *, unsigned, unsigned))table[0x1508 / 8];
	void (*glFramebufferTexture2D_)(void *, unsigned, unsigned, unsigned, unsigned, int) = (void (*)(void *, unsigned, unsigned, unsigned, unsigned, int))table[0x1530 / 8];
	unsigned (*glCheckFramebufferStatus_)(void *, unsigned) = (unsigned (*)(void *, unsigned))table[0x1520 / 8];
	void (*glViewport_)(void *, int, int, int, int) = (void (*)(void *, int, int, int, int))table[0x0a80 / 8];
	void (*glClearColor_)(void *, float, float, float, float) = (void (*)(void *, float, float, float, float))table[0x0068 / 8];
	void (*glClear_)(void *, unsigned) = (void (*)(void *, unsigned))table[0x0058 / 8];
	void (*glDrawArrays_)(void *, unsigned, int, int) = (void (*)(void *, unsigned, int, int))table[0x0210 / 8];
	void (*glFlush_)(void *) = (void (*)(void *))table[0x02d8 / 8];
	unsigned (*glGetError_)(void *) = (unsigned (*)(void *))table[0x0338 / 8];
	IOSurfaceRef s = surface(w, h);
	unsigned texture, framebuffer;

	/* a known pattern: what is left of it is what the GPU did not write */
	IOSurfaceLock(s, 0, NULL);
	memset(IOSurfaceGetBaseAddress(s), 0x5a, IOSurfaceGetAllocSize(s));
	IOSurfaceUnlock(s, 0, NULL);
	glGenTextures(1, &texture);
	glBindTexture(0x0de1, texture);
	double attach_start = now();
	BOOL attached = ((BOOL (*)(id, SEL, unsigned long, IOSurfaceRef, BOOL))objc_msgSend)(context,
	    sel_registerName("attachImage:toCoreSurface:invertedRender:"), 0x0de1, s, NO);
	printf("attach took %.1f ms\n", (now() - attach_start) * 1000);
	if (!attached) {
		printf("FAILED: the surface was not attached\n");
		return 1;
	}
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(0x8d40, framebuffer);
	glFramebufferTexture2D(0x8d40, 0x8ce0, 0x0de1, texture, 0);
	printf("framebuffer status 0x%x\n", glCheckFramebufferStatus(0x8d40));
	glViewport(0, 0, w, h);
	glClearColor(0.2f, 0.4f, 0.6f, 1.0f);

	double start = now();
	for (int i = 0; i < frames; i++) {
		glClear(0x4000);
		glDrawArrays(0x0004, 0, 3);
		glFlush();
	}
	double each = (now() - start) / frames;

	int red = 0, background = 0, untouched = 0, zero = 0;
	IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
	const unsigned char *base = IOSurfaceGetBaseAddress(s);
	for (int y = 0; y < h; y++) {
		const unsigned char *p = base + y * IOSurfaceGetBytesPerRow(s);

		for (int x = 0; x < w; x++, p += 4) {
			red += p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255;
			untouched += *(const uint32_t *)p == 0x5a5a5a5a;
			zero += *(const uint32_t *)p == 0;
			background += p[0] == 153 && p[1] == 102 && p[2] == 51 && p[3] == 255;
		}
	}
	if (red + background != w * h) {
		size_t row = IOSurfaceGetBytesPerRow(s);

		printf("%d untouched, %d zero; alloc %zu, row %zu; pixels at rows 0, h/2, h-1:\n",
		    untouched, zero, IOSurfaceGetAllocSize(s), row);
		for (int y = 0; y < h; y += y < h / 2 ? h / 2 : h / 2 - 1) {
			for (int x = 0; x < 8; x++) {
				printf(" %08x", ((const uint32_t *)(base + y * row))[x * (w / 8)]);
			}
			printf("\n");
		}
	}
	IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
	const unsigned char *corner = base;
	const unsigned char *center = base + (h / 2) * IOSurfaceGetBytesPerRow(s) + (w / 2) * 4;
	printf("%dx%d: %d red (about %d), %d background, %d other; corner %u,%u,%u,%u center %u,%u,%u,%u; error 0x%x; %.1f ms a frame\n", w, h,
	    red, w * h / 8, background, w * h - red - background,
	    corner[0], corner[1], corner[2], corner[3], center[0], center[1], center[2], center[3],
	    glGetError(), each * 1000);
	/*
	 * The surface is mapped cached for the CPU: read all of it, let the GPU write
	 * it again, and look for pixels of the time before.
	 */
	int stale = 0;
	for (int i = 0; i < 40; i++) {
		uint32_t want = i & 1 ? 0xffff00ff : 0xff00ff00;

		glClearColor(i & 1, !(i & 1), i & 1, 1.0f);
		glClear(0x4000);
		glFlush();
		IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
		for (int y = 0; y < h; y++) {
			const uint32_t *p = (const uint32_t *)(base + y * IOSurfaceGetBytesPerRow(s));

			for (int x = 0; x < w; x++) {
				stale += p[x] != want;
			}
		}
		IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
	}
	printf("%dx%d: 40 frames read back to back, %d wrong pixels\n", w, h, stale);
	glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
	CFRelease(s);
	return red < w * h / 10 || red + background != w * h || stale != 0;
}

/* the layer writes to a file (a launchd job has no standard error): show what this run added */
#define LOG_GL "/private/var/tmp/dandelion-gl.log"
static long log_start;

static void show_log(void)
{
	FILE *f = fopen(LOG_GL, "r");
	char line[600];
	int n = 0;

	if (!f)
		return;
	fseek(f, log_start, SEEK_SET);
	printf("---- the layer's log:\n");
	while (n++ < 120 && fgets(line, sizeof(line), f))
		fputs(line, stdout);
	fclose(f);
}

int main(int argc, char **argv)
{
	FILE *old = fopen(LOG_GL, "r");

	if (old) {
		fseek(old, 0, SEEK_END);
		log_start = ftell(old);
		fclose(old);
	}
	atexit(show_log);
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc > 2 && setenv("ZINK_VULKAN_LIBRARY", argv[2], 1) != 0) {
		perror("setenv ZINK_VULKAN_LIBRARY");
		return 1;
	}
	if (!dlopen("/System/Library/Frameworks/OpenGLES.framework/OpenGLES", RTLD_NOW) || !dlopen(argc > 1 ? argv[1] : "/private/var/dandelion-gl/libdandelion-gl.dylib", RTLD_NOW)) {
		printf("FAILED: %s\n", dlerror());
		return 1;
	}
	Class c = objc_getClass("EAGLContext");
	id context = ((id (*)(Class, SEL))objc_msgSend)(c, sel_registerName("alloc"));
	context = ((id (*)(id, SEL, unsigned long, id))objc_msgSend)(context,
	    sel_registerName("initWithAPI:properties:"), 3, NULL);
	if (!context || !(table = ((void **(*)(id, SEL))objc_msgSend)(context,
	    sel_registerName("getMacroContextPrivate")))) {
		printf("FAILED: no context\n");
		return 1;
	}
	const char * (*glGetString_)(void *, unsigned) = (const char * (*)(void *, unsigned))table[0x03b0 / 8];
	printf("renderer: %s\n", glGetString(0x1f01));

	unsigned (*glCreateShader_)(void *, unsigned) = (unsigned (*)(void *, unsigned))table[0x1298 / 8];
	void (*glShaderSource_)(void *, unsigned, int, const char *const *, const int *) = (void (*)(void *, unsigned, int, const char *const *, const int *))table[0x12a0 / 8];
	void (*glCompileShader_)(void *, unsigned) = (void (*)(void *, unsigned))table[0x12a8 / 8];
	unsigned (*glCreateProgram_)(void *) = (unsigned (*)(void *))table[0x12b0 / 8];
	void (*glAttachShader_)(void *, unsigned, unsigned) = (void (*)(void *, unsigned, unsigned))table[0x12b8 / 8];
	void (*glBindAttribLocation_)(void *, unsigned, unsigned, const char *) = (void (*)(void *, unsigned, unsigned, const char *))table[0x13b8 / 8];
	void (*glLinkProgram_)(void *, unsigned) = (void (*)(void *, unsigned))table[0x12c0 / 8];
	void (*glUseProgram_)(void *, unsigned) = (void (*)(void *, unsigned))table[0x12c8 / 8];
	void (*glVertexAttribPointer_)(void *, unsigned, int, unsigned, unsigned char, int, const void *) = (void (*)(void *, unsigned, int, unsigned, unsigned char, int, const void *))table[0x1000 / 8];
	void (*glEnableVertexAttribArray_)(void *, unsigned) = (void (*)(void *, unsigned))table[0x1008 / 8];
	const char *source[2] = {
		"attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }",
		"precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }",
	};
	unsigned program = glCreateProgram();
	for (int i = 0; i < 2; i++) {
		unsigned sh = glCreateShader(i ? 0x8b30 : 0x8b31);

		glShaderSource(sh, 1, &source[i], NULL);
		glCompileShader(sh);
		glAttachShader(program, sh);
	}
	glBindAttribLocation(program, 0, "p");
	glLinkProgram(program);
	glUseProgram(program);
	static const float triangle[6] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f };
	glVertexAttribPointer(0, 2, 0x1406, 0, 0, triangle);
	glEnableVertexAttribArray(0);

	/* a surface without its shared record, as backboardd meets: the layer must cope */
	extern int IOSurfaceGetBulkAttachments(IOSurfaceRef, void *, size_t *);
	IOSurfaceRef bare = surface(32, 32);
	unsigned char *client = *(unsigned char **)((unsigned char *)bare +
	    ivar_getOffset(class_getInstanceVariable(objc_getClass("IOSurface"), "_impl")));
	unsigned char attachments[0x70];
	size_t size = sizeof(attachments);

	*(void **)(client + 0x70) = NULL;
	printf("bare surface: IOSurfaceGetBulkAttachments returned %#x\n",
	    IOSurfaceGetBulkAttachments(bare, attachments, &size));

	int failed = draw(context, 64, 64, 1);
	failed += draw(context, 100, 64, 1);	/* rows longer than the picture */
	failed += draw(context, 828, 1792, 3);	/* the screen's canvas */
	printf(failed ? "FAILED\n" : "ALL PASS\n");
	return failed != 0;
}
