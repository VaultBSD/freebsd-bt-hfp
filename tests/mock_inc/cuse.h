/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Host mock header for non-FreeBSD CI unit tests.
 */

#ifndef _MOCK_CUSE_H_
#define _MOCK_CUSE_H_

#include <sys/types.h>

#define CUSE_ERR_NONE		0
#define CUSE_ERR_BUSY		-1
#define CUSE_ERR_WOULDBLOCK	-2
#define CUSE_ERR_INVALID	-3
#define CUSE_ERR_NO_MEMORY	-4
#define CUSE_ERR_FAULT		-5
#define CUSE_ERR_SIGNAL		-6
#define CUSE_ERR_OTHER		-7
#define CUSE_ERR_NOT_LOADED	-8
#define CUSE_ERR_NO_DEVICE	-9

#define CUSE_POLL_NONE		0
#define CUSE_POLL_READ		1
#define CUSE_POLL_WRITE		2
#define CUSE_POLL_ERROR		4

#define CUSE_FFLAG_NONE		0
#define CUSE_FFLAG_READ		1
#define CUSE_FFLAG_WRITE	2
#define CUSE_FFLAG_NONBLOCK	4

struct cuse_dev;

typedef int (cuse_open_t)(struct cuse_dev *, int fflags);
typedef int (cuse_close_t)(struct cuse_dev *, int fflags);
typedef int (cuse_read_t)(struct cuse_dev *, int fflags, void *user_ptr, int len);
typedef int (cuse_write_t)(struct cuse_dev *, int fflags, const void *user_ptr, int len);
typedef int (cuse_ioctl_t)(struct cuse_dev *, int fflags, unsigned long cmd, void *user_data);
typedef int (cuse_poll_t)(struct cuse_dev *, int fflags, int events);

struct cuse_methods {
	cuse_open_t	*cm_open;
	cuse_close_t	*cm_close;
	cuse_read_t	*cm_read;
	cuse_write_t	*cm_write;
	cuse_ioctl_t	*cm_ioctl;
	cuse_poll_t	*cm_poll;
};

int		 cuse_init(void);
int		 cuse_uninit(void);
struct cuse_dev	*cuse_dev_create(const struct cuse_methods *, void *, void *,
		    uid_t, gid_t, int, const char *, ...);
void		 cuse_dev_destroy(struct cuse_dev *);
void		*cuse_dev_get_priv0(struct cuse_dev *);
int		 cuse_wait_and_process(void);
void		 cuse_dev_set_per_file_handle(struct cuse_dev *, void *);
void		*cuse_dev_get_per_file_handle(struct cuse_dev *);
int		 cuse_copy_out(const void *src, void *user_dst, int len);
int		 cuse_copy_in(const void *user_src, void *dst, int len);
int		 cuse_got_peer_signal(void);
void		 cuse_poll_wakeup(void);

#endif /* !_MOCK_CUSE_H_ */
