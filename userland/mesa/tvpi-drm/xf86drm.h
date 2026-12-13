/*
 * What Mesa's v3d driver takes from libdrm's xf86drm.h, on a system without Linux's DRM: the declarations here and
 * the functions of tvpi_drm.c, which carry the requests to the kernel's GPU driver (the service MiniV3D,
 * iokit/Kernel/MiniV3D.cpp) as calls of its user client. scripts/build-mesa.sh puts both into Mesa's tree
 * (src/tvpi-drm), where they are the "libdrm" v3d is built against. The request numbers and their structures are
 * Linux's (Mesa's include/drm-uapi). After HakiOS's stand-in for freedreno (hakios-drm).
 */
#ifndef TVPI_XF86DRM_H
#define TVPI_XF86DRM_H

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "drm-uapi/drm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRM_NODE_PRIMARY        0
#define DRM_NODE_RENDER         2
#define DRM_CLOEXEC             O_CLOEXEC
#define DRM_RDWR                O_RDWR

/* The one GPU: a descriptor that stands for the connection to the kernel's driver (name: "v3d"); -1: no GPU. */
int drmOpenWithType(const char *name, const char *busid, int type);
int drmIoctl(int fd, unsigned long request, void *arg);

/* A buffer's memory in this process (what Linux gives by mmap() of the device at the offset DRM_IOCTL_V3D_MMAP_BO tells). */
void *tvpi_drm_map(int fd, uint32_t handle, size_t size);
void tvpi_drm_unmap(int fd, uint32_t handle, void *address);

/*
 * An IOSurface's pixels as a buffer of the GPU's (the kernel driver's selector 0xe2): the same memory, for the GPU to
 * draw into what the display shows. tvpi_drm_surface() asks, and gives the buffer's handle and how the pixels lie in
 * it; Mesa then takes the buffer as Linux's are taken by name (DRM_IOCTL_GEM_OPEN, the name being the surface's ID),
 * which gives it the same handle. tvpi_drm_surface_done(): that did not happen, the handle is closed.
 */
struct tvpi_drm_surface {
	uint32_t surface;       /* the IOSurface's ID; the rest is the answer */
	uint32_t handle;
	uint32_t offset;        /* the buffer's address for the V3D */
	uint32_t size;          /* its bytes */
	uint32_t first;         /* where the first pixel is in it */
	uint32_t width, height, stride, format;
};
int tvpi_drm_surface(int fd, struct tvpi_drm_surface *surface);
void tvpi_drm_surface_done(int fd, uint32_t surface);

/* Buffers as file descriptors: there are none here. */
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);

/*
 * Syncobjs are the kernel driver's: each holds the job that last named it as its out_sync, and waiting for one waits
 * for that job. A "sync file" is a descriptor here too, with the job it stands for kept in this process.
 */
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle);
int drmSyncobjDestroy(int fd, uint32_t handle);
int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled);
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file);
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file);

#ifdef __cplusplus
}
#endif
#endif
