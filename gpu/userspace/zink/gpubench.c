/*
 * What makes a frame slow: the pixels (fill rate) or the pieces of work the GPU
 * is given (every render pass is submitted and its end waited for)?
 *   ./gpubench <path of libvulkan_powervr_mesa.dylib> [NAME=VALUE ...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define GL_GLES_PROTOTYPES 1
#include <GL/osmesa.h>
#include <GLES3/gl3.h>

#ifndef OSMESA_ES_PROFILE
#define OSMESA_ES_PROFILE 0x38
#endif

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

struct target { GLuint texture, framebuffer; int w, h; };

static struct target make(int w, int h)
{
	struct target t = { .w = w, .h = h };

	glGenTextures(1, &t.texture);
	glBindTexture(GL_TEXTURE_2D, t.texture);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glGenFramebuffers(1, &t.framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, t.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
	glClear(GL_COLOR_BUFFER_BIT);
	return t;
}

static void into(struct target *t)
{
	glBindFramebuffer(GL_FRAMEBUFFER, t->framebuffer);
	glViewport(0, 0, t->w, t->h);
}

/* passes: render passes a frame, alternating between two targets; draws: full-target triangles in each */
static void run(const char *what, struct target *a, struct target *b, struct target *source, int passes, int draws)
{
	double start = 0, submit = 0, t;
	const int frames = 10;

	for (int f = -2; f < frames; f++) {
		if (f == 0)
			start = now();
		t = now();
		for (int p = 0; p < passes; p++) {
			into(p & 1 ? b : a);
			glBindTexture(GL_TEXTURE_2D, source->texture);
			for (int d = 0; d < draws; d++)
				glDrawArrays(GL_TRIANGLES, 0, 3);
		}
		glFlush();
		if (f >= 0)
			submit += now() - t;
		glFinish();
	}
	double each = (now() - start) / frames;

	printf("%-46s %7.1f ms a frame (%5.1f to hand over)  %6.0f Mpixel/s\n", what, each, submit / frames,
	    (double)a->w * a->h * passes * draws / each / 1000);
}

static GLuint program(const char *fragment)
{
	const char *source[2] = {
		"#version 300 es\nout vec2 at; void main() { vec2 p = vec2((gl_VertexID & 1) * 4 - 1, (gl_VertexID & 2) * 2 - 1);"
		" at = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }",
		fragment,
	};
	GLuint p = glCreateProgram();

	for (int i = 0; i < 2; i++) {
		GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);

		glShaderSource(s, 1, &source[i], NULL);
		glCompileShader(s);
		glAttachShader(p, s);
	}
	glLinkProgram(p);
	return p;
}

int main(int argc, char **argv)
{
	static unsigned char window[16 * 16 * 4];
	const int attributes[] = {
		OSMESA_FORMAT, OSMESA_RGBA, OSMESA_PROFILE, OSMESA_ES_PROFILE,
		OSMESA_CONTEXT_MAJOR_VERSION, 3, OSMESA_CONTEXT_MINOR_VERSION, 0, 0
	};

	setvbuf(stdout, NULL, _IONBF, 0);
	setenv("GALLIUM_DRIVER", "zink", 0);
	setenv("PVR_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
	setenv("ZINK_VULKAN_LIBRARY", argc > 1 ? argv[1] : "", 1);
	for (int i = 2; i < argc; i++)		/* driver switches, NAME=VALUE */
		putenv(argv[i]);
	OSMesaContext context = OSMesaCreateContextAttribs(attributes, NULL);
	if (!context || !OSMesaMakeCurrent(context, window, GL_UNSIGNED_BYTE, 16, 16)) {
		puts("no context");
		return 1;
	}
	GLuint flat = program("#version 300 es\nprecision mediump float; out vec4 c; void main() { c = vec4(0.1, 0.2, 0.3, 0.5); }");
	GLuint textured = program("#version 300 es\nprecision mediump float; uniform sampler2D s; in vec2 at; out vec4 c;"
	    " void main() { c = texture(s, at); }");
	struct target full = make(828, 1792), full2 = make(828, 1792), small = make(64, 64), small2 = make(64, 64);
	struct target source = make(828, 1792);

	glUseProgram(flat);
	run("64x64, 1 pass, 1 draw", &small, &small2, &source, 1, 1);
	run("64x64, 16 passes", &small, &small2, &source, 16, 1);
	run("full screen, 1 pass, 1 draw", &full, &full2, &source, 1, 1);
	run("full screen, 1 pass, 8 draws", &full, &full2, &source, 1, 8);
	run("full screen, 8 passes", &full, &full2, &source, 8, 1);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	run("full screen, 1 pass, 8 blended draws", &full, &full2, &source, 1, 8);
	glUseProgram(textured);
	run("full screen, 1 pass, 8 blended textured", &full, &full2, &source, 1, 8);
	glDisable(GL_BLEND);
	run("full screen, 8 passes, textured", &full, &full2, &source, 8, 1);
	/* arithmetic: 256 rounds of a multiply-add on four numbers, 2048 operations a pixel */
	static const char *const how[2] = { "highp", "mediump" };
	struct target square = make(256, 256), square2 = make(256, 256);

	for (int i = 0; i < 2; i++) {
		char fragment[600], what[64];

		snprintf(fragment, sizeof(fragment), "#version 300 es\nprecision %s float; in vec2 at; out vec4 c;"
		    " void main() { vec4 v = vec4(at, at.yx), m = vec4(0.999, 0.998, 0.997, 0.996) + at.x * 0.001;"
		    " for (int i = 0; i < 256; i++) v = v * m + at.y * 0.001; c = fract(v); }", how[i]);
		glUseProgram(program(fragment));
		snprintf(what, sizeof(what), "256x256, 2048 flops a pixel, %s", how[i]);
		double start = 0;

		for (int f = -2; f < 10; f++) {
			if (f == 0)
				start = now();
			into(f & 1 ? &square2 : &square);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			glFinish();
		}
		double each = (now() - start) / 10;

		printf("%-46s %7.1f ms a frame  %5.1f GFLOPS\n", what, each, 256.0 * 256 * 2048 / each / 1e6);
	}
	printf("error %#x\n", glGetError());
	return 0;
}
