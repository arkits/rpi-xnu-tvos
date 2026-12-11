/*
 * libtvpi.dylib: small fixes inside stock tvOS daemons for the Raspberry Pi port.
 *
 * The kernel adds DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib when it execs the programs that
 * need it (kern.exec_inject; launchd strips DYLD_* from job environments), and dyld honours it because
 * the kernel's AMFI stand-in allows it. After HakiOS' userland/userland/src/inject.c.
 *
 *   containermanagerd
 *       With kernel personas, it asks usermanagerd for the personas of the mobile user. Apple TV
 *       creates them during setup, which is not run here, so it finds none, refuses every request
 *       ("client had incorrect persona") and exits. backboardd then aborts on a nil system
 *       container path, and the UI never starts. Told that personas are not supported, it serves
 *       containers by POSIX user alone, as on a device without personas.
 *
 *   backboardd
 *       CoreAnimation's window server has no GPU here and draws with its software renderer. tvOS then
 *       copies each finished frame into the display's page surface with the hardware scaler
 *       (CA::WindowServer::IOSurface::copy_iosurface, through IOSurfaceAccelerator and
 *       AppleM2ScalerCSCDriver). The Pi has no such scaler: every copy failed and every swap was
 *       cancelled, so nothing reached the screen. The copy is done here with the CPU instead.
 *
 *   PineBoard
 *       To wake the TV it powers the HDMI port: -[SSDisplay setState:completion:] (ATVSystemState)
 *       drives an IOAVController, which the Pi doesn't have, so the completion always reports an
 *       error. PineBoard then never closes its "WakeComplete" latch, and the window server gets no
 *       new frames after the first: the setup screens are never shown. The Pi's framebuffer is
 *       always on, so the state change is reported done.
 *
 *   any program, with OS_ACTIVITY_DT_MODE set (boot-arg exec_env=NAME,...:OS_ACTIVITY_DT_MODE=YES)
 *       The unified log then also goes to stderr, which for apps and XPC services is /dev/null.
 *       It is pointed at /dev/console instead, so their log reaches the serial port.
 *
 * Objective-C methods are replaced by name. C++ virtual functions are replaced in their virtual
 * table, at the address it has in tvOS 23L243's shared cache, after checking that the entry holds
 * the function expected there. Each hook logs what it did on stderr, which the job sends to the
 * console.
 */
#import <Foundation/Foundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <mach/mach.h>
#include <stdint.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>

extern const char *getprogname(void);

static BOOL
no(__unused id self, __unused SEL selector)
{
	return NO;
}

static int
replace_class_method(const char *class_name, const char *selector, IMP imp)
{
	Class cls = objc_getClass(class_name);
	Method method = cls ? class_getClassMethod(cls, sel_registerName(selector)) : NULL;

	if (method == NULL) {
		return 0;
	}
	method_setImplementation(method, imp);
	fprintf(stderr, "libtvpi: %s: +[%s %s] replaced\n", getprogname(), class_name, selector);
	return 1;
}

static int
replace_instance_method(const char *class_name, const char *selector, IMP imp)
{
	Class cls = objc_getClass(class_name);
	Method method = cls ? class_getInstanceMethod(cls, sel_registerName(selector)) : NULL;

	if (method == NULL) {
		return 0;
	}
	method_setImplementation(method, imp);
	fprintf(stderr, "libtvpi: %s: -[%s %s] replaced\n", getprogname(), class_name, selector);
	return 1;
}

/* ---- C++ virtual tables in the shared cache --------------------------------------------------- */

extern const void *_dyld_get_shared_cache_range(size_t *length);
#define CACHE_BASE 0x180000000UL                /* where the cache was built to be, before the slide */

/* Replace one entry of a virtual table (unslid address `slot`) that must now hold `expected` (unslid). */
static void *
replace_virtual(const char *what, uintptr_t slot, uintptr_t expected, void *replacement)
{
	size_t length;
	uintptr_t slide = (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;
	uintptr_t *entry = (uintptr_t *)(slot + slide);
	vm_address_t page = (vm_address_t)entry & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr;
	void *original;

	if (*entry != expected + slide) {
		fprintf(stderr, "libtvpi: %s: found %#lx, expected %#lx; left alone\n", what, *entry - slide, expected);
		return NULL;
	}
	/* the tables are in read-only memory shared by every process: a private writable copy of the page */
	kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "libtvpi: %s: cannot make the table writable (%d)\n", what, kr);
		return NULL;
	}
	original = (void *)*entry;
	*entry = (uintptr_t)replacement;
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ);
	fprintf(stderr, "libtvpi: %s: %s replaced\n", getprogname(), what);
	return original;
}

/* ---- backboardd: copy a frame without the scaler ---------------------------------------------- */

/* tvOS 26.4 23L243 (AppleTV5,3) QuartzCore */
#define VT_WS_IOSURFACE         0x1e86d71b0UL   /* vtable for CA::WindowServer::IOSurface */
#define VSLOT(vtable, offset)   ((vtable) + 0x10 + (offset))
#define CA_COPY_IOSURFACE       0x18acd4288UL   /* CA::WindowServer::IOSurface::copy_iosurface(Surface*, ...) */
#define WS_IOSURFACE_REF        0x70            /* CA::WindowServer::IOSurface::iosurface() reads this field */

typedef bool (*copy_iosurface_fn)(void *dst, void *src, uint32_t flags, uint32_t arg, void *rect1, void *rect2,
    void *stats, float scale);
static copy_iosurface_fn orig_copy_iosurface;
static unsigned copies;

/*
 * dst->copy_iosurface(src, ...): the frame the software renderer drew (src) into the display's page (dst),
 * scaled to it when the sizes differ (nearest pixel). Both are 32-bit BGRA here.
 */
static bool
cpu_copy_iosurface(void *dst, void *src, uint32_t flags, uint32_t arg, void *rect1, void *rect2, void *stats, float scale)
{
	IOSurfaceRef d = *(IOSurfaceRef *)((char *)dst + WS_IOSURFACE_REF);
	IOSurfaceRef s = NULL;
	void **vtable = src ? *(void ***)src : NULL;

	(void)flags; (void)arg; (void)rect1; (void)rect2; (void)stats; (void)scale;
	if (vtable != NULL) {
		IOSurfaceRef (*iosurface)(void *) = (IOSurfaceRef (*)(void *))vtable[(0xa8) / sizeof(void *)];
		s = iosurface(src);
	}
	if (d == NULL || s == NULL || IOSurfaceGetBytesPerElement(d) != 4 || IOSurfaceGetBytesPerElement(s) != 4) {
		if (copies++ < 4) {
			fprintf(stderr, "libtvpi: copy_iosurface: surfaces %p %p not both 32-bit; left to CoreAnimation\n", s, d);
		}
		return orig_copy_iosurface(dst, src, flags, arg, rect1, rect2, stats, scale);
	}
	size_t sw = IOSurfaceGetWidth(s), sh = IOSurfaceGetHeight(s), sbpr = IOSurfaceGetBytesPerRow(s);
	size_t dw = IOSurfaceGetWidth(d), dh = IOSurfaceGetHeight(d), dbpr = IOSurfaceGetBytesPerRow(d);

	IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
	IOSurfaceLock(d, 0, NULL);
	const uint8_t *sp = IOSurfaceGetBaseAddress(s);
	uint8_t *dp = IOSurfaceGetBaseAddress(d);
	if (sp != NULL && dp != NULL) {
		if (sw == dw && sh == dh) {
			for (size_t y = 0; y < dh; y++) {
				memcpy(dp + y * dbpr, sp + y * sbpr, dw * 4);
			}
		} else {
			for (size_t y = 0; y < dh; y++) {
				const uint32_t *srow = (const uint32_t *)(sp + (y * sh / dh) * sbpr);
				uint32_t *drow = (uint32_t *)(dp + y * dbpr);
				for (size_t x = 0; x < dw; x++) {
					drow[x] = srow[x * sw / dw];
				}
			}
		}
	}
	IOSurfaceUnlock(d, 0, NULL);
	IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
	if (copies++ < 4) {
		fprintf(stderr, "libtvpi: copy_iosurface: %zux%zu -> %zux%zu by CPU%s\n", sw, sh, dw, dh,
		    sp && dp ? "" : " (no address: not copied)");
	}
	return sp != NULL && dp != NULL;
}

/*
 * CoreAnimation looks for the scaler once (CA::ScalerUtil::get_io_service: AppleM2ScalerCSCDriver, else
 * AppleM2ScalerParavirtDriver) and, without one, never even tries copy_iosurface (copy_surface takes it to
 * mean "cannot copy"). Its answer is kept in two statics: they are given the framebuffer's service here, as
 * if found, and the copy itself is ours (above), so nothing ever asks that service to scale anything.
 */
#define CA_SCALER_ONCE          0x1f398b1f0UL   /* CA::ScalerUtil::get_io_service()::once */
#define CA_SCALER_SERVICE       0x1f398b1f8UL   /* CA::ScalerUtil::get_io_service()::scaler_service */

/* IOKit has no public framework in the tvOS SDK: its two calls are looked up in the device's copy */
static mach_port_t
framebuffer_service(void)
{
	void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
	CFMutableDictionaryRef (*matching)(const char *) = iokit ? dlsym(iokit, "IOServiceMatching") : NULL;
	mach_port_t (*get)(mach_port_t, CFDictionaryRef) = iokit ? dlsym(iokit, "IOServiceGetMatchingService") : NULL;

	return matching && get ? get(MACH_PORT_NULL, matching("IOMobileFramebuffer")) : MACH_PORT_NULL;
}

static void
pretend_scaler(void)
{
	size_t length;
	uintptr_t slide = (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;
	long *once = (long *)(CA_SCALER_ONCE + slide);
	uint32_t *service = (uint32_t *)(CA_SCALER_SERVICE + slide);
	mach_port_t fb;

	if (*once != 0 || *service != 0) {
		fprintf(stderr, "libtvpi: scaler: once %ld, service %u: already looked for; left alone\n", *once, *service);
		return;
	}
	fb = framebuffer_service();
	if (fb == MACH_PORT_NULL) {
		fprintf(stderr, "libtvpi: scaler: no IOMobileFramebuffer service to stand in\n");
		return;
	}
	*service = fb;
	*once = ~0L;                    /* dispatch_once's "done" */
	fprintf(stderr, "libtvpi: %s: CoreAnimation's scaler is the framebuffer's service (%u); frames copied by CPU\n",
	    getprogname(), fb);
}

static void
window_server_fixes(void)
{
	pretend_scaler();
	orig_copy_iosurface = (copy_iosurface_fn)replace_virtual("CA::WindowServer::IOSurface::copy_iosurface",
	    VSLOT(VT_WS_IOSURFACE, 0xb8), CA_COPY_IOSURFACE, (void *)cpu_copy_iosurface);
}

/* ---- containermanagerd ------------------------------------------------------------------------- */

static int
container_manager_fixes(void)
{
	return replace_class_method("MCMUserIdentityCache", "personasAreSupported", (IMP)no);
}

/* ---- PineBoard ---------------------------------------------------------------------------------- */

static int display_state_calls;

/* -[SSDisplay setState:completion:]: completion(BOOL ok, NSError *error), on SSDisplay's queue */
static void
display_set_state(__unused id self, __unused SEL selector, long long state, void (^completion)(BOOL, NSError *))
{
	if (display_state_calls++ < 4) {
		fprintf(stderr, "libtvpi: PineBoard: display state %lld: done (no HDMI port to drive)\n", state);
	}
	if (completion != nil) {
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			completion(YES, nil);
		});
	}
}

static int
pineboard_fixes(void)
{
	return replace_instance_method("SSDisplay", "setState:completion:", (IMP)display_set_state);
}

/* ---- start --------------------------------------------------------------------------------------- */

/* a class may be in a framework loaded after us: try again as images are added */
static int (*pending_fixes)(void);
static int fixes_done;

static void
image_added(__unused const struct mach_header *mh, __unused intptr_t slide)
{
	if (!fixes_done && pending_fixes != NULL) {
		fixes_done = pending_fixes();
	}
}

static void
apply_fixes(int (*fixes)(void))
{
	fixes_done = fixes();
	if (!fixes_done) {
		pending_fixes = fixes;
		_dyld_register_func_for_add_image(image_added);
	}
}

/* stderr to the console when the unified log is mirrored there and stderr would lose it */
static void
log_to_console(void)
{
	struct stat st, null_st;
	int fd;

	if (getenv("OS_ACTIVITY_DT_MODE") == NULL) {
		return;
	}
	if (fstat(STDERR_FILENO, &st) == 0 && stat("/dev/null", &null_st) == 0 &&
	    !(S_ISCHR(st.st_mode) && st.st_rdev == null_st.st_rdev)) {
		return;                 /* stderr already goes somewhere */
	}
	fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (fd >= 0) {
		dup2(fd, STDERR_FILENO);
		close(fd);
		fprintf(stderr, "libtvpi: %s[%d]: stderr to the console\n", getprogname(), getpid());
	}
}

__attribute__((constructor))
static void
libtvpi_init(void)
{
	const char *name = getprogname();

	log_to_console();

	if (strcmp(name, "backboardd") == 0) {
		window_server_fixes();
	} else if (strncmp(name, "containermanagerd", 17) == 0) {
		apply_fixes(container_manager_fixes);
	} else if (strcmp(name, "PineBoard") == 0) {
		apply_fixes(pineboard_fixes);
	}
}
