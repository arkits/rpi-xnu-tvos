/*
 * libdrm's libsync.h, of which v3d uses sync_accumulate(): one sync file that stands for two. A sync file here
 * stands for one job (xf86drm.h), and the jobs of one connection end in the order they were sent: the later
 * descriptor is kept.
 */
#ifndef TVPI_LIBSYNC_H
#define TVPI_LIBSYNC_H

#include <fcntl.h>
#include <unistd.h>

static inline int
sync_accumulate(const char *name, int *fd1, int fd2)
{
	int copy = fcntl(fd2, F_DUPFD_CLOEXEC, 3);

	(void)name;
	if (copy < 0) {
		return -1;
	}
	if (*fd1 >= 0) {
		close(*fd1);
	}
	*fd1 = copy;
	return 0;
}

#endif
