/*
 * OpenGL ES through Zink on the phone: a clear and a triangle into a texture,
 * read back and checked. Needs dgpu=6.
 *
 *   ./glestest [path of libvulkan_powervr_mesa.dylib]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GL_GLES_PROTOTYPES 1
#include <GL/osmesa.h>
#include <GLES2/gl2.h>

#ifndef OSMESA_ES_PROFILE
#define OSMESA_ES_PROFILE 0x38
#endif

#define DIM 64

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void check(const char *what)
{
	GLenum e = glGetError();

	if (e != GL_NO_ERROR) {
		printf("GL error 0x%x after %s\n", e, what);
		exit(1);
	}
}

static GLuint shader(GLenum type, const char *source)
{
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	char log[512] = "";

	glShaderSource(s, 1, &source, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		printf("shader: %s\n", log);
		exit(1);
	}
	return s;
}

static int count(const unsigned char *p, int r, int g, int b)
{
	int n = 0;

	for (int i = 0; i < DIM * DIM; i++, p += 4)
		n += p[0] == r && p[1] == g && p[2] == b && p[3] == 255;
	return n;
}

int main(int argc, char **argv)
{
	static unsigned char window[16 * 16 * 4], pixels[DIM * DIM * 4];
	const int attributes[] = {
		OSMESA_FORMAT, OSMESA_RGBA, OSMESA_PROFILE, OSMESA_ES_PROFILE,
		OSMESA_CONTEXT_MAJOR_VERSION, 2, OSMESA_CONTEXT_MINOR_VERSION, 0, 0
	};
	int failed = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	setenv("GALLIUM_DRIVER", "zink", 0);
	setenv("PVR_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
	setenv("ZINK_VULKAN_LIBRARY",
	    argc > 1 ? argv[1] : "/private/var/tmp/pvr-4k.dylib", 1);

	OSMesaContext context = OSMesaCreateContextAttribs(attributes, NULL);
	if (!context || !OSMesaMakeCurrent(context, window, GL_UNSIGNED_BYTE, 16, 16)) {
		printf("FAILED: no context\n");
		return 1;
	}
	printf("renderer: %s\nversion:  %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	if (!strstr((const char *)glGetString(GL_RENDERER), "zink")) {
		printf("FAILED: not Zink (see the messages above)\n");
		return 1;
	}

	GLuint texture, framebuffer;
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, DIM, DIM, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("FAILED: framebuffer incomplete\n");
		return 1;
	}
	glViewport(0, 0, DIM, DIM);

	glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glReadPixels(0, 0, DIM, DIM, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	check("clear");
	int clear = count(pixels, 51, 102, 153);
	printf("clear: %d of %d pixels right (first %u %u %u %u)\n", clear, DIM * DIM,
	    pixels[0], pixels[1], pixels[2], pixels[3]);
	failed += clear != DIM * DIM;

	GLuint program = glCreateProgram();
	glAttachShader(program, shader(GL_VERTEX_SHADER,
	    "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }"));
	glAttachShader(program, shader(GL_FRAGMENT_SHADER,
	    "precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }"));
	glBindAttribLocation(program, 0, "p");
	glLinkProgram(program);
	glUseProgram(program);
	const float triangle[6] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, triangle);
	glEnableVertexAttribArray(0);
	check("program");
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glReadPixels(0, 0, DIM, DIM, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	check("draw");
	int red = count(pixels, 255, 0, 0), rest = count(pixels, 51, 102, 153);
	printf("triangle: %d red pixels (about 512), %d background, %d other\n",
	    red, rest, DIM * DIM - red - rest);
	failed += red < 450 || red > 575 || red + rest != DIM * DIM;

	double start = now();
	for (int i = 0; i < 100; i++) {
		glClear(GL_COLOR_BUFFER_BIT);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		glFinish();
	}
	printf("100 frames of this: %.1f ms each\n", (now() - start) * 10);

	printf(failed ? "FAILED\n" : "ALL PASS\n");
	return failed != 0;
}
