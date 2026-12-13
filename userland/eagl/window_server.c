/*
 * The window server on OpenGL ES (part of libtvpi-gl.dylib, loaded into backboardd by libtvpi).
 *
 * tvOS 26.4's CA::WindowServer::AccelServer::renderer() makes its renderer on a Metal context and on
 * nothing else:
 *
 *     if (display->metal == NULL && (display->metal = CAMetalContextCreate()) == NULL)
 *             return NULL;                                     -- the caller then draws in software
 *     context = CA::OGL::new_metal_context(display->metal, NULL, 0, 0, 4, name);
 *     ... a CA::OGL::Renderer around `context` ...
 *
 * QuartzCore still has its OpenGL ES context (CA::OGL::GLESContext, made by the static gles_new_context()
 * for CARenderer), and what the window server does with a context it does through CA::OGL::Context, whatever
 * the context is. So renderer() is changed, in this process's memory, to
 *
 *     display->metal = CAMetalContextCreate();                 -- NULL here: there is no Metal device
 *     context = tvpi_gl_context(display->metal);               -- ours, below; NULL: as before, software
 *
 * and ours makes an EAGLContext (eagl.c stands behind the class) and hands it to gles_new_context().
 *
 * Nothing had used that context for the window server's display in a long time, and it shows. Two things the
 * Metal context does for a surface, the OpenGL ES one does not, and CA::OGL::Context::push_surface() stops the
 * program over the first ("found != slist->end ()"):
 *
 *   - a surface has to be in the context's list of surfaces (CA::OGL::Context::track_surface()) before it is drawn
 *     into. GLESContext::make_buffer_current() makes the display's surface and does not put it there, and
 *     GLESContext::create_surface_from_iosurface() does not either. Both are put there here.
 *   - GLESContext::release_display_surface() frees the display's surface without taking it out of that list
 *     (the Metal context goes through CA::OGL::Context::release_surface(), which does). Taken out here first.
 *
 * The addresses are those of tvOS 26.4 (23L243, AppleTV5,3) QuartzCore 1195.9 in the shared cache, before the
 * slide. Every instruction that is replaced is compared with what that build has there first, and nothing is
 * changed unless all of them match.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern const void *_dyld_get_shared_cache_range(size_t *length);
void tvpi_eagl_share_surfaces(int share);       /* eagl.c */
struct hakios_gl;
int hakios_gl_surface_texture(struct hakios_gl *gl, uint32_t surface);      /* gl_osmesa.c */
extern void glFinish(void);

#define CACHE_BASE              0x180000000UL
#define CA_GLES_NEW_CONTEXT     0x18ac4ad7cUL   /* gles_new_context(void *, void *, unsigned) */
#define CA_TRACK_SURFACE        0x18abeb3d8UL   /* CA::OGL::Context::track_surface(CA::OGL::Surface *) */
#define CA_LIST_PREPEND         0x18ab34594UL   /* x_list_prepend(list, item) */
#define CA_RENDERER_NO_METAL    0x18ab9dfe4UL   /* AccelServer::renderer(): cbz x0, <return no renderer> */
#define CA_RENDERER_CONTEXT     0x18ab9dfe8UL   /* ... the six instructions of new_metal_context()'s arguments, and its bl */
#define CA_RENDERER_GOES_ON     0x18ab9e004UL   /* ... str x0, [x19, #0x588]: the context is kept */
#define CA_RENDERER_NONE        0x18ab9e12cUL   /* ... returns the renderer it has, or none */
#define CA_BUFFER_MADE          0x18abe45c4UL   /* GLESContext::make_buffer_current(): the new surface into the context's list of display surfaces */
#define CA_BUFFER_GOES_ON       0x18abe4604UL   /* ... and on to push_surface() */
#define CA_RELEASE_DISPLAY      0x18abe51d8UL   /* GLESContext::release_display_surface(WindowServer::Surface *, void *) */
#define CA_GLES_VTABLE          0x1e86c5a60UL   /* where a GLESContext's table of virtual functions starts */
#define CA_SURFACE_FROM_IOSURFACE 0x18abe3894UL /* GLESContext::create_surface_from_iosurface(int, int, int, IOSurface *): entry 0x2d0 */

/* of a CA::OGL::Surface, and of a CA::OGL::Context */
#define SURFACE_NEXT            0x10            /* the next surface of the context's list it is in */
#define SURFACE_KIND            0x5c            /* bit 0x400: the list at CONTEXT_SURFACES + 8, else the one at CONTEXT_SURFACES */
#define SURFACE_CONTEXT         0xa0
#define CONTEXT_SURFACES        0x58
#define CONTEXT_DISPLAY_SURFACES 0xb00          /* GLESContext's list of the surfaces it made for the display */

static void
say(const char *format, ...)
{
	char line[512];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	write(2, line, n > (int)sizeof(line) - 1 ? sizeof(line) - 1 : (size_t)n);
}

static uintptr_t
slide(void)
{
	size_t length;

	return (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;
}

/* ---- the context ------------------------------------------------------------------------------------ */

/* Mesa's (libOSMesa), for the look at what it draws below */
extern const unsigned char *glGetString(unsigned name);
extern void glGenTextures(int n, unsigned *textures), glDeleteTextures(int n, const unsigned *textures);
extern void glBindTexture(unsigned target, unsigned texture), glTexParameteri(unsigned target, unsigned name, int value);
extern void glTexImage2D(unsigned target, int level, int internal, int width, int height, int border, unsigned format,
    unsigned type, const void *pixels);
extern void glGenFramebuffers(int n, unsigned *framebuffers), glDeleteFramebuffers(int n, const unsigned *framebuffers);
extern void glBindFramebuffer(unsigned target, unsigned framebuffer);
extern void glFramebufferTexture2D(unsigned target, unsigned attachment, unsigned to, unsigned texture, int level);
extern unsigned glCheckFramebufferStatus(unsigned target);
extern void glViewport(int x, int y, int width, int height), glScissor(int x, int y, int width, int height);
extern void glEnable(unsigned what), glDisable(unsigned what);
extern void glClearColor(float red, float green, float blue, float alpha), glClear(unsigned mask);
extern void glReadPixels(int x, int y, int width, int height, unsigned format, unsigned type, void *pixels);
extern unsigned glGetError(void);

/* Has the kernel its GPU driver's service yet (iokit/Kernel/MiniV3D.cpp: it starts some seconds after IOKit)? */
static int
gpu_there(void)
{
	static void *(*matching)(const char *);
	static unsigned (*service)(unsigned, void *);
	static int (*release)(unsigned);
	unsigned found;

	if (service == NULL) {
		void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);

		matching = iokit ? (void *(*)(const char *))dlsym(iokit, "IOServiceMatching") : NULL;
		service = iokit ? (unsigned (*)(unsigned, void *))dlsym(iokit, "IOServiceGetMatchingService") : NULL;
		release = iokit ? (int (*)(unsigned))dlsym(iokit, "IOObjectRelease") : NULL;
		if (matching == NULL || service == NULL) {
			service = NULL;
			return 0;
		}
	}
	found = service(0, matching("MiniV3D"));
	if (found != 0 && release != NULL) {
		release(found);
	}
	return found != 0;
}

/*
 * A look at what the context draws before the window server is given it: a texture cleared to one colour, a
 * corner of it to another, two pixels read back. A GPU that draws nothing, or something else, is found out
 * here, where the software renderer can still take over, and not by a screen that stays black.
 */
static int
draws_right(void)
{
	static const unsigned char expected[2][4] = { { 64, 128, 191, 255 }, { 255, 0, 128, 255 } };
	unsigned char seen[2][4] = { { 0 } };
	unsigned texture = 0, framebuffer = 0, status;
	int right = 1;

	while (glGetError() != 0) {
	}
	glGenTextures(1, &texture);
	glBindTexture(0x0de1, texture);                                         /* GL_TEXTURE_2D */
	glTexParameteri(0x0de1, 0x2801, 0x2600);                                /* minified, magnified: the nearest pixel */
	glTexParameteri(0x0de1, 0x2800, 0x2600);
	glTexImage2D(0x0de1, 0, 0x1908, 64, 64, 0, 0x1908, 0x1401, NULL);       /* GL_RGBA, GL_UNSIGNED_BYTE */
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(0x8d40, framebuffer);
	glFramebufferTexture2D(0x8d40, 0x8ce0, 0x0de1, texture, 0);
	status = glCheckFramebufferStatus(0x8d40);
	glViewport(0, 0, 64, 64);
	glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
	glClear(0x4000);
	glEnable(0x0c11);                                                       /* GL_SCISSOR_TEST */
	glScissor(32, 32, 32, 32);
	glClearColor(1.0f, 0.0f, 0.5f, 1.0f);
	glClear(0x4000);
	glDisable(0x0c11);
	glReadPixels(8, 8, 1, 1, 0x1908, 0x1401, seen[0]);
	glReadPixels(48, 48, 1, 1, 0x1908, 0x1401, seen[1]);
	for (unsigned i = 0; i < 2; i++) {
		for (unsigned c = 0; c < 4; c++) {
			int off = (int)seen[i][c] - (int)expected[i][c];

			right = right && off >= -2 && off <= 2;
		}
	}
	right = right && status == 0x8cd5;                                      /* GL_FRAMEBUFFER_COMPLETE */
	say("tvpi-gl: a look at what it draws: %u %u %u %u and %u %u %u %u (wanted %u %u %u %u and %u %u %u %u), framebuffer %#x, "
	    "error %#x: %s\n", seen[0][0], seen[0][1], seen[0][2], seen[0][3], seen[1][0], seen[1][1], seen[1][2], seen[1][3],
	    expected[0][0], expected[0][1], expected[0][2], expected[0][3], expected[1][0], expected[1][1], expected[1][2],
	    expected[1][3], status, glGetError(), right ? "right" : "WRONG");
	/* as it was: CoreAnimation sets its own state up after this */
	glBindFramebuffer(0x8d40, 0);
	glBindTexture(0x0de1, 0);
	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glScissor(0, 0, 0, 0);
	return right;
}

/*
 * The same look at a frame drawn into an IOSurface's own memory (the kernel's GPU driver makes a buffer of the
 * surface; eagl.c then has the GPU put the window server's frame straight into the surface the display shows), read
 * by the processor from the surface: twice, the second time memory it has read before, which must not come from its
 * cache. 1: right. 0: wrong -- then frames are copied into their surfaces by the processor, as with any other driver.
 * -1: the library does not make textures of surfaces (the software driver).
 */
static int
surface_draws_right(void)
{
	static const unsigned char expected[3][4] = { { 64, 128, 191, 255 }, { 255, 0, 128, 255 }, { 0, 255, 64, 255 } };
	unsigned char seen[3][4] = { { 0 } };
	const void *keys[4] = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat };
	const int numbers[4] = { 256, 64, 4, 0x42475241 };      /* 'BGRA' */
	const void *values[4];
	CFDictionaryRef properties;
	IOSurfaceRef surface;
	unsigned texture = 0, framebuffer = 0, status = 0;
	int right = 1, made;

	for (unsigned i = 0; i < 4; i++) {
		values[i] = CFNumberCreate(NULL, kCFNumberIntType, &numbers[i]);
	}
	properties = CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	surface = IOSurfaceCreate(properties);
	CFRelease(properties);
	for (unsigned i = 0; i < 4; i++) {
		CFRelease(values[i]);
	}
	if (surface == NULL) {
		say("tvpi-gl: no IOSurface to look at a frame in\n");
		return 0;
	}
	while (glGetError() != 0) {
	}
	glGenTextures(1, &texture);
	glBindTexture(0x0de1, texture);
	made = hakios_gl_surface_texture(NULL, IOSurfaceGetID(surface));
	if (made) {
		glGenFramebuffers(1, &framebuffer);
		glBindFramebuffer(0x8d40, framebuffer);
		glFramebufferTexture2D(0x8d40, 0x8ce0, 0x0de1, texture, 0);
		status = glCheckFramebufferStatus(0x8d40);
		glViewport(0, 0, 256, 64);
		for (unsigned round = 0; round < 2; round++) {
			glClearColor(round == 0 ? 0.25f : 0.0f, round == 0 ? 0.5f : 1.0f, round == 0 ? 0.75f : 0.25f, 1.0f);
			glClear(0x4000);
			if (round == 0) {
				glEnable(0x0c11);
				glScissor(128, 32, 128, 32);
				glClearColor(1.0f, 0.0f, 0.5f, 1.0f);
				glClear(0x4000);
				glDisable(0x0c11);
			}
			glFinish();
			if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) == 0) {
				const unsigned char *base = IOSurfaceGetBaseAddress(surface);
				size_t row = IOSurfaceGetBytesPerRow(surface);

				for (unsigned i = round == 0 ? 0 : 2; i < (round == 0 ? 2u : 3u); i++) {
					const unsigned char *pixel = base + (i == 1 ? 48 * row + 200 * 4 : 8 * row + 8 * 4);

					seen[i][0] = pixel[2];
					seen[i][1] = pixel[1];
					seen[i][2] = pixel[0];
					seen[i][3] = pixel[3];
				}
				IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
			}
		}
		for (unsigned i = 0; i < 3; i++) {
			for (unsigned c = 0; c < 4; c++) {
				int off = (int)seen[i][c] - (int)expected[i][c];

				right = right && off >= -2 && off <= 2;
			}
		}
		right = right && status == 0x8cd5;
		say("tvpi-gl: a look at what it draws into an IOSurface's memory: %u %u %u %u, %u %u %u %u, then %u %u %u %u (wanted %u %u "
		    "%u %u, %u %u %u %u, then %u %u %u %u), framebuffer %#x, error %#x: %s\n", seen[0][0], seen[0][1], seen[0][2],
		    seen[0][3], seen[1][0], seen[1][1], seen[1][2], seen[1][3], seen[2][0], seen[2][1], seen[2][2], seen[2][3],
		    expected[0][0], expected[0][1], expected[0][2], expected[0][3], expected[1][0], expected[1][1], expected[1][2],
		    expected[1][3], expected[2][0], expected[2][1], expected[2][2], expected[2][3], status, glGetError(),
		    right ? "right" : "WRONG");
		glBindFramebuffer(0x8d40, 0);
		glDeleteFramebuffers(1, &framebuffer);
	}
	glBindTexture(0x0de1, 0);
	glDeleteTextures(1, &texture);
	glFinish();
	CFRelease(surface);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glScissor(0, 0, 0, 0);
	while (glGetError() != 0) {
	}
	return made ? right : -1;
}

/*
 * What renderer() calls for its context: a CA::OGL::GLESContext on an EAGLContext of ours, or NULL, and then
 * the window server draws this frame with its software renderer and asks again for the next.
 *
 * TVPI_GL (the environment libtvpi was started with) says how:
 *   1          Mesa's v3d. Not before the kernel has the GPU's service, and not if the look at what it draws
 *              (above) comes out wrong: then the software renderer stays.
 *   force      the same without the look (QEMU's model of the V3D draws nothing; the jobs still go through).
 *   software   Mesa's software driver (libtvpi has set OSMESA_SOFTWARE).
 * TVPI_GL_AFTER=N: not before it has been asked N times (to see the software renderer hand over to this one).
 */
static void *
tvpi_gl_context(void *metal)
{
	/* what gles_new_context() is given: the kind of context wanted (3: OpenGL ES 3) and the EAGLContext */
	struct {
		uint32_t api;
		uint32_t pad;
		id eagl;
	} wanted = { 3, 0, nil };
	void *(*gles_new_context)(void *, void *, unsigned) = (void *(*)(void *, void *, unsigned))(CA_GLES_NEW_CONTEXT + slide());
	const char *how = getenv("TVPI_GL"), *after = getenv("TVPI_GL_AFTER"), *renderer;
	int software = how != NULL && strcmp(how, "software") == 0, force = how != NULL && strcmp(how, "force") == 0;
	Class class = objc_getClass("EAGLContext");
	static unsigned asked, failed, waited;
	static int given_up;
	void *context;

	(void)metal;
	if (given_up) {
		return NULL;
	}
	if (asked++ < (after ? strtoul(after, NULL, 10) : 0)) {
		return NULL;
	}
	if (!software && !gpu_there()) {
		if (waited++ == 0) {
			say("tvpi-gl: the kernel has no GPU service yet: the software renderer until it has\n");
		}
		return NULL;
	}
	if (class == Nil) {
		say("tvpi-gl: no EAGLContext class: the window server stays with its software renderer\n");
		given_up = 1;
		return NULL;
	}
	wanted.eagl = ((id (*)(id, SEL))objc_msgSend)((id)class, sel_registerName("alloc"));
	wanted.eagl = ((id (*)(id, SEL, unsigned long, id))objc_msgSend)(wanted.eagl, sel_registerName("initWithAPI:properties:"), 3, nil);
	if (wanted.eagl == nil) {
		say("tvpi-gl: no OpenGL ES context: the window server stays with its software renderer\n");
		given_up = ++failed >= 3;
		return NULL;
	}
	/* (the context is the calling thread's now: eagl.c's -initWithAPI:properties: made it so) */
	renderer = (const char *)glGetString(0x1f01);                           /* GL_RENDERER */
	if (!software && (renderer == NULL || strstr(renderer, "V3D") == NULL)) {
		say("tvpi-gl: Mesa's driver is \"%s\" and not the V3D's: the window server stays with its software renderer\n",
		    renderer ? renderer : "?");
		given_up = 1;
	} else if (!force && !draws_right()) {
		say("tvpi-gl: the window server stays with its software renderer\n");
		given_up = 1;
	}
	if (given_up) {
		((void (*)(id, SEL))objc_msgSend)(wanted.eagl, sel_registerName("release"));
		return NULL;
	}
	if (!software && !force) {
		int into_surfaces = surface_draws_right();

		if (into_surfaces <= 0) {
			say("tvpi-gl: frames are copied into their surfaces by the processor (%s)\n", into_surfaces < 0 ?
			    "the library makes no texture of a surface" : "drawn into a surface's memory, the frame was not there");
			tvpi_eagl_share_surfaces(0);
		}
	}
	context = gles_new_context(&wanted, NULL, 0);
	say("tvpi-gl: the window server's renderer: CA::OGL::GLESContext %p on EAGLContext %p, drawn by %s (asked %u times, "
	    "%u of them before the GPU was there)\n", context, (void *)wanted.eagl, renderer ? renderer : "?", asked, waited);
	if (context == NULL) {
		given_up = ++failed >= 3;
	}
	return context;
}

/* ---- surfaces into the context's list, and out of it ---------------------------------------------- */

static void **
surfaces_of(void *context, void *surface)
{
	return (void **)((char *)context + CONTEXT_SURFACES + ((*(uint32_t *)((char *)surface + SURFACE_KIND) & 0x400) ? 8 : 0));
}

static int
tracked(void *context, void *surface)
{
	for (void *s = *surfaces_of(context, surface); s != NULL; s = *(void **)((char *)s + SURFACE_NEXT)) {
		if (s == surface) {
			return 1;
		}
	}
	return 0;
}

static void
track(void *context, void *surface)
{
	if (!tracked(context, surface)) {
		((void (*)(void *, void *))(CA_TRACK_SURFACE + slide()))(context, surface);
	}
}

/* make_buffer_current() has made `surface` for the display: what it did there itself, and the list it forgot */
__attribute__((visibility("hidden"), used)) void
tvpi_surface_made(void *context, void *surface)
{
	void **display = (void **)((char *)context + CONTEXT_DISPLAY_SURFACES);
	static unsigned made;

	*display = ((void *(*)(void *, void *))(CA_LIST_PREPEND + slide()))(*display, surface);
	track(context, surface);
	if (made++ < 8) {
		say("tvpi-gl: a surface for the display (%p), now among the context's\n", surface);
	}
}

/* release_display_surface() is about to free `surface` */
__attribute__((visibility("hidden"), used)) void
tvpi_surface_released(void *surface)
{
	void *context = *(void **)((char *)surface + SURFACE_CONTEXT);

	if (context == NULL) {
		return;
	}
	for (void **s = surfaces_of(context, surface); *s != NULL; s = (void **)((char *)*s + SURFACE_NEXT)) {
		if (*s == surface) {
			*s = *(void **)((char *)surface + SURFACE_NEXT);
			*(void **)((char *)surface + SURFACE_NEXT) = NULL;
			break;
		}
	}
}

__attribute__((visibility("hidden"), used)) uintptr_t tvpi_release_resume;     /* release_display_surface() after its first four instructions */

extern void tvpi_made_stub(void), tvpi_release_stub(void);
__asm__(
	"	.text\n"
	"	.p2align 2\n"
	"	.private_extern _tvpi_made_stub\n"
	"_tvpi_made_stub:\n"                    /* called from make_buffer_current(): x19 the context, x20 the surface */
	"	stp	x29, x30, [sp, #-16]!\n"
	"	mov	x29, sp\n"
	"	mov	x0, x19\n"
	"	mov	x1, x20\n"
	"	bl	_tvpi_surface_made\n"
	"	ldp	x29, x30, [sp], #16\n"
	"	ret\n"
	"	.private_extern _tvpi_release_stub\n"
	"_tvpi_release_stub:\n"                 /* in place of release_display_surface()'s first four instructions */
	"	stp	x0, x1, [sp, #-32]!\n"
	"	stp	x29, x30, [sp, #16]\n"
	"	add	x29, sp, #16\n"
	"	mov	x0, x1\n"
	"	bl	_tvpi_surface_released\n"
	"	ldp	x29, x30, [sp, #16]\n"
	"	ldp	x0, x1, [sp], #32\n"
	"	stp	x20, x19, [sp, #-0x20]!\n"      /* (the four) */
	"	stp	x29, x30, [sp, #0x10]\n"
	"	add	x29, sp, #0x10\n"
	"	mov	x19, x1\n"
	"	adrp	x16, _tvpi_release_resume@PAGE\n"
	"	ldr	x16, [x16, _tvpi_release_resume@PAGEOFF]\n"
	"	br	x16\n");

static void *(*surface_from_iosurface)(void *, int, int, int, void *);

static void *
tracked_surface_from_iosurface(void *context, int a, int b, int c, void *iosurface)
{
	void *surface = surface_from_iosurface(context, a, b, c, iosurface);

	if (surface != NULL) {
		track(context, surface);
	}
	return surface;
}

/* ---- the changes ----------------------------------------------------------------------------------- */

#define NOP             0xd503201f
#define LDR_X16(words)  (0x58000010 | ((uint32_t)(words) << 5))        /* ldr x16, <8 bytes `words` instructions on> */
#define BLR_X16         0xd63f0200
#define BR_X16          0xd61f0200
#define B(from, to)     (0x14000000 | (uint32_t)((((to) - (from)) / 4) & 0x03ffffff))
#define CBNZ_X0(from, to) (0xb5000000 | (uint32_t)(((to) - (from)) / 4) << 5)

static const struct change {
	const char *what;
	uintptr_t at;
	unsigned count;
	uint32_t is[7];                 /* what tvOS 26.4's QuartzCore has there */
	uint32_t becomes[7];            /* (0: eight bytes of an address, filled in below) */
	void (*address)(void);
} changes[] = {
	{ "AccelServer::renderer(), no Metal context", CA_RENDERER_NO_METAL, 1, { 0xb4000a40 }, { NOP }, NULL },
	{ "AccelServer::renderer(), its context", CA_RENDERER_CONTEXT, 7,
	  { 0x902eda65, 0x9111c0a5, 0xd2800001, 0x52800002, 0x52800003, 0x52800084, 0x94046296 },
	  { LDR_X16(4), BLR_X16, CBNZ_X0(CA_RENDERER_CONTEXT + 8, CA_RENDERER_GOES_ON), B(CA_RENDERER_CONTEXT + 12, CA_RENDERER_NONE),
	    0, 0, NOP }, (void (*)(void))tvpi_gl_context },
	{ "GLESContext::make_buffer_current(), its new surface", CA_BUFFER_MADE, 5,
	  { 0xf9458260, 0xaa1403e1, 0x97fd3ff2, 0xf9058260, 0x1400000c },
	  { LDR_X16(3), BLR_X16, B(CA_BUFFER_MADE + 8, CA_BUFFER_GOES_ON), 0, 0 }, tvpi_made_stub },
	{ "GLESContext::release_display_surface()", CA_RELEASE_DISPLAY, 4,
	  { 0xa9be4ff4, 0xa9017bfd, 0x910043fd, 0xaa0103f3 },
	  { LDR_X16(2), BR_X16, 0, 0 }, tvpi_release_stub },
};
#define CHANGES (sizeof(changes) / sizeof(changes[0]))

static const struct {
	uintptr_t at;
	uint32_t is[2];
} relied_on[] = {
	{ CA_GLES_NEW_CONTEXT, { 0xb9400008, 0x71000d1f } },   /* ldr w8, [x0]; cmp w8, #3 */
	{ CA_TRACK_SURFACE, { 0xd10183ff, 0xa90357f6 } },
	{ CA_LIST_PREPEND, { 0xa9be4ff4, 0xa9017bfd } },
};

static kern_return_t
protect(uintptr_t at, size_t length, vm_prot_t how)
{
	vm_address_t page = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
	vm_size_t size = (((vm_address_t)at + length + vm_page_size - 1) & ~(vm_address_t)(vm_page_size - 1)) - page;

	return vm_protect(mach_task_self(), page, size, FALSE, how);
}

__attribute__((constructor)) static void
window_server_on_opengl(void)
{
	uintptr_t by = slide();
	uintptr_t *entry = (uintptr_t *)(CA_GLES_VTABLE + 0x2d0 + by);
	kern_return_t kr;

	for (unsigned i = 0; i < sizeof(relied_on) / sizeof(relied_on[0]); i++) {
		if (memcmp((const void *)(relied_on[i].at + by), relied_on[i].is, sizeof(relied_on[i].is)) != 0) {
			say("tvpi-gl: this is not the QuartzCore this was written for (%#lx): the window server is left alone\n",
			    relied_on[i].at);
			return;
		}
	}
	for (unsigned i = 0; i < CHANGES; i++) {
		if (memcmp((const void *)(changes[i].at + by), changes[i].is, changes[i].count * sizeof(uint32_t)) != 0) {
			say("tvpi-gl: this is not the QuartzCore this was written for (%s): the window server is left alone\n",
			    changes[i].what);
			return;
		}
	}
	if (*entry != CA_SURFACE_FROM_IOSURFACE + by) {
		say("tvpi-gl: this is not the QuartzCore this was written for (GLESContext's functions): the window server is left alone\n");
		return;
	}
	tvpi_release_resume = CA_RELEASE_DISPLAY + 16 + by;

	/* a table of functions is read-only memory shared by every process: a private copy of its page */
	kr = protect((uintptr_t)entry, sizeof(*entry), VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr != KERN_SUCCESS) {
		say("tvpi-gl: cannot make GLESContext's functions writable (%d): the window server is left alone\n", kr);
		return;
	}
	surface_from_iosurface = (void *(*)(void *, int, int, int, void *))*entry;
	*entry = (uintptr_t)tracked_surface_from_iosurface;
	protect((uintptr_t)entry, sizeof(*entry), VM_PROT_READ);

	/* so is code. The context comes last: without the rest it is not to be had */
	for (unsigned n = CHANGES; n-- > 0;) {
		const struct change *c = &changes[n];
		uint32_t *code = (uint32_t *)(c->at + by);
		uint32_t becomes[7];
		uintptr_t address = (uintptr_t)c->address;

		memcpy(becomes, c->becomes, sizeof(becomes));
		for (unsigned i = 0; i + 1 < c->count; i++) {
			if (becomes[i] == 0 && becomes[i + 1] == 0) {
				memcpy(&becomes[i], &address, sizeof(address));
				break;
			}
		}
		kr = protect((uintptr_t)code, c->count * sizeof(uint32_t), VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
		if (kr != KERN_SUCCESS) {
			say("tvpi-gl: cannot make %s writable (%d)%s\n", c->what, kr, n == CHANGES - 1 ? ": the window server is left alone" : "");
			return;
		}
		memcpy(code, becomes, c->count * sizeof(uint32_t));
		kr = protect((uintptr_t)code, c->count * sizeof(uint32_t), VM_PROT_READ | VM_PROT_EXECUTE);
		sys_icache_invalidate(code, c->count * sizeof(uint32_t));
		if (kr != KERN_SUCCESS) {
			say("tvpi-gl: %s was changed but its page cannot be made code again (%d)\n", c->what, kr);
			return;
		}
	}
	say("tvpi-gl: CA::WindowServer::AccelServer::renderer() asks for an OpenGL ES context of ours\n");
}
