/*
 * tvpi-gltest: OpenGL ES 3 through this system's Mesa (/usr/local/lib/libOSMesa.8.dylib: the Pi 4's V3D when the
 * kernel offers it, Mesa's software driver when not), drawn into textures and read back, so that the pictures need not
 * be seen to be believed, and into an IOSurface's own memory, read there by the processor (surface()). It says on the console ("gltest:" lines) which driver drew, what a few pixels are, and how
 * long frames of the screen's size take.
 *
 *   tvpi-gltest [FRAMES [WIDTH HEIGHT]]    the timed part: so many frames (30) of that size (1920 x 1080)
 *
 * TVPI_GL_SOFTWARE=1: the software driver, V3D or not. TVPI_GL_WAIT=N: wait up to N seconds for the kernel's V3D
 * service (90), which starts some seconds after boot.
 * libtvpi starts it once after boot, from inside configd (userland/libtvpi).
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fts.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <GLES3/gl3.h>

/* GL/osmesa.h, as far as it is used here */
typedef struct osmesa_context *OSMesaContext;
extern OSMesaContext OSMesaCreateContextAttribs(const int *attributes, OSMesaContext share);
extern unsigned char OSMesaMakeCurrent(OSMesaContext context, void *buffer, unsigned type, int width, int height);
extern void (*OSMesaGetProcAddress(const char *name))(void);
#define OSMESA_FORMAT                   0x22
#define OSMESA_RGBA                     GL_RGBA
#define OSMESA_DEPTH_BITS               0x30
#define OSMESA_STENCIL_BITS             0x31
#define OSMESA_PROFILE                  0x33
#define OSMESA_CONTEXT_MAJOR_VERSION    0x36
#define OSMESA_CONTEXT_MINOR_VERSION    0x37
#define OSMESA_ES_PROFILE               0x38

static int console = STDERR_FILENO;
static int checks, wrong;

static void
say(const char *format, ...)
{
	char line[400] = "gltest: ";
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(line + 8, sizeof(line) - 10, format, arguments);
	va_end(arguments);
	strlcat(line, "\n", sizeof(line));
	(void)write(console, line, strlen(line));
}

static double
milliseconds(void)
{
	static mach_timebase_info_data_t base;

	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return (double)mach_absolute_time() * base.numer / base.denom / 1e6;
}

/* The kernel's V3D service, waited for: it is not there until its driver has tested the V3D. */
static int
have_v3d(int seconds)
{
	void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
	void *(*matching)(const char *) = iokit ? dlsym(iokit, "IOServiceMatching") : NULL;
	unsigned (*service)(unsigned, void *) = iokit ? dlsym(iokit, "IOServiceGetMatchingService") : NULL;
	int (*release)(unsigned) = iokit ? dlsym(iokit, "IOObjectRelease") : NULL;

	if (matching == NULL || service == NULL || release == NULL) {
		return 0;
	}
	for (int waited = 0;; waited++) {
		unsigned found = service(0, matching("MiniV3D"));
		if (found != 0) {
			release(found);
			say("the kernel's V3D service is there (after %d s)", waited);
			return 1;
		}
		if (waited >= seconds) {
			return 0;
		}
		sleep(1);
	}
}

static GLuint
shader(GLenum type, const char *source)
{
	GLuint s = glCreateShader(type);
	GLint ok = 0;

	glShaderSource(s, 1, &source, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[200] = "";
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		say("a shader does not compile: %s", log);
		wrong++;
	}
	return s;
}

/* Attribute 0 is "position", 1 is "other" (a color, or a texture coordinate). */
static GLuint
program(const char *vertex, const char *fragment)
{
	GLuint p = glCreateProgram();
	GLint ok = 0;

	glAttachShader(p, shader(GL_VERTEX_SHADER, vertex));
	glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment));
	glBindAttribLocation(p, 0, "position");
	glBindAttribLocation(p, 1, "other");
	glLinkProgram(p);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[200] = "";
		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		say("a program does not link: %s", log);
		wrong++;
	}
	return p;
}

/* A texture to draw into, with a depth buffer if asked for; the framebuffer is bound. */
static GLuint
target(int width, int height, int depth, GLuint *texture)
{
	GLuint framebuffer, renderbuffer;

	glGenTextures(1, texture);
	glBindTexture(GL_TEXTURE_2D, *texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
	if (depth) {
		glGenRenderbuffers(1, &renderbuffer);
		glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, width, height);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, renderbuffer);
	}
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		say("a %dx%d framebuffer is not complete (%x)", width, height, glCheckFramebufferStatus(GL_FRAMEBUFFER));
		wrong++;
	}
	glViewport(0, 0, width, height);
	return framebuffer;
}

/* The pixel of the bound framebuffer at x, y: is it this color, to within 2 of 255? */
static void
expect(const char *what, int x, int y, int red, int green, int blue, int alpha)
{
	unsigned char p[4] = { 1, 2, 3, 4 };
	int ok;

	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
	ok = abs(p[0] - red) <= 2 && abs(p[1] - green) <= 2 && abs(p[2] - blue) <= 2 && abs(p[3] - alpha) <= 2;
	checks++;
	wrong += !ok;
	say("%-34s at %4d,%-4d  %3d %3d %3d %3d  %s", what, x, y, p[0], p[1], p[2], p[3], ok ? "ok" : "WRONG");
	if (!ok) {
		say("%-34s      expected   %3d %3d %3d %3d", "", red, green, blue, alpha);
	}
}

static void
quad(float left, float bottom, float right, float top, float depth)
{
	const float vertices[] = {
		left, bottom, depth, 0, 0,   right, bottom, depth, 1, 0,   left, top, depth, 0, 1,
		right, bottom, depth, 1, 0,  right, top, depth, 1, 1,      left, top, depth, 0, 1,
	};

	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), vertices);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), vertices + 3);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
	glDrawArrays(GL_TRIANGLES, 0, 6);
}

static const char plain_vertex[] =
    "attribute vec3 position; attribute vec2 other; varying vec2 at;"
    "void main() { at = other; gl_Position = vec4(position, 1.0); }";
static const char flat_fragment[] =
    "precision mediump float; uniform vec4 color; void main() { gl_FragColor = color; }";
static const char textured_fragment[] =
    "precision mediump float; uniform sampler2D image; uniform float opacity; varying vec2 at;"
    "void main() { gl_FragColor = texture2D(image, at) * opacity; }";

/* What is drawn, checked pixel by pixel. */
static void
pictures(void)
{
	enum { SIZE = 256, IMAGE = 64 };
	static unsigned char image[IMAGE * IMAGE * 4];
	GLuint texture, picture, flat, colored, textured;
	const float triangle[] = {
		-1, -1, 1, 0, 0,   1, -1, 0, 1, 0,   -1, 1, 0, 0, 1,
	};

	target(SIZE, SIZE, 1, &texture);
	glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	expect("cleared", SIZE / 2, SIZE / 2, 64, 128, 191, 255);

	/* A triangle over the lower left half, red, green and blue at its corners. */
	colored = program("attribute vec2 position; attribute vec3 other; varying vec3 c;"
	    "void main() { c = other; gl_Position = vec4(position, 0.0, 1.0); }",
	    "precision mediump float; varying vec3 c; void main() { gl_FragColor = vec4(c, 1.0); }");
	glUseProgram(colored);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), triangle);
	glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), triangle + 2);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	expect("triangle, its red corner", 1, 1, 253, 1, 1, 255);
	expect("triangle, its green corner", SIZE - 4, 1, 3, 251, 1, 255);
	expect("triangle, its middle", SIZE / 4, SIZE / 4, 127, 64, 64, 255);
	expect("beside the triangle", SIZE * 3 / 4, SIZE * 3 / 4, 64, 128, 191, 255);

	/* Half-transparent white over the right half; then depth: a near green square, and a far red one that must lose. */
	flat = program(plain_vertex, flat_fragment);
	glUseProgram(flat);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glUniform4f(glGetUniformLocation(flat, "color"), 1, 1, 1, 0.5f);
	quad(0.5f, 0.5f, 1, 1, 0);
	glDisable(GL_BLEND);
	expect("white, half transparent, over it", SIZE - 8, SIZE - 8, 160, 191, 223, 191);
	glEnable(GL_DEPTH_TEST);
	glUniform4f(glGetUniformLocation(flat, "color"), 0, 1, 0, 1);
	quad(0.5f, -1, 1, -0.5f, -0.5f);
	glUniform4f(glGetUniformLocation(flat, "color"), 1, 0, 0, 1);
	quad(0.5f, -1, 1, -0.5f, 0.5f);
	glDisable(GL_DEPTH_TEST);
	expect("green in front of red (depth)", SIZE - 8, 8, 0, 255, 0, 255);

	/* A texture of four colors, drawn over the whole target; then its mipmaps (the TFU makes them), drawn small. */
	for (int y = 0; y < IMAGE; y++) {
		for (int x = 0; x < IMAGE; x++) {
			unsigned char *p = &image[(y * IMAGE + x) * 4];
			p[0] = x < IMAGE / 2 ? 255 : 0;
			p[1] = y < IMAGE / 2 ? 255 : 0;
			p[2] = 40;
			p[3] = 255;
		}
	}
	glGenTextures(1, &picture);
	glBindTexture(GL_TEXTURE_2D, picture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, IMAGE, IMAGE, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	textured = program(plain_vertex, textured_fragment);
	glUseProgram(textured);
	glUniform1i(glGetUniformLocation(textured, "image"), 0);
	glUniform1f(glGetUniformLocation(textured, "opacity"), 1);
	quad(-1, -1, 1, 1, 0);
	expect("texture, lower left", SIZE / 4, SIZE / 4, 255, 255, 40, 255);
	expect("texture, lower right", SIZE * 3 / 4, SIZE / 4, 0, 255, 40, 255);
	expect("texture, upper left", SIZE / 4, SIZE * 3 / 4, 255, 0, 40, 255);
	expect("texture, upper right", SIZE * 3 / 4, SIZE * 3 / 4, 0, 0, 40, 255);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	glClear(GL_COLOR_BUFFER_BIT);
	quad(-1, -1, -0.75f, -0.75f, 0);                /* 32 x 32 pixels: the mipmap of 32 x 32 */
	expect("mipmap, lower left", 8, 8, 255, 255, 40, 255);
	expect("mipmap, upper right", 24, 24, 0, 0, 40, 255);
	expect("beside the mipmap", 48, 48, 64, 128, 191, 255);
}

/* How long frames take: a picture of the screen's size, and layers over it, as a window server composes them. */
static void
frames(int count, int width, int height)
{
	GLuint texture, picture, textured, framebuffer;
	unsigned char *image = malloc((size_t)width * height * 4);
	double began, uploaded, cleared, drawn, layered, read;

	if (image == NULL) {
		return;
	}
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			unsigned char *p = &image[((size_t)y * width + x) * 4];
			p[0] = (unsigned char)x;
			p[1] = (unsigned char)y;
			p[2] = (unsigned char)(x >> 8 | (y >> 8) << 4);
			p[3] = 255;
		}
	}
	framebuffer = target(width, height, 0, &texture);
	textured = program(plain_vertex, textured_fragment);
	glUseProgram(textured);
	glUniform1i(glGetUniformLocation(textured, "image"), 0);
	glUniform1f(glGetUniformLocation(textured, "opacity"), 1);

	began = milliseconds();
	glGenTextures(1, &picture);
	glBindTexture(GL_TEXTURE_2D, picture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	quad(-1, -1, 1, 1, 0);
	glFinish();
	uploaded = milliseconds() - began;
	expect("the picture, a pixel of it", width * 5 / 8, height * 3 / 8, (width * 5 / 8) & 255, (height * 3 / 8) & 255,
	    (width * 5 / 8) >> 8 | ((height * 3 / 8) >> 8) << 4, 255);

	began = milliseconds();
	for (int i = 0; i < count; i++) {
		glClearColor(i / 255.0f, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glFinish();
	}
	cleared = (milliseconds() - began) / count;

	began = milliseconds();
	for (int i = 0; i < count; i++) {
		quad(-1, -1, 1, 1, 0);
		glFinish();
	}
	drawn = (milliseconds() - began) / count;

	/* The picture, and over it four translucent layers of a quarter of the screen each, and forty small ones. */
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	began = milliseconds();
	for (int i = 0; i < count; i++) {
		glDisable(GL_BLEND);
		glUniform1f(glGetUniformLocation(textured, "opacity"), 1);
		quad(-1, -1, 1, 1, 0);
		glEnable(GL_BLEND);
		glUniform1f(glGetUniformLocation(textured, "opacity"), 0.5f);
		for (int layer = 0; layer < 4; layer++) {
			float x = -1 + (layer & 1) + i * 0.001f, y = -1 + (layer >> 1);
			quad(x, y, x + 1, y + 1, 0);
		}
		for (int layer = 0; layer < 40; layer++) {
			float x = -1 + (layer % 8) * 0.25f, y = -1 + (layer / 8) * 0.4f;
			quad(x, y, x + 0.2f, y + 0.3f, 0);
		}
		glFinish();
	}
	layered = (milliseconds() - began) / count;
	glDisable(GL_BLEND);

	began = milliseconds();
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, image);
	read = milliseconds() - began;

	say("%dx%d, %d frames each: clear %.2f ms; the picture %.2f ms; the picture and 44 layers %.2f ms (%.0f frames a second)",
	    width, height, count, cleared, drawn, layered, layered > 0 ? 1000 / layered : 0);
	say("%dx%d: the picture's upload and first frame %.1f ms; reading the frame back %.1f ms", width, height, uploaded, read);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	glDeleteTextures(1, &picture);
	free(image);
}

static void
number(CFMutableDictionaryRef dictionary, CFStringRef key, int value)
{
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);

	CFDictionarySetValue(dictionary, key, n);
	CFRelease(n);
}

/* The pixel at x, y of the surface, as the processor reads it from the surface's memory (blue first there). */
static void
expect_in_memory(const char *what, IOSurfaceRef surface, int x, int y, int red, int green, int blue, int alpha)
{
	unsigned char p[4] = { 1, 2, 3, 4 };
	int ok;

	if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) == 0) {
		memcpy(p, (const unsigned char *)IOSurfaceGetBaseAddress(surface) + (size_t)y * IOSurfaceGetBytesPerRow(surface) + (size_t)x * 4, 4);
		IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
	}
	ok = abs(p[2] - red) <= 2 && abs(p[1] - green) <= 2 && abs(p[0] - blue) <= 2 && abs(p[3] - alpha) <= 2;
	checks++;
	wrong += !ok;
	say("%-34s at %4d,%-4d  %3d %3d %3d %3d  %s", what, x, y, p[2], p[1], p[0], p[3], ok ? "ok" : "WRONG");
	if (!ok) {
		say("%-34s      expected   %3d %3d %3d %3d", "", red, green, blue, alpha);
	}
}

/*
 * An IOSurface as the texture that is drawn into: the GPU writes the surface's memory itself (the kernel driver makes
 * a buffer of the surface; what glEGLImageTargetTexture2DOES is given here is the surface's ID), which is how the window
 * server's frame gets to the display without a copy. Drawn into twice and read by the processor after each: the second
 * reading is of memory the processor has read before, and must not be what its cache kept of it. Then the time a frame
 * of the screen's size takes to get into a surface from a texture (what the window server's frame costs at its end).
 */
static void
surface(int software, int width, int height)
{
	void (*image_target)(GLenum, void *) = (void (*)(GLenum, void *))OSMesaGetProcAddress("glEGLImageTargetTexture2DOES");
	CFMutableDictionaryRef properties = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	IOSurfaceRef made;
	GLuint texture, framebuffer, source_texture, source;
	GLenum error;
	double began;

	if (software) {
		say("an IOSurface as a texture: not with the software driver");
		return;
	}
	number(properties, kIOSurfaceWidth, width);
	number(properties, kIOSurfaceHeight, height);
	number(properties, kIOSurfaceBytesPerElement, 4);
	number(properties, kIOSurfacePixelFormat, 0x42475241);  /* 'BGRA' */
	made = IOSurfaceCreate(properties);
	CFRelease(properties);
	if (made == NULL || image_target == NULL) {
		say("an IOSurface as a texture: %s", made == NULL ? "no IOSurface" : "the library has no glEGLImageTargetTexture2DOES");
		wrong++;
		return;
	}
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	while (glGetError() != GL_NO_ERROR) {
	}
	image_target(GL_TEXTURE_2D, (void *)(uintptr_t)IOSurfaceGetID(made));
	error = glGetError();
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	if (error != GL_NO_ERROR || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		say("IOSurface %u (%dx%d, %zu bytes a row) is not made a texture to draw into: error %#x, framebuffer %#x",
		    IOSurfaceGetID(made), width, height, IOSurfaceGetBytesPerRow(made), error, glCheckFramebufferStatus(GL_FRAMEBUFFER));
		wrong++;
		return;
	}
	say("IOSurface %u (%dx%d, %zu bytes a row) is a texture: the V3D draws into the surface's memory", IOSurfaceGetID(made), width,
	    height, IOSurfaceGetBytesPerRow(made));
	glViewport(0, 0, width, height);
	glDisable(GL_SCISSOR_TEST);
	glClearColor(64 / 255.f, 128 / 255.f, 191 / 255.f, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(width / 2, 0, width - width / 2, height);
	glClearColor(1, 0, 128 / 255.f, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
	glFinish();
	expect_in_memory("surface, left, in memory", made, 10, 10, 64, 128, 191, 255);
	expect_in_memory("surface, right, in memory", made, width - 10, height - 10, 255, 0, 128, 255);
	expect("surface, left, read by GL", 10, 10, 64, 128, 191, 255);
	glClearColor(0, 1, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glFinish();
	expect_in_memory("surface, drawn again, in memory", made, 10, 10, 0, 255, 0, 255);
	expect_in_memory("surface, drawn again, far corner", made, width - 10, height - 10, 0, 255, 0, 255);

	/* a frame from a texture of the library's own into the surface, upside down, as the window server's ends */
	source = target(width, height, 0, &source_texture);
	glBindFramebuffer(GL_FRAMEBUFFER, source);
	glViewport(0, 0, width, height);
	glClearColor(0.5f, 0.25f, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glFinish();
	began = milliseconds();
	for (int i = 0; i < 10; i++) {
		glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
		glBlitFramebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		glFinish();
	}
	say("%dx%d: a frame copied into the surface by the V3D, upside down: %.2f ms", width, height, (milliseconds() - began) / 10);
	expect_in_memory("surface, a frame copied in", made, width / 2, height / 2, 128, 64, 255, 255);
	began = milliseconds();
	for (int i = 0; i < 10; i++) {
		if (IOSurfaceLock(made, kIOSurfaceLockReadOnly, NULL) == 0) {
			IOSurfaceUnlock(made, kIOSurfaceLockReadOnly, NULL);
		}
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
		glClear(GL_COLOR_BUFFER_BIT);
		glFinish();
	}
	say("%dx%d: ... and with a lock of the surface for the processor's reading after each: %.2f ms", width, height,
	    (milliseconds() - began) / 10);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &framebuffer);
	glDeleteFramebuffers(1, &source);
	glDeleteTextures(1, &texture);
	glDeleteTextures(1, &source_texture);
	glFinish();
	CFRelease(made);
}

/* the files under DIR and their bytes (Mesa's shader cache: a directory of the driver, then files by their hash) */
static void
cache_count(const char *dir, unsigned *files, unsigned long long *bytes)
{
	char *paths[] = { (char *)dir, NULL };
	FTS *fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
	FTSENT *e;

	*files = 0;
	*bytes = 0;
	if (fts == NULL) {
		return;
	}
	while ((e = fts_read(fts)) != NULL) {
		if (e->fts_info == FTS_F) {
			(*files)++;
			*bytes += (unsigned long long)e->fts_statp->st_size;
		}
	}
	fts_close(fts);
}

int
main(int argc, char **argv)
{
	unsigned cache_before = 0, cache_after = 0;
	unsigned long long cache_bytes = 0;
	static unsigned char window[16 * 16 * 4];
	const int attributes[] = {
		OSMESA_FORMAT, OSMESA_RGBA, OSMESA_DEPTH_BITS, 24, OSMESA_STENCIL_BITS, 8,
		OSMESA_PROFILE, OSMESA_ES_PROFILE, OSMESA_CONTEXT_MAJOR_VERSION, 3, OSMESA_CONTEXT_MINOR_VERSION, 0,
		0
	};
	int count = argc > 1 ? atoi(argv[1]) : 30, width = argc > 3 ? atoi(argv[2]) : 1920, height = argc > 3 ? atoi(argv[3]) : 1080;
	const char *wait = getenv("TVPI_GL_WAIT");
	const char *renderer;
	OSMesaContext context;
	int software, fd = open("/dev/console", O_WRONLY | O_NOCTTY);

	if (fd >= 0) {
		console = fd;
	}
	if (getenv("TVPI_GL_SOFTWARE") != NULL) {
		setenv("OSMESA_SOFTWARE", "1", 1);
		say("the software driver was asked for");
	} else if (!have_v3d(wait ? atoi(wait) : 90)) {
		say("no V3D service in the kernel: Mesa will draw in software");
	}
	{
		/* tvpi: Mesa's shader cache (-Dshader-cache=enabled) where it lasts from boot to boot, a directory for each user
		 * (configd's test is root's, the window server need not be); MESA_SHADER_CACHE_DIR set already wins */
		char dir[64];

		snprintf(dir, sizeof(dir), "/private/var/tmp/mesa-shaders-%u", (unsigned) getuid());
		setenv("MESA_SHADER_CACHE_DIR", dir, 0);
		cache_count(getenv("MESA_SHADER_CACHE_DIR"), &cache_before, &cache_bytes);
	}
	context = OSMesaCreateContextAttribs(attributes, NULL);
	if (context == NULL || !OSMesaMakeCurrent(context, window, GL_UNSIGNED_BYTE, 16, 16)) {
		say("FAIL: no OpenGL ES context (%p)", (void *)context);
		return 1;
	}
	renderer = (const char *)glGetString(GL_RENDERER);
	say("%s; %s; %s", glGetString(GL_VENDOR), renderer, glGetString(GL_VERSION));
	software = renderer == NULL || strstr(renderer, "V3D") == NULL;
	pictures();
	if (software) {
		/* (the software driver takes seconds over a frame of the screen's size; the numbers are the V3D's to give) */
		count = 1;
		width = 320;
		height = 180;
	}
	if (count > 0) {
		frames(count, width, height);
	}
	surface(software, width, height);
	/* (the V3D's compiled shaders are kept from boot to boot: on a boot after the first, none is added; written out now,
	 * as a Pi is often switched off without a shutdown) */
	sync();
	cache_count(getenv("MESA_SHADER_CACHE_DIR"), &cache_after, &cache_bytes);
	say("shader cache %s: %u files before, %u after (%llu KB)%s", getenv("MESA_SHADER_CACHE_DIR"), cache_before, cache_after,
	    cache_bytes >> 10, cache_after == 0 ? ": NOT WRITTEN" : cache_after == cache_before ? ": every shader found in it" : "");
	if (glGetError() != GL_NO_ERROR) {
		say("OpenGL ES reports an error");
		wrong++;
	}
	say("%s: %d of %d pixels as expected, drawn by %s", wrong == 0 ? "PASS" : "FAIL", checks - wrong < 0 ? 0 : checks - wrong, checks,
	    software ? "the software driver" : "the V3D");
	return wrong != 0;
}
