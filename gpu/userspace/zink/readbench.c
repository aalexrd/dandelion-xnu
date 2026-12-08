/*
 * Where does the time go when a frame of the screen's size is copied out?
 *   ./readbench <path of libvulkan_powervr_mesa.dylib>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GL_GLES_PROTOTYPES 1
#include <GL/osmesa.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#ifndef OSMESA_ES_PROFILE
#define OSMESA_ES_PROFILE 0x38
#endif

#define W 828
#define H 1792
#define BYTES (W * H * 4)

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void frame(int i)
{
	glClearColor((i & 7) / 8.0f, 0.5f, 0.25f, 1);
	glClear(GL_COLOR_BUFFER_BIT);
}

static void run(const char *what, GLenum internal, GLenum format, unsigned char *out)
{
	GLuint texture, framebuffer, buffer;
	double whole = 0, gpu = 0, map = 0, cpu = 0, rows = 0, t;

	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, internal, W, H, 0, format, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glViewport(0, 0, W, H);

	for (int i = 0; i < 6; i++) {		/* the first is not counted */
		frame(i);
		glFinish();
		t = now();
		glReadPixels(0, 0, W, H, format, GL_UNSIGNED_BYTE, out);
		if (i)
			whole += now() - t;
	}
	glGenBuffers(1, &buffer);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
	glBufferData(GL_PIXEL_PACK_BUFFER, BYTES, NULL, GL_STREAM_READ);
	for (int i = 0; i < 6; i++) {
		frame(i);
		glFinish();
		t = now();
		glReadPixels(0, 0, W, H, format, GL_UNSIGNED_BYTE, 0);
		glFinish();
		double a = now();
		void *p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, BYTES, GL_MAP_READ_BIT);
		double b = now();
		if (p)
			memcpy(out, p, BYTES);
		double c = now();
		glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
		if (i) {
			gpu += a - t;
			map += b - a;
			cpu += c - b;
		}
	}
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	frame(1);
	glFinish();
	t = now();
	for (int y = 0; y < 64; y++)
		glReadPixels(0, y, W, 1, format, GL_UNSIGNED_BYTE, out + (size_t)y * W * 4);
	rows = (now() - t) * H / 64;
	printf("%s: glReadPixels %.1f ms | via buffer: GPU copy %.1f, map %.1f, CPU reads it %.1f ms | row by row %.0f ms | pixel %u %u %u %u, error %#x\n",
	    what, whole / 5, gpu / 5, map / 5, cpu / 5, rows, out[0], out[1], out[2], out[3], glGetError());
}

int main(int argc, char **argv)
{
	static unsigned char window[16 * 16 * 4];
	const int attributes[] = {
		OSMESA_FORMAT, OSMESA_RGBA, OSMESA_PROFILE, OSMESA_ES_PROFILE,
		OSMESA_CONTEXT_MAJOR_VERSION, 3, OSMESA_CONTEXT_MINOR_VERSION, 0, 0
	};
	unsigned char *out = malloc(BYTES), *other = malloc(BYTES);

	setvbuf(stdout, NULL, _IONBF, 0);
	setenv("GALLIUM_DRIVER", "zink", 0);
	setenv("PVR_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
	setenv("ZINK_VULKAN_LIBRARY", argc > 1 ? argv[1] : "", 1);
	OSMesaContext context = OSMesaCreateContextAttribs(attributes, NULL);
	if (!context || !OSMesaMakeCurrent(context, window, GL_UNSIGNED_BYTE, 16, 16)) {
		puts("no context");
		return 1;
	}
	memset(out, 1, BYTES);
	memset(other, 2, BYTES);
	double t = now();
	memcpy(out, other, BYTES);
	printf("plain memory to plain memory, %d KB: %.1f ms\n", BYTES / 1024, now() - t);
	run("BGRA", GL_BGRA_EXT, GL_BGRA_EXT, out);
	run("RGBA", GL_RGBA, GL_RGBA, out);
	return 0;
}
