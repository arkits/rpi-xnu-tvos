/*
 * AVD.videodecoder: HEVC on the Pi 4's own decoder, for tvOS's VideoToolbox.
 *
 * VideoToolbox (in videocodecd) loads decoders by a list of paths; AVD is the name of Apple's hardware decoder, which is not
 * there without Apple's hardware. Ours rates itself above Apple's software decoder, so it is asked first. If it says no as a
 * session starts (a film the hardware does not decode, no kernel driver, no memory, a self-test that went wrong),
 * VideoToolbox asks Apple's, and the film plays as before.
 *
 * hevc.c makes the hardware's list of each packet; the kernel (MiniHEVC.cpp) has the hardware decode it, and makes the result
 * a pixel buffer's contents. That is no copy, unless somebody wants to read the pixels: the display controller shows them
 * from where the decoder left them. It is done on another thread, so that the hardware can begin the next one. Packets come in decoding order
 * and pictures leave in the same: VideoToolbox puts them in the order they are shown.
 */
#include "hevc.h"
#include "selftest.h"
#include "../../src/xnu-on-pi/xnu/iokit/Kernel/BCM2711HEVC.h"
#include "../../src/xnu-on-pi/xnu/iokit/Kernel/BCM2711Columns.h"
#include <CoreMedia/CoreMedia.h>
#include <IOSurface/IOSurfaceRef.h>
#include <VideoToolbox/VideoToolbox.h>
#include <arm_acle.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* ---- What VideoToolbox and its decoders say to each other (in no public header; WebKit's VP9 decoder is one, too) ---- */

typedef struct OpaqueCMBaseObject * CMBaseObjectRef;
typedef struct OpaqueVTVideoDecoderSession * VTVideoDecoderSession;
typedef struct OpaqueVTVideoDecoderFrame * VTVideoDecoderFrame;

struct base_class {
	uint64_t version;
	size_t storage;
	Boolean (*equal)(CMBaseObjectRef, CMBaseObjectRef);
	OSStatus (*invalidate)(CMBaseObjectRef);
	void (*finalize)(CMBaseObjectRef);
	CFStringRef (*describe)(CMBaseObjectRef);
	OSStatus (*copy_property)(CMBaseObjectRef, CFStringRef, CFAllocatorRef, void *);
	OSStatus (*set_property)(CMBaseObjectRef, CFStringRef, CFTypeRef);
	OSStatus (*barrier)(CMBaseObjectRef);
	const void * protocols;
};
struct decoder_class {
	uint64_t version;
	OSStatus (*start)(CMBaseObjectRef, VTVideoDecoderSession, CMVideoFormatDescriptionRef);
	OSStatus (*decode)(CMBaseObjectRef, VTVideoDecoderFrame, CMSampleBufferRef, VTDecodeFrameFlags, VTDecodeInfoFlags *);
	OSStatus (*copy_supported)(CMBaseObjectRef, CFDictionaryRef *);
	OSStatus (*set_properties)(CMBaseObjectRef, CFDictionaryRef);
	OSStatus (*copy_serializable)(CMBaseObjectRef, CFDictionaryRef *);
	Boolean (*can_accept)(CMBaseObjectRef, CMVideoFormatDescriptionRef);
	OSStatus (*finish)(CMBaseObjectRef);
	void * reserved[3];
};
struct vtable { const void * reserved; const struct base_class * base; const struct decoder_class * decoder; };

extern OSStatus CMDerivedObjectCreate(CFAllocatorRef, const void * vtable, const void * class_id, CMBaseObjectRef *);
extern void * CMBaseObjectGetDerivedStorage(CMBaseObjectRef);
extern const void * VTVideoDecoderGetClassID(void);
extern CVPixelBufferPoolRef VTDecoderSessionGetPixelBufferPool(VTVideoDecoderSession);
extern OSStatus VTDecoderSessionSetPixelBufferAttributes(VTVideoDecoderSession, CFDictionaryRef);
extern OSStatus VTDecoderSessionEmitDecodedFrame(VTVideoDecoderSession, VTVideoDecoderFrame, OSStatus, VTDecodeInfoFlags, CVImageBufferRef);
extern OSStatus VTRegisterVideoDecoderWithInfo(FourCharCode, CFDictionaryRef, OSStatus (*)(FourCharCode, CFAllocatorRef, CMBaseObjectRef *));
extern const CFStringRef kVTVideoDecoderInfo_Rating;

/* A few lines for each film, to the console (the serial line): a daemon's stderr is nowhere */
static void __printflike(1, 2)
say(const char * format, ...)
{
	static dispatch_once_t once;
	static int console;
	char line[256];
	va_list v;

	dispatch_once(&once, ^{
		const int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);

		console = fd >= 0 ? fd : STDERR_FILENO;
	});
	va_start(v, format);
	vsnprintf(line, sizeof(line), format, v);
	va_end(v);
	dprintf(console, "tvpi-hevc: %s\n", line);
}

/* ---- The kernel's decoder ---- */

/* (tvOS's SDK has no IOKit) */
typedef mach_port_t io_object_t;
static struct {
	CFMutableDictionaryRef (*matching)(const char *);
	io_object_t (*service)(mach_port_t, CFDictionaryRef);
	kern_return_t (*open)(io_object_t, task_port_t, uint32_t, io_object_t *);
	kern_return_t (*close)(io_object_t);
	kern_return_t (*release)(io_object_t);
	kern_return_t (*map)(io_object_t, uint32_t, task_port_t, mach_vm_address_t *, mach_vm_size_t *, uint32_t);
	kern_return_t (*unmap)(io_object_t, uint32_t, task_port_t, mach_vm_address_t);
	kern_return_t (*call)(io_object_t, uint32_t, const void *, size_t, void *, size_t *);
} io;

static void
io_load(void * unused)
{
	void * k = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);

	(void) unused;
	if (k == NULL) {
		return;
	}
	*(void **) &io.matching = dlsym(k, "IOServiceMatching");
	*(void **) &io.service = dlsym(k, "IOServiceGetMatchingService");
	*(void **) &io.open = dlsym(k, "IOServiceOpen");
	*(void **) &io.close = dlsym(k, "IOServiceClose");
	*(void **) &io.release = dlsym(k, "IOObjectRelease");
	*(void **) &io.map = dlsym(k, "IOConnectMapMemory64");
	*(void **) &io.unmap = dlsym(k, "IOConnectUnmapMemory64");
	*(void **) &io.call = dlsym(k, "IOConnectCallStructMethod");
}

struct hardware {
	io_object_t connection;
	struct tvpi_hevc_configure size;        /* what it has memory for */
	const uint8_t * frame[HEVC_MOST_FRAMES];
	uint8_t * stream;
	struct tvpi_hevc_command * commands;
};

static void
hardware_close(struct hardware * k)
{
	if (k->connection == 0) {
		return;
	}
	for (uint32_t i = 0; i < k->size.frames && i < HEVC_MOST_FRAMES; i++) {
		if (k->frame[i]) {
			io.unmap(k->connection, i, mach_task_self(), (mach_vm_address_t) k->frame[i]);
		}
	}
	if (k->stream) {
		io.unmap(k->connection, kHEVCStream, mach_task_self(), (mach_vm_address_t) k->stream);
	}
	if (k->commands) {
		io.unmap(k->connection, kHEVCCommands, mach_task_self(), (mach_vm_address_t) k->commands);
	}
	io.close(k->connection);
	memset(k, 0, sizeof(*k));
}

static void *
hardware_map(struct hardware * k, uint32_t what, uint64_t least, kern_return_t * e)
{
	mach_vm_address_t at = 0;
	mach_vm_size_t size = 0;

	if (*e == KERN_SUCCESS) {
		*e = io.map(k->connection, what, mach_task_self(), &at, &size, 1 /* kIOMapAnywhere */);
		if (*e == KERN_SUCCESS && size < least) {
			*e = KERN_INVALID_ARGUMENT;
		}
	}
	return *e == KERN_SUCCESS ? (void *) at : NULL;
}

/* A connection with memory for this sequence's pictures. READ: which are also mapped here */
static bool
hardware_open(struct hardware * k, const struct hevc_sps * q, bool read)
{
	static dispatch_once_t once;
	struct tvpi_hevc_about about = { 0 };
	const uint32_t pixels = q->width * q->height;
	size_t n;
	io_object_t service;
	kern_return_t e;

	memset(k, 0, sizeof(*k));
	dispatch_once_f(&once, NULL, io_load);
	if (io.matching == NULL || io.service == NULL || io.open == NULL || io.close == NULL || io.release == NULL || io.map == NULL ||
	    io.unmap == NULL || io.call == NULL) {
		say("no IOKit");
		return false;
	}
	service = io.service(0, io.matching("MiniHEVC"));
	if (service == 0) {
		say("the kernel has no decoder");
		return false;
	}
	e = io.open(service, mach_task_self(), 0, &k->connection);
	io.release(service);
	if (e != KERN_SUCCESS) {
		say("cannot open the kernel's decoder: %#x", e);
		k->connection = 0;
		return false;
	}
	n = sizeof(about);
	e = io.call(k->connection, kHEVCAbout, &about, sizeof(about), &about, &n);
	if (e == KERN_SUCCESS && about.version != 2) {
		e = KERN_INVALID_ARGUMENT;
	}
	if (e == KERN_SUCCESS) {
		k->size = (struct tvpi_hevc_configure) {
			.width = q->width, .height = q->height, .bits = q->bits, .frames = q->pictures + 1U,
			.stream = pixels + (256 << 10), .commands = pixels > 1920 * 1088 ? 1 << 18 : 1 << 17,
		};
		n = sizeof(k->size);
		e = io.call(k->connection, kHEVCConfigure, &k->size, sizeof(k->size), &k->size, &n);
	}
	for (uint32_t i = 0; read && e == KERN_SUCCESS && i < k->size.frames; i++) {
		k->frame[i] = hardware_map(k, i, k->size.frame, &e);
	}
	k->stream = hardware_map(k, kHEVCStream, k->size.stream, &e);
	k->commands = hardware_map(k, kHEVCCommands, k->size.commands * sizeof(*k->commands), &e);
	if (e != KERN_SUCCESS) {
		say("the kernel's decoder does not take %ux%u, %u bits: %#x", q->width, q->height, q->bits, e);
		hardware_close(k);
		return false;
	}
	return true;
}

/* One picture; its packet is in the stream's memory */
static kern_return_t
hardware_decode(struct hardware * k, const struct hevc_job * job, uint32_t bytes)
{
	struct tvpi_hevc_decode d = {
		.stream = bytes, .commands = job->count, .config = job->config, .poc = job->poc,
		.frame = job->frame, .collocated = job->collocated, .motion = job->motion,
	};
	size_t n = sizeof(d);

	if (job->count > k->size.commands) {
		return KERN_RESOURCE_SHORTAGE;
	}
	memcpy(d.references, job->references, sizeof(d.references));
	_Static_assert(sizeof(*job->commands) == sizeof(*k->commands), "one kind of command");
	memcpy(k->commands, job->commands, job->count * sizeof(*job->commands));
	return io.call(k->connection, kHEVCDecode, &d, sizeof(d), &d, &n);
}

/* What is shown of frame N is what pixel buffer B has from now on */
static kern_return_t
hardware_show(const struct hardware * k, unsigned n, const struct hevc_sps * q, CVPixelBufferRef b)
{
	const IOSurfaceRef surface = CVPixelBufferGetIOSurface(b);
	struct tvpi_hevc_show s = {
		.frame = n, .surface = surface ? IOSurfaceGetID(surface) : 0, .left = q->left, .top = q->top,
		.width = q->width - q->left - q->right, .height = q->height - q->top - q->bottom,
	};
	size_t size = sizeof(s);

	return io.call(k->connection, kHEVCShow, &s, sizeof(s), &s, &size);
}

/* The same into NV12's or P010's two planes in memory of ours: for the self-test */
static void
hardware_copy(const struct hardware * k, unsigned n, const struct hevc_sps * q, uint8_t * y, size_t y_stride, uint8_t * uv, size_t uv_stride)
{
	const uint8_t * f = k->frame[n];
	const uint32_t width = q->width - q->left - q->right, height = q->height - q->top - q->bottom;

	columns_copy(y, y_stride, f + q->top * 128, k->size.column, q->bits, q->left, width, height);
	columns_copy(uv, uv_stride, f + (k->size.rows + q->top / 2) * 128, k->size.column, q->bits, q->left, width, height / 2);
}

/* ---- The self-test: before the hardware is given a film, it has to decode a small one to the last bit ---- */

static uint32_t
crc32_of(const uint8_t * p, size_t n)
{
	uint32_t crc = ~0U;

	for (; n >= 8; n -= 8, p += 8) {
		uint64_t v;

		memcpy(&v, p, 8);
		crc = __crc32d(crc, v);
	}
	return ~crc;
}

static bool
selftest(unsigned bits)
{
	const uint8_t * film = bits == 8 ? selftest_film8 : selftest_film10;
	const size_t size = bits == 8 ? sizeof(selftest_film8) : sizeof(selftest_film10);
	const uint32_t * expected = bits == 8 ? selftest_crc8 : selftest_crc10;
	const size_t stride = SELFTEST_WIDTH * (bits == 8 ? 1 : 2), bytes = stride * SELFTEST_HEIGHT * 3 / 2;
	struct hevc * h = calloc(1, sizeof(*h));
	uint8_t * picture = malloc(bytes);
	struct hardware k = { 0 };
	struct hevc_job job = { 0 };
	unsigned right = 0;
	const char * why = h && picture ? NULL : "no memory";

	for (size_t begin = 0, at = 0; why == NULL && at < size;) {
		const uint32_t n = (uint32_t) film[at] << 24 | (uint32_t) film[at + 1] << 16 | (uint32_t) film[at + 2] << 8 | film[at + 3];

		at += 4 + n;
		if (n != 0) {
			continue;
		}
		/* a packet: from BEGIN to the zero length. Looked at once from here, so that the picture's size is known */
		const uint32_t packet = (uint32_t) (at - 4 - begin);
		uint8_t * aligned = NULL;
		kern_return_t e;

		if (posix_memalign((void **) &aligned, 64, packet) != 0) {
			why = "no memory";
			break;
		}
		memcpy(aligned, film + begin, packet);
		begin = at;
		if (hevc_picture(h, aligned, packet, 4, &job) != HEVC_OK || job.poc >= SELFTEST_PICTURES) {
			why = h->why;
		} else if (k.connection == 0 && !hardware_open(&k, h->active, true)) {
			why = "no decoder";
		} else {
			memcpy(k.stream, aligned, packet);
			e = hardware_decode(&k, &job, packet);
			if (e != KERN_SUCCESS) {
				why = "the hardware did not decode it";
			} else {
				hardware_copy(&k, job.frame, h->active, picture, stride, picture + stride * SELFTEST_HEIGHT, stride);
				if (crc32_of(picture, bytes) == expected[job.poc]) {
					right++;
				} else {
					why = "a picture is not what it should be";
				}
			}
		}
		free(aligned);
	}
	hardware_close(&k);
	if (why == NULL && right != SELFTEST_PICTURES) {
		why = "pictures are missing";
	}
	say("self-test, %u bits: %u of %d pictures right%s%s", bits, right, SELFTEST_PICTURES, why ? ": " : "", why ? why : "");
	free(job.commands);
	free(picture);
	free(h);
	return why == NULL;
}

/* Once for each kind of pixels, in a process that decodes films */
static bool
trusted(unsigned bits)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static int8_t result[2];
	int8_t * const r = &result[bits != 8];
	bool ok;

	pthread_mutex_lock(&lock);
	if (*r == 0) {
		*r = selftest(bits) ? 1 : -1;
	}
	ok = *r > 0;
	pthread_mutex_unlock(&lock);
	return ok;
}

/* ---- A session ---- */

enum { MOST_COPIES = 3 };               /* pictures decoded and not yet copied */

struct decoder {
	VTVideoDecoderSession session;  /* (VideoToolbox's: it outlives this) */
	struct hevc h;
	struct hevc_job job;
	struct hardware k;
	unsigned length;                /* of the lengths before NALs */
	bool full_range;
	struct hevc_sps shown;          /* what the session's pixel buffers are for */
	dispatch_queue_t copier;
	dispatch_semaphore_t room;
	_Atomic uint32_t copying;       /* frames that are being copied */
	uint32_t failures;              /* one after another */
	uint64_t pictures, dropped, since;
	_Atomic uint64_t copy_ns;
	char why[120];
};

struct copy {
	struct decoder * d;
	VTVideoDecoderFrame frame;
	unsigned number;
	bool hidden;
};

static struct decoder *
decoder_of(CMBaseObjectRef o)
{
	return *(struct decoder **) CMBaseObjectGetDerivedStorage(o);
}

static void
nothing(void * unused)
{
	(void) unused;
}

/* All that was decoded has been given away */
static void
settle(struct decoder * d)
{
	if (d->copier) {
		dispatch_sync_f(d->copier, NULL, nothing);
	}
}

static bool
same_picture(const struct hevc_sps * a, const struct hevc_sps * b)
{
	return a->width == b->width && a->height == b->height && a->bits == b->bits && a->left == b->left && a->right == b->right &&
	    a->top == b->top && a->bottom == b->bottom;
}

/* Memory and pixel buffers for the pictures of Q, if those at hand are for others */
static OSStatus
prepare(struct decoder * d, const struct hevc_sps * q)
{
	if (d->k.connection == 0 || d->k.size.width != q->width || d->k.size.height != q->height || d->k.size.bits != q->bits ||
	    d->k.size.frames <= q->pictures) {
		settle(d);
		hardware_close(&d->k);
		if (!hardware_open(&d->k, q, false)) {
			return kVTCouldNotFindVideoDecoderErr;
		}
	}
	if (d->shown.width != 0 && same_picture(&d->shown, q)) {
		return noErr;
	}
	settle(d);

	const int32_t width = (int32_t) (q->width - q->left - q->right), height = (int32_t) (q->height - q->top - q->bottom), row = 64;
	const int32_t format = (int32_t) (q->bits == 8 ?
	    (d->full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) :
	    (d->full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange));
	const void * keys[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferBytesPerRowAlignmentKey,
		                kCVPixelBufferIOSurfacePropertiesKey };
	const void * values[] = { CFNumberCreate(NULL, kCFNumberSInt32Type, &format), CFNumberCreate(NULL, kCFNumberSInt32Type, &width),
		                  CFNumberCreate(NULL, kCFNumberSInt32Type, &height), CFNumberCreate(NULL, kCFNumberSInt32Type, &row),
		                  CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) };
	CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const OSStatus e = VTDecoderSessionSetPixelBufferAttributes(d->session, attributes);

	for (unsigned i = 0; i < 5; i++) {
		CFRelease(values[i]);
	}
	CFRelease(attributes);
	if (e != noErr) {
		say("no pixel buffers of %dx%d: %d", width, height, (int) e);
		return e;
	}
	d->shown = *q;
	return noErr;
}

static OSStatus
start(CMBaseObjectRef o, VTVideoDecoderSession session, CMVideoFormatDescriptionRef format)
{
	struct decoder * d = decoder_of(o);
	const struct hevc_sps * q = NULL;
	size_t sets = 0;
	int length = 0;
	CFTypeRef range = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo);
	OSStatus e;

	d->session = session;
	d->full_range = range != NULL && CFGetTypeID(range) == CFBooleanGetTypeID() && CFBooleanGetValue(range);
	e = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, 0, NULL, NULL, &sets, &length);
	d->length = (unsigned) length;
	if (e != noErr || length < 1 || length > 4) {
		say("no parameter sets with the film: %d; it is Apple's", (int) e);
		return kVTVideoDecoderUnsupportedDataFormatErr;
	}
	for (size_t i = 0; i < sets; i++) {
		const uint8_t * p;
		size_t n;

		if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, i, &p, &n, NULL, NULL) == noErr) {
			(void) hevc_parameters(&d->h, p, n);
		}
	}
	for (unsigned i = 0; i < 16; i++) {
		if (!d->h.sps[i].valid) {
			continue;
		}
		if (!hevc_supported(&d->h, &d->h.sps[i])) {
			say("not for the hardware: %s; it is Apple's", d->h.why);
			return kVTVideoDecoderUnsupportedDataFormatErr;
		}
		q = q ? q : &d->h.sps[i];
	}
	for (unsigned i = 0; i < 64; i++) {
		if (d->h.pps[i].valid && d->h.pps[i].wavefront && d->h.pps[i].tiles) {
			say("not for the hardware: tiles and wavefronts; it is Apple's");
			return kVTVideoDecoderUnsupportedDataFormatErr;
		}
	}
	if (q == NULL) {
		say("no parameter sets with the film; it is Apple's");
		return kVTVideoDecoderUnsupportedDataFormatErr;
	}
	if (!trusted(q->bits)) {
		return kVTCouldNotFindVideoDecoderErr;
	}
	e = prepare(d, q);
	if (e == noErr) {
		d->since = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		say("%ux%u, %u bits, on the hardware", q->width - q->left - q->right, q->height - q->top - q->bottom, q->bits);
	} else {
		hardware_close(&d->k);
	}
	return e;
}

/* On the copier's thread, one after another */
static void
copy_out(void * p)
{
	struct copy c = *(struct copy *) p;
	struct decoder * d = c.d;
	CVPixelBufferRef b = NULL;
	OSStatus e = noErr;

	free(p);
	if (!c.hidden) {
		const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

		e = CVPixelBufferPoolCreatePixelBuffer(NULL, VTDecoderSessionGetPixelBufferPool(d->session), &b);
		if (e == noErr) {
			const kern_return_t k = hardware_show(&d->k, c.number, &d->shown, b);

			if (k != KERN_SUCCESS) {
				static _Atomic unsigned told;

				if (atomic_fetch_add(&told, 1) < 4) {
					say("a picture does not get to its pixel buffer: %#x", k);
				}
				e = kVTVideoDecoderMalfunctionErr;
			}
		}
		atomic_fetch_add(&d->copy_ns, clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from);
	}
	atomic_fetch_and(&d->copying, ~(1U << c.number));
	VTDecoderSessionEmitDecodedFrame(d->session, c.frame, e, b ? 0 : kVTDecodeInfo_FrameDropped, e == noErr ? b : NULL);
	if (b) {
		CFRelease(b);
	}
	dispatch_semaphore_signal(d->room);
}

/* A packet without a picture to show: said after those before it */
struct none { struct decoder * d; VTVideoDecoderFrame frame; OSStatus status; };

static void
none_out(void * p)
{
	struct none n = *(struct none *) p;

	free(p);
	VTDecoderSessionEmitDecodedFrame(n.d->session, n.frame, n.status, kVTDecodeInfo_FrameDropped, NULL);
}

static OSStatus
no_picture(struct decoder * d, VTVideoDecoderFrame frame, OSStatus status)
{
	struct none * n = malloc(sizeof(*n));

	d->dropped++;
	if (n == NULL) {
		return kVTAllocationFailedErr;
	}
	*n = (struct none) { d, frame, status };
	dispatch_async_f(d->copier, n, none_out);
	return noErr;
}

static OSStatus
decode(CMBaseObjectRef o, VTVideoDecoderFrame frame, CMSampleBufferRef sample, VTDecodeFrameFlags flags, VTDecodeInfoFlags * info)
{
	struct decoder * d = decoder_of(o);
	CMBlockBufferRef data = CMSampleBufferGetDataBuffer(sample);
	const size_t n = data ? CMBlockBufferGetDataLength(data) : 0;
	CFTypeRef reset = CMGetAttachment(sample, kCMSampleBufferAttachmentKey_ResetDecoderBeforeDecoding, NULL);
	enum hevc_result r;
	struct copy * c;
	kern_return_t k;

	if (info) {
		*info |= kVTDecodeInfo_Asynchronous;
	}
	if (reset != NULL && CFGetTypeID(reset) == CFBooleanGetTypeID() && CFBooleanGetValue(reset)) {
		hevc_forget(&d->h);
	}
	if (n == 0 || n > d->k.size.stream || CMBlockBufferCopyDataBytes(data, 0, n, d->k.stream) != noErr) {
		say("a packet of %zu bytes is not decoded", n);
		return no_picture(d, frame, noErr);
	}
	r = hevc_picture(&d->h, d->k.stream, n, d->length, &d->job);
	if (r == HEVC_UNSUPPORTED) {
		say("not for the hardware, from here on: %s", d->h.why);
		return no_picture(d, frame, kVTVideoDecoderUnsupportedDataFormatErr);
	}
	if (r != HEVC_OK) {
		if (r == HEVC_BAD && strcmp(d->why, d->h.why) != 0) {
			strlcpy(d->why, d->h.why, sizeof(d->why));
			say("a damaged packet: %s", d->why);
		}
		return no_picture(d, frame, noErr);
	}
	if (d->h.active->width != d->k.size.width || d->h.active->height != d->k.size.height || d->h.active->bits != d->k.size.bits ||
	    d->h.active->pictures >= d->k.size.frames || !same_picture(d->h.active, &d->shown)) {
		/* another sequence: it begins with this picture, so nothing in the old memory is needed */
		const OSStatus e = prepare(d, d->h.active);

		if (e != noErr || n > d->k.size.stream || CMBlockBufferCopyDataBytes(data, 0, n, d->k.stream) != noErr) {
			return no_picture(d, frame, e != noErr ? e : kVTVideoDecoderBadDataErr);
		}
	}
	if (atomic_load(&d->copying) & 1U << d->job.frame) {
		settle(d);              /* (its memory's last picture is still being copied) */
	}
	k = hardware_decode(&d->k, &d->job, (uint32_t) n);
	d->pictures++;
	if (k != KERN_SUCCESS) {
		/* One picture fewer is not the end of a film; but if none comes any more, the player has to know */
		if (++d->failures == 1) {
			say("a picture is not decoded: %#x", k);
		}
		return no_picture(d, frame, d->failures < 24 ? noErr : kVTVideoDecoderMalfunctionErr);
	}
	d->failures = 0;
	c = malloc(sizeof(*c));
	if (c == NULL) {
		return kVTAllocationFailedErr;
	}
	*c = (struct copy) { d, frame, d->job.frame, (flags & kVTDecodeFrame_DoNotOutputFrame) != 0 };
	dispatch_semaphore_wait(d->room, DISPATCH_TIME_FOREVER);
	atomic_fetch_or(&d->copying, 1U << c->number);
	dispatch_async_f(d->copier, c, copy_out);
	return noErr;
}

static OSStatus
finish(CMBaseObjectRef o)
{
	settle(decoder_of(o));
	return noErr;
}

/* The next film's description, for the same session: only if nothing has to change for it */
static Boolean
can_accept(CMBaseObjectRef o, CMVideoFormatDescriptionRef format)
{
	(void) o; (void) format;
	return false;
}

static OSStatus
invalidate(CMBaseObjectRef o)
{
	struct decoder * d = decoder_of(o);

	if (d == NULL) {
		return noErr;
	}
	settle(d);
	if (d->pictures != 0) {
		say("%llu pictures in %llu ms, %llu packets without one; %llu us to give each away", d->pictures,
		    (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - d->since) / 1000000, d->dropped, atomic_load(&d->copy_ns) / 1000 / d->pictures);
		d->pictures = 0;
	}
	hardware_close(&d->k);
	return noErr;
}

static void
finalize(CMBaseObjectRef o)
{
	struct decoder ** at = CMBaseObjectGetDerivedStorage(o), * d = *at;

	if (d == NULL) {
		return;
	}
	(void) invalidate(o);
	*at = NULL;
	if (d->copier) {
		dispatch_release(d->copier);
	}
	if (d->room) {
		dispatch_release(d->room);
	}
	free(d->job.commands);
	free(d);
}

static CFStringRef
describe(CMBaseObjectRef o)
{
	(void) o;
	return CFStringCreateCopy(NULL, CFSTR("HEVC on the Raspberry Pi 4's decoder"));
}

static OSStatus
create(FourCharCode codec, CFAllocatorRef allocator, CMBaseObjectRef * out)
{
	static const struct base_class base = {
		.version = 1, .storage = sizeof(struct decoder *), .invalidate = invalidate, .finalize = finalize, .describe = describe,
	};
	static const struct decoder_class decoder = {
		.version = 1, .start = start, .decode = decode, .can_accept = can_accept, .finish = finish,
	};
	static const struct vtable vtable = { NULL, &base, &decoder };
	struct decoder * d = calloc(1, sizeof(*d));
	OSStatus e;

	(void) codec;
	if (d == NULL) {
		return kVTAllocationFailedErr;
	}
	d->copier = dispatch_queue_create("tvpi-hevc.copy", dispatch_queue_attr_make_with_qos_class(NULL, QOS_CLASS_USER_INTERACTIVE, 0));
	d->room = dispatch_semaphore_create(MOST_COPIES);
	e = CMDerivedObjectCreate(allocator, &vtable, VTVideoDecoderGetClassID(), out);
	if (e != noErr) {
		say("CoreMedia does not take the decoder: %d", (int) e);
		dispatch_release(d->copier);
		dispatch_release(d->room);
		free(d);
		return e;
	}
	*(struct decoder **) CMBaseObjectGetDerivedStorage(*out) = d;
	return noErr;
}

/* VideoToolbox calls this as it loads its decoders */
__attribute__((visibility("default"))) void
AVDRegister(void)
{
	const int32_t rating = 1000;    /* (without one, a decoder has a few) */
	const void * key = kVTVideoDecoderInfo_Rating, * value = CFNumberCreate(NULL, kCFNumberSInt32Type, &rating);
	CFDictionaryRef about = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	(void) VTRegisterVideoDecoderWithInfo(kCMVideoCodecType_HEVC, about, create);
	(void) VTRegisterVideoDecoderWithInfo('hev1', about, create);
	CFRelease(about);
	CFRelease(value);
}
