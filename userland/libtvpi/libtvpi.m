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
#include <stdatomic.h>
#import <Foundation/Foundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <mach/mach.h>
#include <stdint.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/attr.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <os/lock.h>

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

static bool boot_arg_set(const char *name);
static unsigned gpu_copies;

/*
 * The GPU's copy (libtvpi-gl: tvpi_gl_copy_surface), when the window server draws with OpenGL ES: the frame goes from
 * the library's texture into the display surface without the processor. NULL: none (no libtvpi-gl, or glcpucopy=1).
 */
static bool (*
gpu_copy(void))(IOSurfaceRef, IOSurfaceRef)
{
	static bool (*copy)(IOSurfaceRef, IOSurfaceRef);
	static int tries;

	if (copy == NULL && tries < 64) {
		if (tries++ == 0 && boot_arg_set("glcpucopy")) {
			tries = 64;
			return NULL;
		}
		copy = (bool (*)(IOSurfaceRef, IOSurfaceRef))dlsym(RTLD_DEFAULT, "tvpi_gl_copy_surface");
	}
	return copy;
}

typedef bool (*copy_iosurface_fn)(void *dst, void *src, uint32_t flags, uint32_t arg, void *rect1, void *rect2,
    void *stats, float scale);
static copy_iosurface_fn orig_copy_iosurface;
static unsigned copies;

/* (every 10 s: how many copies, what they cost, and who asked: to see whether a frame drawn by the GPU is copied) */
static void
copy_stats(uint64_t t0, uint64_t t1, uint64_t t2, void *caller, IOSurfaceRef s, IOSurfaceRef d)
{
	static mach_timebase_info_data_t tb;
	static uint64_t since, n, lockTicks, copyTicks, most;
	static uintptr_t callers[4];
	static unsigned callerCounts[4];
	size_t length;
	const uintptr_t slide = (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;

	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	n++;
	lockTicks += t1 - t0;
	copyTicks += t2 - t1;
	most = t2 - t0 > most ? t2 - t0 : most;
	for (int i = 0; i < 4; i++) {
		if (callers[i] == 0 || callers[i] == (uintptr_t)caller) {
			callers[i] = (uintptr_t)caller;
			callerCounts[i]++;
			break;
		}
	}
	if (since == 0) {
		since = t2;
	} else if ((t2 - since) * tb.numer / tb.denom >= 10000000000ULL) {
		fprintf(stderr, "libtvpi: copy_iosurface: %llu copies in %llu s, %llu us each locking, %llu copying, %llu at most; "
		    "surfaces %u -> %u; asked from 0x%lx (%u), 0x%lx (%u) less the slide; %u of them by the GPU\n", n,
		    (t2 - since) * tb.numer / tb.denom / 1000000000ULL, lockTicks * tb.numer / tb.denom / 1000 / n,
		    copyTicks * tb.numer / tb.denom / 1000 / n, most * tb.numer / tb.denom / 1000, IOSurfaceGetID(s), IOSurfaceGetID(d),
		    callers[0] ? callers[0] - slide : 0, callerCounts[0], callers[1] ? callers[1] - slide : 0, callerCounts[1], gpu_copies);
		gpu_copies = 0;
		since = t2;
		n = lockTicks = copyTicks = most = 0;
		memset(callers, 0, sizeof(callers));
		memset(callerCounts, 0, sizeof(callerCounts));
	}
}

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
	const uint64_t t0 = mach_absolute_time();

	if (sw == dw && sh == dh && gpu_copy() != NULL && gpu_copy()(s, d)) {
		gpu_copies++;
		copy_stats(t0, t0, mach_absolute_time(), __builtin_return_address(0), s, d);
		return true;
	}

	IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
	IOSurfaceLock(d, 0, NULL);
	const uint64_t t1 = mach_absolute_time();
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
	copy_stats(t0, t1, mach_absolute_time(), __builtin_return_address(0), s, d);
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

/*
 * The window server on OpenGL ES (docs/TVOS-BRINGUP.md, 25): only when asked for, with the boot-arg
 * exec_env=backboardd:TVPI_GL=1 (Mesa's driver for the V3D, if the kernel has the GPU's service by then) or
 * exec_env=backboardd:TVPI_GL=software (Mesa's software driver). userland/eagl is the library.
 */
/*
 * How often backboardd has been started with OpenGL ES in this boot, kept in a file with the boot's ID (which the
 * kernel makes anew at every boot). A window server that dies with it comes back with it once more, and after that
 * without: the software renderer, as before, and a screen that works.
 */
#define GL_TRIES_FILE   "/private/var/tmp/tvpi-gl.tries"
#define GL_TRIES_MOST   2

/*
 * ... and a word from the serial console, kept the same way for the rest of this boot, goes before TVPI_GL: the key G
 * starts backboardd again without OpenGL ES, g with it (console_keys_thread()), so that the two can be told apart on
 * a Pi without another boot.
 */
#define GL_MODE_FILE    "/private/var/tmp/tvpi-gl.mode"

static const char *
window_server_gl_mode(void)
{
	static char mode[32];
	char boot[64] = "", was[64] = "", line[128];
	size_t length = sizeof(boot) - 1;
	FILE *file;

	if (sysctlbyname("kern.bootsessionuuid", boot, &length, NULL, 0) != 0 || (file = fopen(GL_MODE_FILE, "r")) == NULL) {
		return getenv("TVPI_GL");
	}
	if (fgets(line, sizeof(line), file) == NULL || sscanf(line, "%63s %31s", was, mode) != 2 || strcmp(was, boot) != 0) {
		mode[0] = 0;
	}
	fclose(file);
	return mode[0] != 0 ? mode : getenv("TVPI_GL");
}

/* The key: the word for this boot written down, the count of tries begun again, and backboardd ends (launchd starts it anew). */
static void
window_server_gl_switch(const char *mode)
{
	char boot[64] = "";
	size_t length = sizeof(boot) - 1;
	FILE *file;

	if (sysctlbyname("kern.bootsessionuuid", boot, &length, NULL, 0) != 0 || (file = fopen(GL_MODE_FILE, "w")) == NULL) {
		fprintf(stderr, "libtvpi: the window server's renderer cannot be changed from here (%s)\n", strerror(errno));
		return;
	}
	fprintf(file, "%s %s\n", boot, mode);
	fclose(file);
	unlink("/private/var/tmp/tvpi-gl.tries");
	fprintf(stderr, "libtvpi: a key asks for the window server %s OpenGL ES (TVPI_GL=%s): backboardd starts again\n",
	    strcmp(mode, "0") == 0 ? "without" : "with", mode);
	exit(0);
}

static int
window_server_gl_tries(void)
{
	char boot[64] = "", was[64] = "", line[128];
	size_t length = sizeof(boot) - 1;
	int tries = 0;
	FILE *file;

	if (sysctlbyname("kern.bootsessionuuid", boot, &length, NULL, 0) != 0) {
		return 0;       /* (no way to tell one boot from the next: not counted) */
	}
	if ((file = fopen(GL_TRIES_FILE, "r")) != NULL) {
		if (fgets(line, sizeof(line), file) == NULL || sscanf(line, "%63s %d", was, &tries) != 2 || strcmp(was, boot) != 0) {
			tries = 0;
		}
		fclose(file);
	}
	if ((file = fopen(GL_TRIES_FILE, "w")) != NULL) {
		fprintf(file, "%s %d\n", boot, tries + 1);
		fclose(file);
	}
	return tries;
}

static void
window_server_gl(void)
{
	const char *how = window_server_gl_mode();
	int tries;

	if (how == NULL || strcmp(how, "0") == 0) {
		return;
	}
	if ((tries = window_server_gl_tries()) >= GL_TRIES_MOST) {
		int console = open("/dev/console", O_WRONLY | O_NOCTTY);

		if (console >= 0) {
			dprintf(console, "libtvpi: %s was started %d times with OpenGL ES (TVPI_GL=%s) in this boot: without it now, the "
			    "software renderer\n", getprogname(), tries, how);
			close(console);
		}
		return;
	}
	if (strcmp(how, "software") == 0) {
		setenv("OSMESA_SOFTWARE", "1", 1);
	}
	/* what the library has to say goes to stderr, which launchd gave backboardd as /dev/null */
	int console = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (console >= 0) {
		dup2(console, 2);
		close(console);
	}
	if (dlopen("/usr/local/lib/libtvpi-gl.dylib", RTLD_NOW) == NULL) {
		fprintf(stderr, "libtvpi: TVPI_GL=%s, but libtvpi-gl.dylib does not load: %s\n", how, dlerror());
	} else {
		fprintf(stderr, "libtvpi: %s: libtvpi-gl.dylib loaded (TVPI_GL=%s)\n", getprogname(), how);
	}
}

static void
window_server_fixes(void)
{
	pretend_scaler();
	orig_copy_iosurface = (copy_iosurface_fn)replace_virtual("CA::WindowServer::IOSurface::copy_iosurface",
	    VSLOT(VT_WS_IOSURFACE, 0xb8), CA_COPY_IOSURFACE, (void *)cpu_copy_iosurface);
	window_server_gl();
}

/* ---- backboardd: keys from the serial console ---------------------------------------------------- */

/*
 * QEMU's raspi4b has no USB keyboard and no remote. The kernel hands the serial console's keystrokes to
 * /dev/tvpi-keys while a program holds it open (bsd/dev/arm/tvpi_keys.c), and this thread turns them into
 * keyboard events from two HID services of our own inside backboardd's event server, as a Bluetooth keyboard's
 * would be: tvOS moves the focus with the arrow keys, selects with Return, and takes Escape as Menu.
 *
 *   arrows (ESC [ A-D)  up down right left        Return / Enter   select
 *   Escape, Backspace   Menu (back)                space            play/pause
 *   h                   Home (Escape, held)        m                Menu, the remote's button
 *   t                   the remote's TV button (the Apple TV app)
 */
typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystemClient *IOHIDEventSystemClientRef;
typedef struct __IOHIDServiceClient *IOHIDServiceClientRef;

struct virtual_service_callbacks {      /* IOHIDVirtualServiceClientCallbacksV2 */
	uint64_t version;               /* 2 */
	void (*notification)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, CFDictionaryRef property);
	Boolean (*setProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value);
	CFTypeRef (*copyProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key);
	IOHIDEventRef (*copyEvent)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, IOHIDEventRef matching,
	    uint32_t options);
	int (*setOutputEvent)(void *target, void *refcon, IOHIDServiceClientRef service, IOHIDEventRef event);
	CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, IOHIDServiceClientRef service, CFDictionaryRef matching);
};

static IOHIDEventSystemClientRef (*hid_client_create)(CFAllocatorRef, int, CFDictionaryRef);
static void (*hid_client_schedule)(IOHIDEventSystemClientRef, dispatch_queue_t);
static IOHIDServiceClientRef (*hid_service_create)(IOHIDEventSystemClientRef, CFDictionaryRef, const struct virtual_service_callbacks *,
    void *, void *);
static Boolean (*hid_service_remove)(IOHIDServiceClientRef);
static Boolean (*hid_service_dispatch)(IOHIDServiceClientRef, IOHIDEventRef);
static IOHIDEventRef (*hid_keyboard_event)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, Boolean, uint32_t);

#define HID_CLIENT_SIMPLE       4
#define HID_CLIENT_RATE_CONTROLLED 3
#define PAGE_DESKTOP            0x01
#define USAGE_KEYBOARD          0x06
#define PAGE_KEYBOARD           0x07
#define PAGE_CONSUMER           0x0c
#define USAGE_CONSUMER_CONTROL  0x01

struct key_service {
	CFMutableDictionaryRef properties;
	volatile bool opened;
	const char *name;
};

static Boolean
key_set_property(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value)
{
	struct key_service *k = refcon;

	if (key != NULL && value != NULL) {
		CFDictionarySetValue(k->properties, key, value);
		if (CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) && CFGetTypeID(value) == CFBooleanGetTypeID() &&
		    CFBooleanGetValue(value)) {
			k->opened = true;
		}
	}
	return true;
}

static CFTypeRef
key_copy_property(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, CFStringRef key)
{
	CFTypeRef value = key != NULL ? CFDictionaryGetValue(((struct key_service *)refcon)->properties, key) : NULL;

	return value != NULL ? CFRetain(value) : NULL;
}

static void
key_notification(__unused void *target, __unused void *refcon, __unused IOHIDServiceClientRef service, __unused uint32_t type,
    __unused CFDictionaryRef property)
{
}

static IOHIDEventRef
key_copy_event(__unused void *target, __unused void *refcon, __unused IOHIDServiceClientRef service, __unused uint32_t type,
    __unused IOHIDEventRef matching, __unused uint32_t options)
{
	return NULL;
}

static const struct virtual_service_callbacks key_callbacks = {
	.version = 2, .notification = key_notification, .setProperty = key_set_property,
	.copyProperty = key_copy_property, .copyEvent = key_copy_event,
};

static CFNumberRef
cf_int(int value)
{
	return CFNumberCreate(NULL, kCFNumberIntType, &value);
}

/*
 * A service of ours in the event server. backboardd is still starting when this runs: a service made at the
 * wrong moment is never opened, so it is made again until the event server has opened it (HakiOS's experience).
 */
static IOHIDServiceClientRef
make_key_service(IOHIDEventSystemClientRef client, const char *name, int page, int usage)
{
	struct key_service *k = calloc(1, sizeof(*k));
	CFMutableDictionaryRef p = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFNumberRef page_n = cf_int(page), usage_n = cf_int(usage), zero = cf_int(0);
	CFStringRef product = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
	CFArrayRef pairs;
	IOHIDServiceClientRef service = NULL;

	CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), page_n);
	CFDictionarySetValue(pair, CFSTR("DeviceUsage"), usage_n);
	pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
	CFDictionarySetValue(p, CFSTR("PrimaryUsagePage"), page_n);
	CFDictionarySetValue(p, CFSTR("PrimaryUsage"), usage_n);
	CFDictionarySetValue(p, CFSTR("DeviceUsagePage"), page_n);
	CFDictionarySetValue(p, CFSTR("DeviceUsage"), usage_n);
	CFDictionarySetValue(p, CFSTR("DeviceUsagePairs"), pairs);
	CFDictionarySetValue(p, CFSTR("Built-In"), kCFBooleanFalse);
	CFDictionarySetValue(p, CFSTR("Transport"), CFSTR("USB"));
	CFDictionarySetValue(p, CFSTR("Manufacturer"), CFSTR("libtvpi"));
	CFDictionarySetValue(p, CFSTR("Product"), product);
	CFDictionarySetValue(p, CFSTR("VendorID"), zero);
	CFDictionarySetValue(p, CFSTR("ProductID"), zero);
	CFRelease(page_n);
	CFRelease(usage_n);
	CFRelease(zero);
	CFRelease(product);
	CFRelease(pairs);
	CFRelease(pair);
	k->properties = p;
	k->name = name;
	for (int attempt = 1; attempt <= 20; attempt++) {
		k->opened = false;
		service = hid_service_create(client, p, &key_callbacks, NULL, k);
		if (service == NULL) {
			break;
		}
		for (int tenths = 0; tenths < 20 && !k->opened; tenths++) {
			usleep(100000);
		}
		if (k->opened) {
			break;
		}
		fprintf(stderr, "libtvpi: input: the event server has not opened \"%s\" (attempt %d): making it again\n", name, attempt);
		hid_service_remove(service);
		CFRelease(service);
		service = NULL;
	}
	return service;
}

static IOHIDServiceClientRef keyboard, consumer;
static unsigned keys_sent;

static void
key_event(IOHIDServiceClientRef service, uint32_t page, uint32_t usage, bool down)
{
	static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER; /* the serial console's thread and the USB keyboard's */
	IOHIDEventRef event = hid_keyboard_event(NULL, mach_absolute_time(), page, usage, down, 0);

	if (event != NULL) {
		pthread_mutex_lock(&one);
		hid_service_dispatch(service, event);
		pthread_mutex_unlock(&one);
		CFRelease(event);
	}
}

static void
press(IOHIDServiceClientRef service, uint32_t page, uint32_t usage, const char *what)
{
	for (int down = 1; down >= 0; down--) {
		key_event(service, page, usage, down);
		if (down) {
			usleep(30000);
		}
	}
	if (keys_sent++ < 200) {
		fprintf(stderr, "libtvpi: input: %s\n", what);
	}
}

/*
 * Home: tvOS has no key for it (a remote's TV button opens the Apple TV app); holding Back is what goes there from
 * anywhere. The key's own length does not matter.
 */
static void
go_home(void)
{
	static atomic_bool held;

	if (!atomic_exchange(&held, true)) {
		key_event(keyboard, PAGE_KEYBOARD, 0x29, true);
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1200 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0), ^{
			key_event(keyboard, PAGE_KEYBOARD, 0x29, false);
			atomic_store(&held, false);
		});
	}
}

/* one key from the console: a byte, or the final byte of an escape sequence (escape: true) */
static void
console_key(unsigned char c, bool escape)
{
	if (escape) {
		switch (c) {
		case 'A': press(keyboard, PAGE_KEYBOARD, 0x52, "up"); return;
		case 'B': press(keyboard, PAGE_KEYBOARD, 0x51, "down"); return;
		case 'C': press(keyboard, PAGE_KEYBOARD, 0x4f, "right"); return;
		case 'D': press(keyboard, PAGE_KEYBOARD, 0x50, "left"); return;
		default: return;
		}
	}
	switch (c) {
	case '\r': case '\n': press(keyboard, PAGE_KEYBOARD, 0x28, "select (return)"); return;
	case 0x1b: case 0x7f: case 0x08: press(keyboard, PAGE_KEYBOARD, 0x29, "menu (escape)"); return;
	case ' ': press(consumer, PAGE_CONSUMER, 0xcd, "play/pause"); return;
	case 'm': press(consumer, PAGE_CONSUMER, 0x40, "menu (remote)"); return;
	case 'h': go_home(); return;
	case 't': press(consumer, PAGE_CONSUMER, 0x60, "TV button"); return;
	case 'w': press(keyboard, PAGE_KEYBOARD, 0x52, "up"); return;
	case 's': press(keyboard, PAGE_KEYBOARD, 0x51, "down"); return;
	case 'd': press(keyboard, PAGE_KEYBOARD, 0x4f, "right"); return;
	case 'a': press(keyboard, PAGE_KEYBOARD, 0x50, "left"); return;
	default:
		if (keys_sent++ < 200) {
			fprintf(stderr, "libtvpi: input: byte %#x: not a key here\n", c);
		}
	}
}

/*
 * The next byte from /dev/tvpi-keys. quick: only one that comes within 80 ms (what follows an Escape that
 * starts a sequence is typed with it), -1 if none did. -2: the device failed.
 */
static int
next_byte(int device, bool quick)
{
	static unsigned char buffer[64];
	static ssize_t have, used;

	if (used == have) {
		ssize_t n;

		if (quick) {
			int flags = fcntl(device, F_GETFL);

			usleep(80000);
			fcntl(device, F_SETFL, flags | O_NONBLOCK);
			n = read(device, buffer, sizeof(buffer));
			fcntl(device, F_SETFL, flags);
			if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
				return -1;
			}
		} else {
			while ((n = read(device, buffer, sizeof(buffer))) < 0 && errno == EINTR) {
			}
		}
		if (n <= 0) {
			fprintf(stderr, "libtvpi: input: /dev/tvpi-keys: %s\n", n < 0 ? strerror(errno) : "closed");
			return -2;
		}
		have = n;
		used = 0;
	}
	return buffer[used++];
}

/*
 * A USB keyboard or remote (/dev/tvpi-hid, bsd/dev/arm/tvpi_keys.c): each key going down and up, passed on as it is, so
 * that letters type, Shift shifts and a key can be held. Only the keys that tvOS has another button for are changed:
 *
 *   Home                    Escape, held           Menu key (Application)      Menu, the remote's button
 *   a remote's Back         Escape: Menu (back)    a remote's arrows and OK    the keyboard's
 */
static bool
usb_key(uint32_t *page, uint32_t *usage, bool down)
{
	if ((*page == PAGE_KEYBOARD && *usage == 0x4a) || (*page == PAGE_CONSUMER && *usage == 0x223)) {
		if (down) {
			go_home();
		}
		return false;
	}
	if (*page == PAGE_KEYBOARD) {
		switch (*usage) {
		case 0x65: *page = PAGE_CONSUMER; *usage = 0x40; break;
		case 0x58: *usage = 0x28; break;        /* keypad Enter */
		case 0x66: return false;                /* Power */
		}
		return true;
	}
	if (*page != PAGE_CONSUMER) {
		return false;
	}
	switch (*usage) {
	case 0x224: *page = PAGE_KEYBOARD; *usage = 0x29; return true;
	case 0x41: *page = PAGE_KEYBOARD; *usage = 0x28; return true;
	case 0x42: *page = PAGE_KEYBOARD; *usage = 0x52; return true;
	case 0x43: *page = PAGE_KEYBOARD; *usage = 0x51; return true;
	case 0x44: *page = PAGE_KEYBOARD; *usage = 0x50; return true;
	case 0x45: *page = PAGE_KEYBOARD; *usage = 0x4f; return true;
	case 0xb0: *usage = 0xcd; return true;  /* Play: the remote's Play/Pause */
	case 0x40: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7: case 0xcd: case 0xe2: case 0xe9: case 0xea:
		return true;
	default:
		return false;                   /* sleep, power, a PC's launch keys */
	}
}

static void *
usb_keys_thread(__unused void *arg)
{
	struct {
		uint16_t page, usage;
		uint32_t down;
	} event;
	int device;

	pthread_setname_np("libtvpi USB keys");
	while ((device = open("/dev/tvpi-hid", O_RDONLY | O_CLOEXEC)) < 0) {
		if (errno != EBUSY && errno != EINTR) {
			fprintf(stderr, "libtvpi: input: /dev/tvpi-hid: %s: a USB keyboard comes as the serial console\n", strerror(errno));
			return NULL;
		}
		sleep(1);
	}
	for (;;) {
		ssize_t n = read(device, &event, sizeof(event));

		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n != sizeof(event)) {
			break;
		}
		uint32_t page = event.page, usage = event.usage;

		/* (which key is not logged: it may be a password's) */
		if (usb_key(&page, &usage, event.down != 0)) {
			key_event(page == PAGE_CONSUMER ? consumer : keyboard, page, usage, event.down != 0);
		}
	}
	fprintf(stderr, "libtvpi: input: /dev/tvpi-hid: closed\n");
	close(device);
	return NULL;
}

static void *
console_keys_thread(__unused void *arg)
{
	static const int types[] = { HID_CLIENT_SIMPLE, HID_CLIENT_RATE_CONTROLLED };
	IOHIDEventSystemClientRef client = NULL;
	int device;

	pthread_setname_np("libtvpi keys");
	sleep(3);                       /* let backboardd get as far as starting its event server */
	for (unsigned i = 0; keyboard == NULL && i < sizeof(types) / sizeof(types[0]); i++) {
		client = hid_client_create(NULL, types[i], NULL);
		if (client == NULL) {
			continue;
		}
		hid_client_schedule(client, dispatch_queue_create("libtvpi.keys", NULL));
		keyboard = make_key_service(client, "libtvpi serial keyboard", PAGE_DESKTOP, USAGE_KEYBOARD);
	}
	if (keyboard == NULL) {
		fprintf(stderr, "libtvpi: input: no keyboard service: no keys\n");
		return NULL;
	}
	consumer = make_key_service(client, "libtvpi serial remote", PAGE_CONSUMER, USAGE_CONSUMER_CONTROL);
	if (consumer == NULL) {
		consumer = keyboard;
	}
	pthread_t usb;
	if (pthread_create(&usb, NULL, usb_keys_thread, NULL) == 0) {
		pthread_detach(usb);
	}
	while ((device = open("/dev/tvpi-keys", O_RDONLY | O_CLOEXEC)) < 0) {
		if (errno != EBUSY && errno != EINTR) {
			fprintf(stderr, "libtvpi: input: /dev/tvpi-keys: %s: no keys\n", strerror(errno));
			return NULL;
		}
		sleep(1);               /* the backboardd of before still has it */
	}
	fprintf(stderr, "libtvpi: input: keys from the serial console: arrows/wasd, Return, Esc (Menu), h (Home), space\n");
	for (;;) {
		int c = next_byte(device, false);

		if (c < 0) {
			break;
		}
		if (c == 'G' || c == 'g') {
			window_server_gl_switch(c == 'G' ? "0" : "1");
			continue;
		}
		if (c != 0x1b) {
			console_key((unsigned char)c, false);
			continue;
		}
		/* Escape: alone it is Menu; followed at once by [ or O it starts an arrow's sequence */
		c = next_byte(device, true);
		if (c == -2) {
			break;
		}
		if (c != '[' && c != 'O') {
			console_key(0x1b, false);
			if (c >= 0) {
				console_key((unsigned char)c, false);
			}
			continue;
		}
		do {                            /* parameters, up to the sequence's final byte */
			c = next_byte(device, true);
		} while (c >= 0 && !(c >= 0x40 && c <= 0x7e));
		if (c == -2) {
			break;
		}
		if (c >= 0) {
			console_key((unsigned char)c, true);
		}
	}
	close(device);
	return NULL;
}

static void
console_keys_start(void)
{
	void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
	pthread_t thread;

	hid_client_create = dlsym(iokit, "IOHIDEventSystemClientCreateWithType");
	hid_client_schedule = dlsym(iokit, "IOHIDEventSystemClientScheduleWithDispatchQueue");
	hid_service_create = dlsym(iokit, "IOHIDVirtualServiceClientCreateWithCallbacks");
	hid_service_remove = dlsym(iokit, "IOHIDVirtualServiceClientRemove");
	hid_service_dispatch = dlsym(iokit, "IOHIDVirtualServiceClientDispatchEvent");
	hid_keyboard_event = dlsym(iokit, "IOHIDEventCreateKeyboardEvent");
	if (!hid_client_create || !hid_client_schedule || !hid_service_create || !hid_service_remove || !hid_service_dispatch ||
	    !hid_keyboard_event) {
		fprintf(stderr, "libtvpi: input: IOKit's HID event functions are not all there: no keys\n");
		return;
	}
	if (pthread_create(&thread, NULL, console_keys_thread, NULL) == 0) {
		pthread_detach(thread);
	}
}

/* ---- containermanagerd ------------------------------------------------------------------------- */

static int
container_manager_fixes(void)
{
	return replace_class_method("MCMUserIdentityCache", "personasAreSupported", (IMP)no);
}

/* ---- installd ---------------------------------------------------------------------------------- */

/* TVPI_APPS_TRACE: why installd (or lsd, with the same code) leaves an app out of what LaunchServices gets */
static BOOL (*orig_scan_bundle)(id, SEL, id, id, id, NSError **);
static int scan_traced;

static BOOL
traced_scan_bundle(id self, SEL selector, id bundle, id container, id persona, NSError **error)
{
	NSError *e = nil;
	BOOL ok = orig_scan_bundle(self, selector, bundle, container, persona, &e);

	if (error != NULL) {
		*error = e;
	}
	{
		NSString *ident = [bundle respondsToSelector:@selector(identifier)] ? [bundle performSelector:@selector(identifier)] : @"?";
		fprintf(stderr, "libtvpi: apps: %s scan %s: %s %s\n", getprogname(), ident.UTF8String, ok ? "ok" : "FAILED",
		    ok ? "" : e.description.UTF8String);
	}
	return ok;
}

static id (*orig_create_container)(id, SEL, id, id, NSError **);

static id
traced_create_container(id self, SEL selector, id bundle, id persona, NSError **error)
{
	NSError *e = nil;
	id c = orig_create_container(self, selector, bundle, persona, &e);

	if (error != NULL) {
		*error = e;
	}
	if (c == nil) {
		NSString *ident = [bundle respondsToSelector:@selector(identifier)] ? [bundle performSelector:@selector(identifier)] : @"?";
		fprintf(stderr, "libtvpi: apps: %s: no data container for %s (persona %s): %s\n", getprogname(), ident.UTF8String,
		    [persona description].UTF8String, e.description.UTF8String);
	}
	return c;
}

static int
trace_app_scan(const char *class_name)
{
	Class c = objc_getClass(class_name);
	Method m = c ? class_getInstanceMethod(c, sel_registerName("scanExecutableBundle:inContainer:forPersona:withError:")) : NULL;

	if (m == NULL) {
		return 0;
	}
	if (!scan_traced++) {
		orig_scan_bundle = (void *)method_setImplementation(m, (IMP)traced_scan_bundle);
		Method cm = class_getClassMethod(objc_getClass("MILaunchServicesDatabaseGatherer"),
		    sel_registerName("_createDataContainerAndSetDataProtectionForBundle:forPersona:error:"));
		if (cm != NULL) {
			orig_create_container = (void *)method_setImplementation(cm, (IMP)traced_create_container);
		}
		fprintf(stderr, "libtvpi: %s: app scan traced (%s)\n", getprogname(), class_name);
	}
	return 1;
}

/* ---- lsd ------------------------------------------------------------------------------------------- */

/*
 * -[_LSPersonaDatabase updatePersonasInDatabase]: for an app with no associated personas it makes a default
 * one, whose unique string is nil here (the kernel has no personas: containermanagerd is told so above), and
 * adds that nil to an NSMutableSet: lsd aborts ("-[__NSSetM addObject:]: object cannot be nil") and launchd
 * starts it again. With no personas there is nothing to record: the update is skipped.
 */
static void *
no_persona_update(__unused id self, __unused SEL selector)
{
	static int said;

	if (!said++) {
		fprintf(stderr, "libtvpi: lsd: persona update skipped (no personas)\n");
	}
	return NULL;
}

static int
lsd_fixes(void)
{
	static int persona_done, no_personas_done;
	int scan_done;

	if (!persona_done) {
		persona_done = replace_instance_method("_LSPersonaDatabase", "updatePersonasInDatabase", (IMP)no_persona_update);
	}
	if (!no_personas_done) {
		no_personas_done = replace_instance_method("MIDaemonConfiguration", "deviceHasPersonas", (IMP)no);
	}
	scan_done = getenv("TVPI_APPS_TRACE") == NULL || trace_app_scan("MILaunchServicesDatabaseGatherer");
	return persona_done && no_personas_done && scan_done;
}

static int
installd_fixes(void)
{
	static int no_personas_done;

	if (!no_personas_done) {
		no_personas_done = replace_instance_method("MIDaemonConfiguration", "deviceHasPersonas", (IMP)no);
	}
	return no_personas_done && (getenv("TVPI_APPS_TRACE") == NULL || trace_app_scan("MIReferenceAwareLSDatabaseGatherer"));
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

/*
 * TVPI_APPS_TRACE: PBAppInfoPolicy's verdict on each app, once per app and verdict -- why an app is or isn't on
 * the Home screen. reasons is a bit mask of why it is disabled (0 when enabled).
 */
static BOOL (*orig_app_enabled)(id, SEL, id, unsigned long long *);
static BOOL (*orig_app_hidden)(id, SEL, id);

static void
trace_app(id info, const char *what, BOOL verdict, unsigned long long reasons)
{
	static NSMutableSet *seen;
	static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
	NSString *bundle = [info respondsToSelector:@selector(bundleIdentifier)] ? [info bundleIdentifier] : @"?";
	NSString *key = [NSString stringWithFormat:@"%@ %s %d %llx", bundle, what, verdict, reasons];
	BOOL first;

	os_unfair_lock_lock(&lock);
	if (seen == nil) {
		seen = [NSMutableSet set];
	}
	first = ![seen containsObject:key];
	[seen addObject:key];
	os_unfair_lock_unlock(&lock);
	if (first) {
		fprintf(stderr, "libtvpi: apps: %s %s=%d reasons=0x%llx\n", bundle.UTF8String, what, verdict, reasons);
	}
}

static BOOL
traced_app_enabled(id self, SEL selector, id info, unsigned long long *reasons)
{
	unsigned long long r = 0;
	BOOL enabled = orig_app_enabled(self, selector, info, &r);

	if (reasons != NULL) {
		*reasons = r;
	}
	trace_app(info, "enabled", enabled, r);
	return enabled;
}

static BOOL
traced_app_hidden(id self, SEL selector, id info)
{
	BOOL hidden = orig_app_hidden(self, selector, info);

	trace_app(info, "hidden", hidden, 0);
	return hidden;
}

/*
 * -[PBAppInfoPolicy _queue_updateNotSupportedApplications] fills _queue_notSupportedBundleIdentifiers, the apps the
 * Home screen leaves out on this model. FaceTime is there for the identity we boot as, Apple TV HD (AppleTV5,3: a
 * product type check and the MobileGestalt answer s8TgWYc7BjtSNbtuycqauw), where Apple doesn't offer it. The Pi
 * isn't that hardware: FaceTime is taken off the list after each update.
 */
static void (*orig_update_not_supported)(id, SEL);

static void
update_not_supported_but_facetime(id self, SEL selector)
{
	Ivar iv = class_getInstanceVariable(object_getClass(self), "_queue_notSupportedBundleIdentifiers");
	NSMutableSet *set;

	orig_update_not_supported(self, selector);
	if (iv == NULL) {
		return;
	}
	set = [object_getIvar(self, iv) mutableCopy];
	if ([set containsObject:@"com.apple.facetime"]) {
		[set removeObject:@"com.apple.facetime"];
		object_setIvar(self, iv, [set copy]);       /* the ivar is strong (ARC): the old set is released */
		fprintf(stderr, "libtvpi: PineBoard: FaceTime allowed on the Home screen\n");
	}
}

/*
 * The screen saver starts after five minutes without a key. It cannot draw anything here (Aerial's films come from Apple,
 * and its views want Metal), so the picture went black, and keys did not bring it back: the saver never finishes appearing,
 * and PineBoard waits for that before it takes it away. So it is set to never start, unless a time was chosen in
 * Settings. 0 is what TVServices itself gives where a profile forbids the screen saver.
 */
static void
no_screen_saver(void)
{
	CFStringRef domain = CFSTR("com.apple.TVScreenSaver"), key = CFSTR("ActivationDelay");
	CFPropertyListRef chosen = CFPreferencesCopyAppValue(key, domain);

	if (chosen != NULL) {
		CFRelease(chosen);
		return;
	}
	CFPreferencesSetAppValue(key, (__bridge CFNumberRef)@0, domain);
	fprintf(stderr, "libtvpi: PineBoard: the screen saver is set to never start%s\n",
	    CFPreferencesAppSynchronize(domain) ? "" : " (NOT saved)");
}

static int
pineboard_fixes(void)
{
	Class policy_class = objc_getClass("PBAppInfoPolicy");
	Method ns = policy_class ? class_getInstanceMethod(policy_class, sel_registerName("_queue_updateNotSupportedApplications")) : NULL;

	no_screen_saver();
	if (ns != NULL && orig_update_not_supported == NULL) {
		orig_update_not_supported = (void *)method_setImplementation(ns, (IMP)update_not_supported_but_facetime);
	}
	if (getenv("TVPI_APPS_TRACE") != NULL) {
		Class policy = objc_getClass("PBAppInfoPolicy");
		Method m;

		if (policy != Nil && (m = class_getInstanceMethod(policy, sel_registerName("isApplicationEnabled:reasons:")))) {
			orig_app_enabled = (void *)method_setImplementation(m, (IMP)traced_app_enabled);
		}
		if (policy != Nil && (m = class_getInstanceMethod(policy, sel_registerName("isApplicationHidden:")))) {
			orig_app_hidden = (void *)method_setImplementation(m, (IMP)traced_app_hidden);
		}
		fprintf(stderr, "libtvpi: PineBoard: app policy traced\n");
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC), dispatch_get_global_queue(0, 0), ^{
			Class ws = objc_getClass("LSApplicationWorkspace");
			id w = [ws performSelector:@selector(defaultWorkspace)];
			NSArray *ls = [w performSelector:@selector(allInstalledApplications)];
			NSMutableArray *ids = [NSMutableArray array];
			for (id p in ls) {
				[ids addObject:[p performSelector:@selector(bundleIdentifier)] ?: @"?"];
			}
			fprintf(stderr, "libtvpi: apps: LaunchServices has %lu: %s\n", (unsigned long)ids.count,
			    [[ids componentsJoinedByString:@" "] UTF8String]);
			/* /Applications, listed three ways: readdir, NSFileManager, getattrlistbulk */
			{
				int n_readdir = 0, n_bulk = 0, calls = 0;
				DIR *d = opendir("/Applications");
				struct dirent *e;
				while (d != NULL && (e = readdir(d)) != NULL) {
					n_readdir++;
				}
				if (d != NULL) {
					closedir(d);
				}
				NSArray *fm = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:@"/Applications" error:NULL];
				int fd = open("/Applications", O_RDONLY | O_DIRECTORY);
				struct attrlist al = { .bitmapcount = ATTR_BIT_MAP_COUNT,
					.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_OBJTYPE };
				static char buf[16384];
				int r;
				while (fd >= 0 && (r = getattrlistbulk(fd, &al, buf, sizeof(buf), 0)) > 0) {
					n_bulk += r;
					calls++;
				}
				fprintf(stderr, "libtvpi: apps: /Applications: readdir %d, NSFileManager %lu, getattrlistbulk %d in %d calls (last %d, errno %d)\n",
				    n_readdir, (unsigned long)fm.count, n_bulk, calls, fd >= 0 ? r : -2, errno);
				if (fd >= 0) {
					close(fd);
				}
			}
			Class lib = objc_getClass("FBSApplicationLibrary");
			if (lib != Nil && [lib respondsToSelector:@selector(sharedInstance)]) {
				id l = [lib performSelector:@selector(sharedInstance)];
				NSArray *fb = [l respondsToSelector:@selector(allInstalledApplications)] ?
				    [l performSelector:@selector(allInstalledApplications)] : nil;
				NSMutableArray *fids = [NSMutableArray array];
				for (id p in fb) {
					[fids addObject:[p performSelector:@selector(bundleIdentifier)] ?: @"?"];
				}
				fprintf(stderr, "libtvpi: apps: FBSApplicationLibrary has %lu: %s\n", (unsigned long)fids.count,
				    [[fids componentsJoinedByString:@" "] UTF8String]);
			}
		});
	}
	return replace_instance_method("SSDisplay", "setState:completion:", (IMP)display_set_state);
}

/* ---- any process: which services it looks up (TVPI_XPC_TRACE) ---------------------------------------- */

/*
 * A daemon that looks up a service nobody provides tries again at once, for ever: launchd answers each lookup and
 * logs it, and the two of them keep processors busy (docs/TVOS-BRINGUP.md, 17). With TVPI_XPC_TRACE set (boot-arg
 * exec_env=NAME:TVPI_XPC_TRACE=1, libtvpi injected into NAME), every mach service the process connects to is said
 * on stderr, the first 3 times for each name and then every 100th.
 */
#include <xpc/xpc.h>
/* (the tvOS SDK marks it unavailable; it is in libxpc all the same, and its clients call it) */
extern xpc_connection_t tvpi_xpc_create_mach_service(const char *name, dispatch_queue_t queue, uint64_t flags)
    __asm__("_xpc_connection_create_mach_service");

static bool xpc_trace;
static struct { char name[96]; unsigned count; } xpc_names[64];
static os_unfair_lock xpc_names_lock = OS_UNFAIR_LOCK_INIT;

static xpc_connection_t
traced_create_mach_service(const char *name, dispatch_queue_t queue, uint64_t flags)
{
	if (xpc_trace && name != NULL) {
		unsigned count = 0;

		os_unfair_lock_lock(&xpc_names_lock);
		for (unsigned i = 0; i < 64; i++) {
			if (xpc_names[i].name[0] == 0) {
				strlcpy(xpc_names[i].name, name, sizeof(xpc_names[i].name));
			}
			if (strncmp(xpc_names[i].name, name, sizeof(xpc_names[i].name) - 1) == 0) {
				count = ++xpc_names[i].count;
				break;
			}
		}
		os_unfair_lock_unlock(&xpc_names_lock);
		if (count <= 3 || count % 100 == 0) {
			fprintf(stderr, "libtvpi: %s[%d]: connects to %s (%u times)\n", getprogname(), getpid(), name, count);
		}
	}
	return tvpi_xpc_create_mach_service(name, queue, flags);
}

__attribute__((used, section("__DATA,__interpose")))
static struct { const void *replacement, *replacee; } interpose_xpc[] = {
	{ (const void *)traced_create_mach_service, (const void *)tvpi_xpc_create_mach_service },
};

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

	if (getenv("OS_ACTIVITY_DT_MODE") == NULL && getenv("TVPI_XPC_TRACE") == NULL) {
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
	xpc_trace = getenv("TVPI_XPC_TRACE") != NULL;

	if (strcmp(name, "backboardd") == 0) {
		window_server_fixes();
		console_keys_start();
	} else if (strncmp(name, "containermanagerd", 17) == 0) {
		apply_fixes(container_manager_fixes);
	} else if (strcmp(name, "PineBoard") == 0) {
		apply_fixes(pineboard_fixes);
	} else if (strcmp(name, "lsd") == 0) {
		apply_fixes(lsd_fixes);
	} else if (strcmp(name, "installd") == 0) {
		apply_fixes(installd_fixes);
	}
}

/*
 * configd: tell SystemConfiguration about en0.
 *
 * Under QEMU the kernel's virtio-net driver (bsd/dev/arm/tvpi_vnet.c) attaches en0 and gives it QEMU user
 * networking's address, 10.0.2.15/24 with a default route through 10.0.2.2. On a Pi (and on QEMU's GENET model)
 * the Ethernet driver (bsd/dev/arm/bcm_genet.c) gets en0's address by DHCP from inside the kernel and publishes
 * the lease, router and DNS server included, as sysctl net.tvpi_lease. configd never learns of either: its
 * interface namer knows interfaces from IOKit's IONetworkInterface objects, which this kernel does not have, so
 * IPConfiguration never manages en0, IPMonitor never makes it the primary service, and mDNSResponder has no DNS
 * server. So, inside configd, a service for en0 is written into the dynamic store as IPConfiguration would write
 * it -- its address, router and DNS server (the lease's, or else QEMU's, 10.0.2.2 and 10.0.2.3) -- and IPMonitor
 * does the rest.
 *
 * GENET's driver now also describes en0 in IOKit (an IOEthernetInterface under an IOEthernetController,
 * iokit/Kernel/MiniIONetworkStack.cpp). Then configd knows en0 the normal way: PreferencesMonitor makes an
 * "Ethernet" service for it in preferences.plist (which is what Settings' Network page lists), IPConfiguration
 * runs DHCP on it (the kernel's client hands over, tvpi_dhcp.h), and IPMonitor and mDNSResponder follow. The
 * keys below would only fight PreferencesMonitor over Setup:, so with en0 in IOKit nothing is written here.
 * They stay for kernels without it, and for tvpi_vnet (QEMU's virtio-net), which does not publish one.
 */
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <net/if.h>
#include <dispatch/dispatch.h>

typedef const void *tvpi_SCDynamicStoreRef;
static tvpi_SCDynamicStoreRef (*tvpi_SCDynamicStoreCreate)(CFAllocatorRef, CFStringRef, void *, void *);
static Boolean (*tvpi_SCDynamicStoreSetMultiple)(tvpi_SCDynamicStoreRef, CFDictionaryRef, CFArrayRef, CFArrayRef);

/* en0's IPv4 address and mask, if the kernel has given it one */
static bool
en0_address(char addr[INET_ADDRSTRLEN], char mask[INET_ADDRSTRLEN])
{
	struct ifaddrs *list, *i;
	bool found = false;

	if (getifaddrs(&list) != 0) {
		return false;
	}
	for (i = list; i != NULL && !found; i = i->ifa_next) {
		if (i->ifa_addr != NULL && i->ifa_addr->sa_family == AF_INET && strcmp(i->ifa_name, "en0") == 0) {
			inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr, addr, INET_ADDRSTRLEN);
			inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)i->ifa_netmask)->sin_addr, mask, INET_ADDRSTRLEN);
			found = true;
		}
	}
	freeifaddrs(list);
	return found;
}

/* Is en0 in IOKit, an IONetworkInterface with "BSD Name" en0? Then configd manages it by itself. */
static bool
en0_in_iokit(void)
{
	void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
	CFMutableDictionaryRef (*matching)(const char *) = iokit ? dlsym(iokit, "IOServiceMatching") : NULL;
	unsigned (*get)(unsigned, CFDictionaryRef) = iokit ? dlsym(iokit, "IOServiceGetMatchingService") : NULL;
	int (*release)(unsigned) = iokit ? dlsym(iokit, "IOObjectRelease") : NULL;
	CFMutableDictionaryRef m;
	unsigned service;

	if (matching == NULL || get == NULL || release == NULL || (m = matching("IONetworkInterface")) == NULL) {
		return false;
	}
	/* {IOPropertyMatch: {BSD Name: en0}} */
	CFDictionarySetValue(m, CFSTR("IOPropertyMatch"), (__bridge CFDictionaryRef)@{ @"BSD Name": @"en0" });
	service = get(0 /* kIOMainPortDefault */, m);       /* (consumes m) */
	if (service == 0) {
		return false;
	}
	release(service);
	return true;
}

static void
configd_publish_en0(int tries_left)
{
	char addr[INET_ADDRSTRLEN], mask[INET_ADDRSTRLEN];

	if (en0_in_iokit()) {
		fprintf(stderr, "libtvpi: configd: en0 is in IOKit: configd's own service for it, nothing published\n");
		return;
	}
	if (!en0_address(addr, mask)) {
		if (tries_left > 0) {
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_global_queue(0, 0), ^{
				configd_publish_en0(tries_left - 1);
			});
		}
		return;
	}
	/* the kernel's DHCP lease for this address: "en0 <address> <mask> <router> <dns>" */
	char lease[128] = "", l_if[16], l_addr[INET_ADDRSTRLEN], l_mask[INET_ADDRSTRLEN];
	char router[INET_ADDRSTRLEN], dns[INET_ADDRSTRLEN];
	size_t lease_len = sizeof(lease) - 1;
	bool from_lease = sysctlbyname("net.tvpi_lease", lease, &lease_len, NULL, 0) == 0 &&
	    sscanf(lease, "%15s %15s %15s %15s %15s", l_if, l_addr, l_mask, router, dns) == 5 &&
	    strcmp(l_if, "en0") == 0 && strcmp(l_addr, addr) == 0 && strcmp(router, "0.0.0.0") != 0;
	if (from_lease && strcmp(dns, "0.0.0.0") == 0) {
		strlcpy(dns, router, sizeof(dns));
	}
	if (!from_lease) {
		/* QEMU user networking: the router is .2 and the DNS server .3 of the guest's /24 */
		struct in_addr a;
		inet_pton(AF_INET, addr, &a);
		uint32_t net = ntohl(a.s_addr) & 0xffffff00u;
		struct in_addr r = { htonl(net | 2) }, d = { htonl(net | 3) };
		inet_ntop(AF_INET, &r, router, sizeof(router));
		inet_ntop(AF_INET, &d, dns, sizeof(dns));
	}

	void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_NOW);
	tvpi_SCDynamicStoreCreate = sc ? dlsym(sc, "SCDynamicStoreCreate") : NULL;
	tvpi_SCDynamicStoreSetMultiple = sc ? dlsym(sc, "SCDynamicStoreSetMultiple") : NULL;
	if (tvpi_SCDynamicStoreCreate == NULL || tvpi_SCDynamicStoreSetMultiple == NULL) {
		fprintf(stderr, "libtvpi: configd: no SystemConfiguration\n");
		return;
	}
	tvpi_SCDynamicStoreRef store = tvpi_SCDynamicStoreCreate(NULL, CFSTR("libtvpi"), NULL, NULL);
	if (store == NULL) {
		fprintf(stderr, "libtvpi: configd: no dynamic store\n");
		return;
	}
	NSString *ip = @(addr), *sid = @"7C5A0B1E-7A9E-4B2E-9C11-0000000000E0";
	NSDictionary *keys = @{
		@"Setup:/Network/Global/IPv4": @{ @"ServiceOrder": @[sid] },
		[NSString stringWithFormat:@"Setup:/Network/Service/%@", sid]: @{ @"UserDefinedName": @"Ethernet" },
		[NSString stringWithFormat:@"Setup:/Network/Service/%@/Interface", sid]: @{
			@"DeviceName": @"en0", @"Hardware": @"Ethernet", @"Type": @"Ethernet", @"UserDefinedName": @"Ethernet" },
		[NSString stringWithFormat:@"Setup:/Network/Service/%@/IPv4", sid]: @{ @"ConfigMethod": @"Manual",
			@"Addresses": @[ip], @"SubnetMasks": @[@(mask)], @"Router": @(router) },
		[NSString stringWithFormat:@"Setup:/Network/Service/%@/DNS", sid]: @{ @"ServerAddresses": @[@(dns)] },
		[NSString stringWithFormat:@"State:/Network/Service/%@/IPv4", sid]: @{
			@"Addresses": @[ip], @"SubnetMasks": @[@(mask)], @"Router": @(router), @"InterfaceName": @"en0" },
		[NSString stringWithFormat:@"State:/Network/Service/%@/DNS", sid]: @{ @"ServerAddresses": @[@(dns)] },
		@"State:/Network/Interface/en0/Link": @{ @"Active": @YES },
	};
	Boolean ok = tvpi_SCDynamicStoreSetMultiple(store, (__bridge CFDictionaryRef)keys, NULL, NULL);
	fprintf(stderr, "libtvpi: configd: en0 %s/%s, router %s, DNS %s (%s): %s\n", addr, mask, router, dns,
	    from_lease ? "DHCP lease" : "QEMU's", ok ? "published" : "refused");
	CFRelease(store);
}

/*
 * The GPU's test (userland/mesa/gltest: OpenGL ES through Mesa, on the Pi 4's V3D if the kernel offers it), started
 * once after each boot with the boot-arg gltest=1 (it writes to the console; it takes the GPU for seconds, just when the
 * Home screen comes up, so not without). configd is only where it is started from:
 * a daemon that libtvpi is in and that starts early. Its TVPI_GL_* variables go to the test (boot-arg
 * exec_env=configd:TVPI_GL_SOFTWARE=1 has it draw in software).
 */
#include <sys/sysctl.h>

/* spawn.h's, which the tvOS SDK declares unavailable; libSystem has it */
extern int posix_spawn(pid_t *pid, const char *path, const void *actions, const void *attributes, char *const arguments[],
    char *const environment[]);

static void
gl_test_start(void)
{
	static const char test[] = "/usr/local/bin/tvpi-gltest", mark[] = "/private/var/tmp/.tvpi-gltest";
	extern char **environ;
	char boot[64] = "", ran[64] = "";
	size_t size = sizeof(boot) - 1;
	char *arguments[] = { (char *)test, NULL }, *environment[16];
	unsigned count = 0;
	pid_t pid = 0;
	int fd, error;

	char args[1024] = "";
	size_t args_size = sizeof(args) - 1;

	(void)sysctlbyname("kern.bootargs", args, &args_size, NULL, 0);
	if (strstr(args, "gltest=1") == NULL || access(test, X_OK) != 0) {
		return;
	}
	/* (once: configd may be started more than once in a boot) */
	(void)sysctlbyname("kern.bootsessionuuid", boot, &size, NULL, 0);
	fd = open(mark, O_RDONLY);
	if (fd >= 0) {
		(void)read(fd, ran, sizeof(ran) - 1);
		close(fd);
		if (boot[0] != 0 && strcmp(boot, ran) == 0) {
			return;
		}
	}
	fd = open(mark, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		(void)write(fd, boot, strlen(boot));
		close(fd);
	}
	for (char **e = environ; *e != NULL && count < 15; e++) {
		if (strncmp(*e, "TVPI_GL_", 8) == 0) {
			environment[count++] = *e;
		}
	}
	environment[count] = NULL;
	error = posix_spawn(&pid, test, NULL, NULL, arguments, environment);
	fprintf(stderr, "libtvpi: configd: %s: %s (pid %d)\n", test, error == 0 ? "started" : strerror(error), pid);
}

/*
 * Boot-arg tvpi_top=1: every 10 s, the twelve processes that used the most CPU in those 10 s (100% is one core), as
 * "top: name[pid] N%, ...". From configd, which runs as root and early. (libproc.h's, which the tvOS SDK leaves out.)
 */
extern int proc_listallpids(void *buffer, int buffersize);
extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int buffersize);
extern int proc_name(int pid, void *buffer, uint32_t buffersize);
struct tvpi_taskinfo {
	uint64_t virtual_size, resident_size, total_user, total_system, threads_user, threads_system;
	int32_t policy, faults, pageins, cow_faults, messages_sent, messages_received, syscalls_mach, syscalls_unix, csw,
	    threadnum, numrunning, priority;
};
#define TVPI_TOP_MOST 1024
#define TVPI_TOP_TOLD 12

static void
top_report(void)
{
	static int pids_before[TVPI_TOP_MOST];
	static uint64_t cpu_before[TVPI_TOP_MOST];
	static int count_before;
	static uint64_t at_before;
	int pids[TVPI_TOP_MOST], top[TVPI_TOP_TOLD];
	uint64_t cpu[TVPI_TOP_MOST], delta[TVPI_TOP_MOST], now = mach_absolute_time();

	memset(top, -1, sizeof(top));
	int count = proc_listallpids(pids, sizeof(pids));
	if (count <= 0) {
		return;
	}
	if (count > TVPI_TOP_MOST) {
		count = TVPI_TOP_MOST;
	}
	for (int i = 0; i < count; i++) {
		struct tvpi_taskinfo info;
		cpu[i] = proc_pidinfo(pids[i], 4 /* PROC_PIDTASKINFO */, 0, &info, sizeof(info)) == (int)sizeof(info) ?
		    info.total_user + info.total_system : 0;
		delta[i] = cpu[i];                  /* (all of it, if it was started since) */
		for (int k = 0; k < count_before; k++) {
			if (pids_before[k] == pids[i]) {
				delta[i] = cpu[i] > cpu_before[k] ? cpu[i] - cpu_before[k] : 0;
				break;
			}
		}
		for (int k = 0; k < TVPI_TOP_TOLD; k++) {
			if (delta[i] != 0 && (top[k] < 0 || delta[i] > delta[top[k]])) {
				memmove(&top[k + 1], &top[k], sizeof(int) * (size_t)(TVPI_TOP_TOLD - 1 - k));
				top[k] = i;
				break;
			}
		}
	}
	if (top[0] >= 0) {                          /* (the first time: since the machine started) */
		char line[800];
		int n = snprintf(line, sizeof(line), "top:");
		uint64_t elapsed = now - at_before, all = 0;
		for (int i = 0; i < count; i++) {
			all += delta[i];
		}
		for (int k = 0; k < TVPI_TOP_TOLD && top[k] >= 0 && n < (int)sizeof(line); k++) {
			char name[64] = "?";
			proc_name(pids[top[k]], name, sizeof(name));
			n += snprintf(line + n, sizeof(line) - (size_t)n, " %s[%d] %llu%%,", name, pids[top[k]],
			    delta[top[k]] * 100 / elapsed);
		}
		if (n < (int)sizeof(line)) {
			snprintf(line + n, sizeof(line) - (size_t)n, " all %llu%% of one core", all * 100 / elapsed);
		}
		static int console = -1;
		if (console < 0) {
			console = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);  /* (configd's stderr is not it) */
		}
		dprintf(console >= 0 ? console : STDERR_FILENO, "%s\n", line);
	}
	memcpy(pids_before, pids, sizeof(int) * (size_t)count);
	memcpy(cpu_before, cpu, sizeof(uint64_t) * (size_t)count);
	count_before = count;
	at_before = now;
	/* (the kernel's task times are in mach_absolute_time's units, as elapsed is) */
}

static bool
boot_arg_set(const char *name)
{
	char args[1024] = "";
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return false;
	}
	size_t len = strlen(name);
	for (char *p = args; (p = strstr(p, name)) != NULL; p += len) {
		if ((p == args || p[-1] == ' ') && p[len] == '=' && p[len + 1] == '1') {
			return true;
		}
	}
	return false;
}

__attribute__((constructor))
static void
libtvpi_configd_init(void)
{
	if (strcmp(getprogname(), "configd") != 0) {
		return;
	}
	gl_test_start();
	/* after configd's plugins have started; the kernel configures en0 a second after it boots */
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_global_queue(0, 0), ^{
		configd_publish_en0(30);
	});
	if (boot_arg_set("tvpi_top")) {
		static dispatch_source_t timer;     /* (kept: under ARC a local one would be released, and never fire) */
		timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0,
		    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
		dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), 10 * NSEC_PER_SEC,
		    NSEC_PER_SEC);
		dispatch_source_set_event_handler(timer, ^{
			top_report();
		});
		dispatch_resume(timer);
	}
}
