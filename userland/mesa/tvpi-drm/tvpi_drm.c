/*
 * The libdrm of xf86drm.h (see there): Linux's DRM requests to the kernel's GPU driver as calls of its IOKit user
 * client. A request's number (the low byte of the ioctl code) is the call's selector, and its structure goes in and
 * comes back as it is; pointers in it (a job's list of buffers) are read by the kernel from this process. A buffer's
 * memory is the client memory of the type that is the buffer's handle.
 *
 * v3d knows its device by a file descriptor. It gets one that means nothing (/dev/null): there is one GPU, and one
 * connection to it in a process.
 */
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/ioccom.h>
#include <unistd.h>

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_time.h>

#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"

/*
 * IOKit has no public framework in the tvOS SDK: its calls are looked up in the device's copy, and declared here
 * as IOKitLib.h declares them.
 */
typedef mach_port_t io_object_t, io_service_t, io_connect_t;
#define kIOMapAnywhere          0x00000001
#define kIOMapReadOnly          0x00001000
#define kIOReturnNoMemory       ((kern_return_t)0xe00002bd)
#define kIOReturnBadArgument    ((kern_return_t)0xe00002c2)
#define kIOReturnUnsupported    ((kern_return_t)0xe00002c7)
#define kIOReturnBusy           ((kern_return_t)0xe00002d5)
#define kIOReturnTimeout        ((kern_return_t)0xe00002d6)
#define kIOReturnNotFound       ((kern_return_t)0xe00002f0)
static CFMutableDictionaryRef (*IOServiceMatching)(const char *name);
static io_service_t (*IOServiceGetMatchingService)(mach_port_t main_port, CFDictionaryRef matching);
static kern_return_t (*IOServiceOpen)(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
static kern_return_t (*IOObjectRelease)(io_object_t object);
static kern_return_t (*IOConnectCallStructMethod)(mach_port_t connect, uint32_t selector, const void *input, size_t input_size,
    void *output, size_t *output_size);
static kern_return_t (*IOConnectMapMemory64)(io_connect_t connect, uint32_t type, task_port_t task, mach_vm_address_t *address,
    mach_vm_size_t *size, uint32_t options);
static kern_return_t (*IOConnectUnmapMemory64)(io_connect_t connect, uint32_t type, task_port_t task, mach_vm_address_t address);
static kern_return_t (*IOConnectTrap3)(io_connect_t connect, uint32_t index, uintptr_t p1, uintptr_t p2, uintptr_t p3);

static bool
iokit(void)
{
	void *library = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);

	if (library == NULL) {
		return false;
	}
	IOServiceMatching = dlsym(library, "IOServiceMatching");
	IOServiceGetMatchingService = dlsym(library, "IOServiceGetMatchingService");
	IOServiceOpen = dlsym(library, "IOServiceOpen");
	IOObjectRelease = dlsym(library, "IOObjectRelease");
	IOConnectCallStructMethod = dlsym(library, "IOConnectCallStructMethod");
	IOConnectMapMemory64 = dlsym(library, "IOConnectMapMemory64");
	IOConnectUnmapMemory64 = dlsym(library, "IOConnectUnmapMemory64");
	IOConnectTrap3 = dlsym(library, "IOConnectTrap3");      /* (may be missing: then every call is a message) */
	return IOServiceMatching != NULL && IOServiceGetMatchingService != NULL && IOServiceOpen != NULL && IOObjectRelease != NULL &&
	       IOConnectCallStructMethod != NULL && IOConnectMapMemory64 != NULL && IOConnectUnmapMemory64 != NULL;
}

#define TVPI_V3D_SERVICE        "MiniV3D"
/* The requests that are not Linux's: the job a syncobj stands for, read and set (a "sync file" is kept here). */
#define TVPI_V3D_SYNC_GET       0xe0
#define TVPI_V3D_SYNC_SET       0xe1
struct tvpi_v3d_sync {
	uint32_t handle, pad;
	uint64_t job;           /* 0: none, nothing to wait for */
};

static io_connect_t connection;
static int connection_fd = -1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool by_trap;            /* calls by IOConnectTrap3, not a Mach message each (see call()) */

/*
 * Whether a buffer is idle, known here without a call. The kernel keeps the count of jobs done in a page this
 * process maps read-only (client memory of type TVPI_V3D_DONE_PAGE), and gives back a job's number (its low 32 bits)
 * in SUBMIT_CL's pad and SUBMIT_TFU's v71.pad. last_job[handle] is the latest job that named the buffer, as the
 * kernel's own record is: only this process's jobs name its handles. A buffer is idle once the count has reached it.
 * A handle the kernel hands out again is a new buffer, idle there; a number left from the old one is idle here too,
 * or not yet, which only costs a call. JOB_UNKNOWN: ask the kernel.
 */
#define TVPI_V3D_DONE_PAGE      0x40000000U
#define HANDLES                 65537
#define JOB_UNKNOWN             UINT64_MAX
static volatile uint64_t *done_page;
static uint64_t last_job[HANDLES];
static uint32_t waits_here;     /* WAIT_BO answered without a call, since the last stats line */

static uint64_t
done_now(void)
{
	return __atomic_load_n(done_page, __ATOMIC_ACQUIRE);
}

/* the job of a number's low 32 bits: the one within 2^31 of the count of jobs done */
static uint64_t
job_of(uint32_t low)
{
	const uint64_t done = done_now();

	return done + (uint64_t)(int64_t)(int32_t)(low - (uint32_t)done);
}

static void
job_names(uint32_t handle, uint64_t job)
{
	if (handle == 0 || handle >= HANDLES) {
		return;
	}
	uint64_t was = __atomic_load_n(&last_job[handle], __ATOMIC_RELAXED);
	/* (the latest wins, whichever thread tells it first) */
	while ((was == JOB_UNKNOWN || was < job || job == JOB_UNKNOWN) &&
	    !__atomic_compare_exchange_n(&last_job[handle], &was, job, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}

int
drmOpenWithType(const char *name, const char *busid, int type)
{
	io_service_t service;
	int fd = -1;

	(void)busid;
	(void)type;
	if (strcmp(name, "v3d") != 0) {
		return -1;
	}
	pthread_mutex_lock(&lock);
	if (connection_fd < 0 && iokit()) {
		service = IOServiceGetMatchingService(0, IOServiceMatching(TVPI_V3D_SERVICE));
		if (service != 0) {
			if (IOServiceOpen(service, mach_task_self(), 0, &connection) == 0) {
				mach_vm_address_t address = 0;
				mach_vm_size_t mapped = 0;

				connection_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
				/* (a kernel without the page: every wait is a call, as before) */
				if (getenv("TVPI_DRM_WAIT_CALLS") == NULL &&
				    IOConnectMapMemory64(connection, TVPI_V3D_DONE_PAGE, mach_task_self(), &address, &mapped,
				    kIOMapAnywhere | kIOMapReadOnly) == 0 && mapped >= sizeof(uint64_t)) {
					done_page = (volatile uint64_t *)(uintptr_t)address;
				}
				/*
				 * A kernel with the trap answers selector 0 "unsupported", like the message would; one
				 * without it answers success, having done nothing (iokit_user_client_trap with no trap).
				 */
				if (getenv("TVPI_DRM_MESSAGES") == NULL && IOConnectTrap3 != NULL) {
					uint64_t nothing = 0;
					by_trap = IOConnectTrap3(connection, 0, 0, (uintptr_t)&nothing, 0) == kIOReturnUnsupported;
				}
			}
			IOObjectRelease(service);
		}
	}
	if (connection_fd >= 0) {
		fd = fcntl(connection_fd, F_DUPFD_CLOEXEC, 3);
	}
	pthread_mutex_unlock(&lock);
	return fd;
}

static int
call(unsigned number, void *data, size_t size)
{
	size_t returned = size;
	kern_return_t result = by_trap ? IOConnectTrap3(connection, 0, number, (uintptr_t)data, size) :
	    IOConnectCallStructMethod(connection, number, data, size, data, &returned);

	switch (result) {
	case 0:
		return 0;
	case kIOReturnNoMemory:
		return ENOMEM;
	case kIOReturnBadArgument:
		return EINVAL;
	case kIOReturnTimeout:
		return ETIME;
	case kIOReturnBusy:
		return EBUSY;
	case kIOReturnNotFound:
		return ENOENT;
	case kIOReturnUnsupported:
		return ENOSYS;
	default:
		return EIO;
	}
}

#define TVPI_V3D_SURFACE        0xe2
/* a surface asked about by tvpi_drm_surface() and not yet taken by name */
static struct {
	uint32_t surface, handle, size;
} asked;

int
tvpi_drm_surface(int fd, struct tvpi_drm_surface *surface)
{
	struct drm_gem_close stale = { 0 };
	int error = call(TVPI_V3D_SURFACE, surface, sizeof(*surface));

	(void)fd;
	if (error != 0) {
		errno = error;
		return -1;
	}
	pthread_mutex_lock(&lock);
	stale.handle = asked.handle;
	asked.surface = surface->surface;
	asked.handle = surface->handle;
	asked.size = surface->size;
	pthread_mutex_unlock(&lock);
	if (stale.handle != 0) {
		(void)call(DRM_IOCTL_GEM_CLOSE & 0xff, &stale, sizeof(stale));
	}
	return 0;
}

void
tvpi_drm_surface_done(int fd, uint32_t surface)
{
	struct drm_gem_close stale = { 0 };

	(void)fd;
	pthread_mutex_lock(&lock);
	if (asked.handle != 0 && asked.surface == surface) {
		stale.handle = asked.handle;
		asked.handle = 0;
	}
	pthread_mutex_unlock(&lock);
	if (stale.handle != 0) {
		(void)call(DRM_IOCTL_GEM_CLOSE & 0xff, &stale, sizeof(stale));
	}
}

/* Linux's "open the buffer of this name": the name is an IOSurface's ID here, and the buffer its pixels. */
static int
open_by_name(struct drm_gem_open *request)
{
	struct tvpi_drm_surface surface = { .surface = request->name };
	int error = 0;

	pthread_mutex_lock(&lock);
	if (asked.handle != 0 && asked.surface == request->name) {
		surface.handle = asked.handle;
		surface.size = asked.size;
		asked.handle = 0;
	}
	pthread_mutex_unlock(&lock);
	if (surface.handle == 0) {
		error = call(TVPI_V3D_SURFACE, &surface, sizeof(surface));
	}
	request->handle = surface.handle;
	request->size = surface.size;
	return error;
}

/*
 * What Mesa's requests of the kernel cost (a line on stderr, which is the serial console, every 10 s that had any;
 * TVPI_DRM_STATS=0: none): for each kind, how many, the microseconds they took in all and the longest. Slot 256 is
 * the mapping of buffers into the process (tvpi_drm_map).
 */
static struct {
	uint32_t calls;
	uint64_t ticks, most;
} stats[257];
static uint64_t stats_since;
static int stats_on = -1;
static mach_timebase_info_data_t stats_base;

static const char *
stats_name(unsigned nr, char *buf)
{
	switch (nr) {
	case 0x40: return "SUBMIT_CL";
	case 0x41: return "WAIT_BO";
	case 0x42: return "CREATE_BO";
	case 0x43: return "MMAP_BO";
	case 0x44: return "GET_PARAM";
	case 0x45: return "GET_BO_OFFSET";
	case 0x46: return "SUBMIT_TFU";
	case 0x09: return "GEM_CLOSE";
	case 0x0b: return "GEM_OPEN";
	case 0xbf: return "SYNCOBJ_CREATE";
	case 0xc0: return "SYNCOBJ_DESTROY";
	case 0xc3: return "SYNCOBJ_WAIT";
	case 0xc4: return "SYNCOBJ_RESET";
	case 0xe0: return "SYNC_GET";
	case 0xe1: return "SYNC_SET";
	case 0xe2: return "SURFACE_OPEN";
	case 256: return "map";
	default: snprintf(buf, 8, "%#x", nr); return buf;
	}
}

static uint64_t
stats_us(uint64_t ticks)
{
	return ticks * stats_base.numer / stats_base.denom / 1000;
}

static void
stats_add(unsigned nr, uint64_t began)
{
	const uint64_t now = mach_absolute_time(), took = now - began;

	stats[nr].calls++;
	stats[nr].ticks += took;
	stats[nr].most = took > stats[nr].most ? took : stats[nr].most;
	if (stats_since == 0) {
		stats_since = now;
	} else if (stats_us(now - stats_since) >= 10000000) {
		char line[900], name[8];
		int n = snprintf(line, sizeof(line), "tvpi-drm: %llu s%s:", (unsigned long long)(stats_us(now - stats_since) / 1000000),
		    by_trap ? " (by trap)" : "");

		/* (the six that took longest in all) */
		for (int shown = 0; shown < 6; shown++) {
			int top = -1;

			for (int i = 0; i < 257; i++) {
				if (stats[i].calls != 0 && (top < 0 || stats[i].ticks > stats[top].ticks)) {
					top = i;
				}
			}
			if (top < 0) {
				break;
			}
			n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %u in %llu us (%llu each, %llu at most);",
			    stats_name((unsigned)top, name), stats[top].calls, (unsigned long long)stats_us(stats[top].ticks),
			    (unsigned long long)(stats_us(stats[top].ticks) / stats[top].calls), (unsigned long long)stats_us(stats[top].most));
			stats[top].calls = 0;
		}
		if (waits_here != 0 && n < (int)sizeof(line)) {
			n += snprintf(line + n, sizeof(line) - (size_t)n, " WAIT_BO answered here %u", waits_here);
			waits_here = 0;
		}
		line[n < (int)sizeof(line) - 1 ? n : (int)sizeof(line) - 2] = '\n';
		write(2, line, (size_t)(n < (int)sizeof(line) - 1 ? n + 1 : (int)sizeof(line) - 1));
		memset(stats, 0, sizeof(stats));
		stats_since = now;
	}
}

static bool
stats_wanted(void)
{
	if (stats_on < 0) {
		const char *v = getenv("TVPI_DRM_STATS");

		mach_timebase_info(&stats_base);
		stats_on = v == NULL || strcmp(v, "0") != 0;
	}
	return stats_on;
}

int
drmIoctl(int fd, unsigned long request, void *arg)
{
	const uint64_t began = stats_wanted() ? mach_absolute_time() : 0;
	const unsigned nr = (unsigned)(request & 0xff);
	uint64_t seen = 0;

	if (nr == (DRM_IOCTL_V3D_WAIT_BO & 0xff) && done_page != NULL) {
		const struct drm_v3d_wait_bo *wait = arg;

		seen = wait->handle < HANDLES ? __atomic_load_n(&last_job[wait->handle], __ATOMIC_RELAXED) : JOB_UNKNOWN;
		if (seen != JOB_UNKNOWN && (seen <= done_now() || wait->timeout_ns == 0)) {
			waits_here++;
			if (seen <= done_now()) {
				return 0;
			}
			errno = ETIME;
			return -1;
		}
	}

	int error = request == DRM_IOCTL_GEM_OPEN ? open_by_name(arg) : call(nr, arg, IOCPARM_LEN(request));

	if (error == 0 && done_page != NULL) {
		if (nr == (DRM_IOCTL_V3D_SUBMIT_CL & 0xff)) {
			const struct drm_v3d_submit_cl *submit = arg;
			const uint32_t *handles = (const uint32_t *)(uintptr_t)submit->bo_handles;
			const uint64_t job = job_of(submit->pad);

			for (uint32_t i = 0; i < submit->bo_handle_count; i++) {
				job_names(handles[i], job);
			}
		} else if (nr == (DRM_IOCTL_V3D_SUBMIT_TFU & 0xff)) {
			const struct drm_v3d_submit_tfu *submit = arg;
			const uint64_t job = IOCPARM_LEN(request) >= sizeof(*submit) ? job_of(submit->v71.pad) : JOB_UNKNOWN;

			for (unsigned i = 0; i < 4; i++) {
				job_names(submit->bo_handles[i], job);
			}
		} else if (nr == (DRM_IOCTL_V3D_WAIT_BO & 0xff) && seen == JOB_UNKNOWN) {
			const struct drm_v3d_wait_bo *wait = arg;

			/* (idle now, unless another job named it meanwhile) */
			if (wait->handle < HANDLES) {
				(void)__atomic_compare_exchange_n(&last_job[wait->handle], &seen, 0, false, __ATOMIC_RELAXED,
				    __ATOMIC_RELAXED);
			}
		}
	}

	if (began != 0) {
		stats_add((unsigned)(request & 0xff), began);
	}
	(void)fd;
	if (error != 0) {
		errno = error;
		return -1;
	}
	return 0;
}

void *
tvpi_drm_map(int fd, uint32_t handle, size_t size)
{
	mach_vm_address_t address = 0;
	mach_vm_size_t mapped = 0;
	const uint64_t began = stats_wanted() ? mach_absolute_time() : 0;

	(void)fd;
	if (IOConnectMapMemory64(connection, handle, mach_task_self(), &address, &mapped, kIOMapAnywhere) != 0 || mapped < size) {
		return NULL;
	}
	if (began != 0) {
		stats_add(256, began);
	}
	return (void *)(uintptr_t)address;
}

void
tvpi_drm_unmap(int fd, uint32_t handle, void *address)
{
	(void)fd;
	(void)IOConnectUnmapMemory64(connection, handle, mach_task_self(), (mach_vm_address_t)(uintptr_t)address);
}

int
drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
	(void)fd;
	(void)handle;
	(void)flags;
	(void)prime_fd;
	errno = ENOSYS;
	return -1;
}

int
drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
	(void)fd;
	(void)prime_fd;
	(void)handle;
	errno = ENOSYS;
	return -1;
}

int
drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
	struct drm_syncobj_create create = { .flags = flags };
	int result = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &create);

	if (result == 0) {
		*handle = create.handle;
	}
	return result;
}

int
drmSyncobjDestroy(int fd, uint32_t handle)
{
	struct drm_syncobj_destroy destroy = { .handle = handle };

	return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &destroy);
}

/*
 * As libdrm's: 0, or -errno (-ETIME: not all of them done in that time). The timeout is a CLOCK_MONOTONIC time, as
 * Linux has it; the kernel driver here is told how long from now.
 */
int
drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
	struct timespec now;
	struct drm_syncobj_wait wait = {
		.handles = (uintptr_t)handles,
		.count_handles = count,
		.flags = flags,
	};

	clock_gettime(CLOCK_MONOTONIC, &now);
	wait.timeout_nsec = timeout_nsec - ((int64_t)now.tv_sec * 1000000000 + now.tv_nsec);
	if (wait.timeout_nsec < 0) {
		wait.timeout_nsec = 0;
	}

	if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &wait) != 0) {
		return -errno;
	}
	if (first_signaled != NULL) {
		*first_signaled = wait.first_signaled;
	}
	return 0;
}

/*
 * A "sync file": on Linux a descriptor that stands for a job, to wait for or to pass on. Here a descriptor of
 * /dev/null, with the job it stands for remembered by its number. A descriptor nobody remembers stands for no job.
 */
static struct {
	int fd;
	uint64_t job;
} *files;
static unsigned file_count;

int
drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file)
{
	struct tvpi_v3d_sync sync = { .handle = handle };
	int error = call(TVPI_V3D_SYNC_GET, &sync, sizeof(sync));
	unsigned i;

	(void)fd;
	if (error != 0) {
		errno = error;
		return -1;
	}
	/* (a number of its own for the "file"; a copy of the one there is, which costs no look at a path) */
	int file = fcntl(connection_fd, F_DUPFD_CLOEXEC, 3);
	if (file < 0) {
		return -1;
	}
	pthread_mutex_lock(&lock);
	for (i = 0; i < file_count && files[i].fd != file; i++) {
	}
	if (i == file_count) {
		void *more = realloc(files, (file_count + 1) * sizeof(*files));
		if (more == NULL) {
			pthread_mutex_unlock(&lock);
			close(file);
			errno = ENOMEM;
			return -1;
		}
		files = more;
		file_count++;
	}
	files[i].fd = file;
	files[i].job = sync.job;
	pthread_mutex_unlock(&lock);
	*sync_file = file;
	return 0;
}

int
drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file)
{
	struct tvpi_v3d_sync sync = { .handle = handle };
	int error;

	(void)fd;
	pthread_mutex_lock(&lock);
	for (unsigned i = 0; i < file_count; i++) {
		if (files[i].fd == sync_file) {
			sync.job = files[i].job;
		}
	}
	pthread_mutex_unlock(&lock);
	error = call(TVPI_V3D_SYNC_SET, &sync, sizeof(sync));
	if (error != 0) {
		errno = error;
		return -1;
	}
	return 0;
}
