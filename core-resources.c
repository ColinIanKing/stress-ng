/*
 * Copyright (C) 2022-2026 Colin Ian King.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 *
 */
#include "stress-ng.h"
#include "core-builtin.h"
#include "core-madvise.h"
#include "core-mincore.h"
#include "core-pthread.h"
#include "core-resources.h"
#include "core-sort.h"

#if defined(HAVE_POLL_H)
#include <poll.h>
#endif

#define RESOURCE_CMD_INIT	(0x01)
#define RESOURCE_CMD_ALLOC	(0x02)
#define RESOURCE_CMD_ACCESS	(0x04)
#define RESOURCE_CMD_FREE	(0x08)
#define RESOURCE_CMD_ABORT_MASK	(RESOURCE_CMD_ALLOC | RESOURCE_CMD_ACCESS)

typedef void (*resource_func_t)(stress_resource_t *resource, const stress_resource_info_t *info, const int cmd);

typedef struct resource_funcs {
	const size_t max;		/* max number of allocations */
	const resource_func_t func;	/* resource handling function */
} resource_funcs_t;

/*
 *  resources_f_getfl()
 * 	get a fd's flags, only when the fd is valid
 */
static inline void resources_f_getfl(int fd)
{
#if defined(F_GETFL)
	if (LIKELY(fd >= 0))
		VOID_RET(int, fcntl(fd, F_GETFL, 0));
#else
	(void)fd;
#endif
}

/*
 *  resources_poll()
 *	zero timeout poll system call on a fd
 */
#if defined(HAVE_POLL_H) &&     \
    defined(HAVE_POLL)
static void resources_poll(int fd)
{
	if (LIKELY(fd >= 0)) {
		struct pollfd pfd;

		pfd.fd = fd;
		pfd.events = POLLIN | POLLOUT;
		pfd.revents = 0;

		errno = 0;
		VOID_RET(int, poll(&pfd, (nfds_t)1, 0));
	}
}
#else
static inline void resources_poll(int fd)
{
	(void)fd;
}
#endif

/*
 *  resources_close()
 *	close a fd, only when the fd is valid
 */
static inline void resources_close(int fd)
{
	if (LIKELY(fd >= 0))
		(void)close(fd);
}

/*
 *  resources_low_mem()
 * 	return true if resources are too low to allocate resources
 */
static bool resources_low_mem(const stress_resource_info_t *info)
{
	stress_memory_info_t mem_info;

	stress_memory_info_get(&mem_info);
	return ((mem_info.freemem > 0) && (mem_info.freemem < info->min_mem_free));
}

static void resources_m_malloc(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->m_malloc = NULL;
		r->m_malloc_size = 0;
		break;
	case RESOURCE_CMD_ALLOC:
		if (LIKELY((stress_mwc8() & 0xf) != 0))
			break;
		if (resources_low_mem(info))
			break;
		r->m_malloc = calloc(1, info->page_size);
		r->m_malloc_size = info->page_size;
		break;
	case RESOURCE_CMD_ACCESS:
		if (LIKELY(r->m_malloc != NULL))
			(void)shim_memset(r->m_malloc, stress_mwc8(), r->m_malloc_size);
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->m_malloc != NULL))
			free(r->m_malloc);
		r->m_malloc = NULL;
		r->m_malloc_size = 0;
		break;
	default:
		break;
	}
}

static void resources_m_mmap(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->m_mmap = MAP_FAILED;
		r->m_mmap_size = 0;
		break;
	case RESOURCE_CMD_ALLOC:
		if (LIKELY((stress_mwc8() & 0xf) != 0))
			break;
		if (resources_low_mem(info))
			break;
		r->m_mmap_size = info->page_size * 2;
		r->m_mmap = stress_mmap_populate(NULL, r->m_mmap_size,
				PROT_READ | PROT_WRITE,
				MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
		if (UNLIKELY(r->m_mmap == MAP_FAILED))
			break;
		stress_memory_anon_name_set(r->m_mmap, r->m_mmap_size, "resources-mmap");
		(void)stress_madvise_randomize(r->m_mmap, r->m_mmap_size);
		(void)stress_mincore_touch_pages_interruptible(r->m_mmap, r->m_mmap_size);
		(void)stress_madvise_mergeable(r->m_mmap, r->m_mmap_size);
		break;
	case RESOURCE_CMD_ACCESS:
		if (UNLIKELY(r->m_mmap == MAP_FAILED))
			break;
		(void)shim_memset(r->m_mmap, stress_mwc8(), r->m_mmap_size);
		if (LIKELY(r->m_mmap_size > info->page_size)) {
			/* remove last page of mapping */
			const size_t residual_size = r->m_mmap_size - info->page_size;
			const uintptr_t last_page_addr = (uintptr_t)r->m_mmap + residual_size;

			(void)munmap((void *)last_page_addr, info->page_size);
			r->m_mmap_size -= info->page_size;
		}
		break;
	case RESOURCE_CMD_FREE:
		if (UNLIKELY(r->m_mmap != MAP_FAILED))
			(void)munmap(r->m_mmap, r->m_mmap_size);
		r->m_mmap = MAP_FAILED;
		r->m_mmap_size = 0;
		break;
	default:
		break;
	}
}

static void resources_pipe(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	int ret;

	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_pipe[0] = -1;
		r->fd_pipe[1] = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		ret = pipe(r->fd_pipe);

		if (LIKELY(ret == 0)) {
#if defined(F_SETPIPE_SZ)
			if (resources_low_mem(info))
				break;
			(void)fcntl(r->fd_pipe[0], F_SETPIPE_SZ, info->pipe_size);
			(void)fcntl(r->fd_pipe[1], F_SETPIPE_SZ, info->pipe_size);
#if defined(F_SETFL) &&	\
    defined(O_NONBLOCK)
#if defined(F_GETPIPE_SZ)
			{
				ssize_t pipe_size = (size_t)fcntl(r->fd_pipe[1], F_GETPIPE_SZ);

				if (UNLIKELY(pipe_size < 0))
					pipe_size = (ssize_t)info->args->page_size;
#else
				pipe_size = (ssize_t)info->args->page_size;
#endif
				if (UNLIKELY(pipe_size > (ssize_t)info->pipe_size))
					pipe_size = (ssize_t)info->pipe_size;

				if ((info->pipe_buffer != MAP_FAILED) &&
				    (fcntl(r->fd_pipe[1], F_SETFL, O_NONBLOCK) == 0))
					VOID_RET(ssize_t, write(r->fd_pipe[1], info->pipe_buffer, (size_t)pipe_size));
			}
#endif
#endif
		}
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_pipe[0]);
		resources_poll(r->fd_pipe[0]);
		resources_f_getfl(r->fd_pipe[1]);
		resources_poll(r->fd_pipe[1]);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_pipe[0]);
		resources_close(r->fd_pipe[1]);
		r->fd_pipe[0] = -1;
		r->fd_pipe[1] = -1;
		break;
	default:
		break;
	}
}

static void resources_fd_file(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_file = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->fd_file= open("/dev/null", O_RDONLY);
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_file);
		resources_poll(r->fd_file);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_file);
		r->fd_file = -1;
		break;
	default:
		break;
	}
}

static void resources_fd_sock(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	static const int domains[] = {
		AF_INET,
#if defined(AF_INET6)
		AF_INET6,
#endif
	};
	static const int types[] = {
		SOCK_STREAM,
		SOCK_DGRAM
	};
	int domain;
	int type;
	size_t idx;

	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_sock = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		idx = stress_mwc32modn((uint32_t)SIZEOF_ARRAY(domains));
		domain = domains[idx];
		idx = stress_mwc32modn((uint32_t)SIZEOF_ARRAY(types));
		type = types[idx];
		r->fd_sock = socket(domain, type, 0);
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_sock);
		resources_poll(r->fd_sock);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_sock);
		r->fd_sock = -1;
		break;
	default:
		break;
	}
}

static void resources_fd_socketpair(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_socketpair[0] = -1;
		r->fd_socketpair[1] = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		if (UNLIKELY(socketpair(AF_UNIX, SOCK_STREAM, 0, r->fd_socketpair) < 0)) {
			r->fd_socketpair[0] = -1;
			r->fd_socketpair[1] = -1;
		}
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_socketpair[0]);
		resources_poll(r->fd_socketpair[0]);
		resources_f_getfl(r->fd_socketpair[1]);
		resources_poll(r->fd_socketpair[1]);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_socketpair[0]);
		resources_close(r->fd_socketpair[1]);
		r->fd_socketpair[0] = -1;
		r->fd_socketpair[1] = -1;
		break;
	default:
		break;
	}
}

#if defined(HAVE_EVENTFD)
static void resources_fd_ev(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_ev = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->fd_ev = eventfd(0, 0);
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_ev);
		resources_poll(r->fd_ev);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_ev);
		r->fd_ev = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_MEMFD_CREATE)
#if !defined(MFD_NOEXEC_SEAL)
#define MFD_NOEXEC_SEAL		(0x0008U)
#endif
static void resources_memfd(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	char name[64];
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_memfd = -1;
		r->ptr_memfd = MAP_FAILED;
		r->ptr_memfd_size = 0;
		break;
	case RESOURCE_CMD_ALLOC:
		(void)snprintf(name, sizeof(name), "memfd-%" PRIdMAX "-%p",
			(intmax_t)info->pid, r);
		if (resources_low_mem(info))
			break;
		/* Try with MFD_NOEXEC_SEAL */
		r->fd_memfd = shim_memfd_create(name, MFD_NOEXEC_SEAL);
		/* ..and if failed, retry with no flags */
		if (r->fd_memfd < 0)
			r->fd_memfd = shim_memfd_create(name, 0);
		/* .. failed, give up! */
		if (UNLIKELY(r->fd_memfd < 0))
			break;
		if (UNLIKELY(ftruncate(r->fd_memfd, (off_t)info->page_size) != 0))
			break;
		r->ptr_memfd = stress_mmap_populate(NULL, info->page_size,
					PROT_READ | PROT_WRITE, MAP_SHARED,
					r->fd_memfd, 0);
		if (UNLIKELY(r->ptr_memfd == MAP_FAILED))
			break;
		r->ptr_memfd_size = info->page_size;
		stress_memory_anon_name_set(r->ptr_memfd, r->ptr_memfd_size, "resources-memfd");
		(void)stress_madvise_mergeable(r->ptr_memfd, r->ptr_memfd_size);
		shim_fallocate(r->fd_memfd, 0, 0, (off_t)r->ptr_memfd_size);
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_memfd);
		resources_poll(r->fd_memfd);
		if (LIKELY((r->ptr_memfd != MAP_FAILED) && (r->ptr_memfd_size > 0)))
			(void)shim_memset(r->ptr_memfd, stress_mwc8(), r->ptr_memfd_size);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_memfd);
		if (LIKELY((r->ptr_memfd != MAP_FAILED) && (r->ptr_memfd_size > 0)))
			(void)stress_munmap_force(r->ptr_memfd, r->ptr_memfd_size);
		r->ptr_memfd = MAP_FAILED;
		r->ptr_memfd_size = 0;
		break;
	default:
		break;
	}
}
#endif

#if defined(__NR_memfd_secret)
static void resources_memfd_secret(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_memfd_secret = -1;
		r->ptr_memfd_secret = MAP_FAILED;
		r->ptr_memfd_secret_size = 0;
		break;
	case RESOURCE_CMD_ALLOC:
		if (resources_low_mem(info))
			break;
		r->fd_memfd_secret = shim_memfd_secret(0);
		if (UNLIKELY(r->fd_memfd_secret < 0))
			break;
		if (UNLIKELY(ftruncate(r->fd_memfd_secret, (off_t)info->page_size) != 0))
			break;
		r->ptr_memfd_secret = mmap(NULL, info->page_size,
					PROT_READ | PROT_WRITE, MAP_SHARED,
					r->fd_memfd_secret, 0);
		if (UNLIKELY(r->ptr_memfd_secret == MAP_FAILED))
			break;
		r->ptr_memfd_secret_size = info->page_size;
		stress_memory_anon_name_set(r->ptr_memfd_secret, r->ptr_memfd_secret_size, "resources-memfd-secret");
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_memfd_secret);
		resources_poll(r->fd_memfd_secret);
		(void)stress_madvise_mergeable(r->ptr_memfd_secret, r->ptr_memfd_secret_size);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_memfd_secret);
		if (LIKELY((r->ptr_memfd_secret != MAP_FAILED) && (r->ptr_memfd_secret_size > 0)))
			(void)stress_munmap_force(r->ptr_memfd_secret, r->ptr_memfd_secret_size);
		r->fd_memfd_secret = -1;
		r->ptr_memfd_secret = MAP_FAILED;
		r->ptr_memfd_secret_size = 0;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_USERFAULTFD)
static void resources_uf(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_uf = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->fd_uf = shim_userfaultfd(0);
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_uf);
		resources_poll(r->fd_uf);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_uf);
		r->fd_uf = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(O_TMPFILE)
static void resources_fd_tmp(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->fd_tmp = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->fd_tmp = open("/tmp", O_TMPFILE | O_RDWR,
				      S_IRUSR | S_IWUSR);
		if (UNLIKELY(r->fd_tmp < 0))
			break;
		(void)shim_fallocate(r->fd_tmp, 0, 0, (off_t)info->page_size);
#if defined(F_GETLK) &&		\
    defined(F_SETLK) &&		\
    defined(F_SETLKW) &&	\
    defined(F_WRLCK) &&		\
    defined(F_UNLCK)
		{
			struct flock f;

			f.l_type = F_WRLCK;
			f.l_whence = SEEK_SET;
			f.l_start = 0;
			f.l_len = (off_t)info->page_size;
			f.l_pid = info->pid;
			(void)fcntl(r->fd_tmp, F_SETLK, &f);
		}
#endif
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->fd_tmp);
		resources_poll(r->fd_tmp);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->fd_tmp);
		r->fd_tmp = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_LIB_PTHREAD)
static void *stress_resources_pthread_func(void *ctxt)
{
        (void)ctxt;
        (void)sleep(10);

        return &g_nowt;
}

static void resources_pthread(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->pthread_ret = -1;
		(void)shim_memset(&r->pthread, 0, sizeof(r->pthread));
		break;
	case RESOURCE_CMD_ALLOC:
		if (resources_low_mem(info))
			break;
		r->pthread_ret = pthread_create(&r->pthread, NULL,
					stress_resources_pthread_func, NULL);
		break;
	case RESOURCE_CMD_ACCESS:
		if (LIKELY(r->pthread_ret == 0))
			 (void)pthread_kill(r->pthread, 0);
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->pthread_ret == 0)) {
			(void)pthread_cancel(r->pthread);
			(void)pthread_join(r->pthread, NULL);
		}
		r->pthread_ret = -1;
		(void)shim_memset(&r->pthread, 0, sizeof(r->pthread));
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_LIB_PTHREAD) &&	\
    defined(HAVE_PTHREAD_MUTEX_T) &&	\
    defined(HAVE_PTHREAD_MUTEX_INIT) &&	\
    defined(HAVE_PTHREAD_MUTEX_DESTROY)
static void resources_mutex(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		(void)shim_memset(&r->mutex, 0, sizeof(r->mutex));
		r->mutex_ret = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->mutex_ret = pthread_mutex_init(&r->mutex, NULL);
		break;
	case RESOURCE_CMD_ACCESS:
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->mutex_ret == 0))
			(void)pthread_mutex_destroy(&r->mutex);
		(void)shim_memset(&r->mutex, 0, sizeof(r->mutex));
		r->mutex_ret = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_LIB_PTHREAD) &&	\
    defined(HAVE_THREADS_H) &&		\
    defined(HAVE_MTX_T) &&		\
    defined(HAVE_MTX_DESTROY) &&	\
    defined(HAVE_MTX_INIT)
static void resources_mtx(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		(void)shim_memset(&r->mtx, 0, sizeof(r->mtx));
		r->mtx_ret = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->mtx_ret = mtx_init(&r->mtx, mtx_plain);
		break;
	case RESOURCE_CMD_ACCESS:
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->mtx_ret == 0))
			(void)mtx_destroy(&r->mtx);
		(void)shim_memset(&r->mtx, 0, sizeof(r->mtx));
		r->mtx_ret = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_LIB_RT) &&		\
    defined(HAVE_TIMER_T) &&		\
    defined(HAVE_TIMER_CREATE) &&	\
    defined(HAVE_TIMER_DELETE) &&	\
    defined(SIGRTMIN)
static void resources_timer(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	struct sigevent sevp;
	sigset_t mask;

	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->timer_ret = -1;
		(void)shim_memset(&r->timer_id, 0, sizeof(r->timer_id));
		break;
	case RESOURCE_CMD_ALLOC:
		(void)sigemptyset(&mask);
		(void)sigaddset(&mask, SIGRTMIN);
		if (sigprocmask(SIG_SETMASK, &mask, NULL) == -1)
			break;
		(void)shim_memset(&sevp, 0, sizeof(sevp));
		sevp.sigev_notify = SIGEV_NONE;
		sevp.sigev_signo = SIGRTMIN;
		sevp.sigev_value.sival_ptr = &r->timer_id;
		r->timer_ret = timer_create(CLOCK_REALTIME, &sevp, &r->timer_id);
		break;
	case RESOURCE_CMD_ACCESS:
		if (LIKELY(r->timer_ret == 0))
			(void)timer_getoverrun(r->timer_id);
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->timer_ret == 0))
			(void)timer_delete(r->timer_id);
		(void)sigemptyset(&mask);
		(void)sigaddset(&mask, SIGRTMIN);
		(void)sigprocmask(SIG_UNBLOCK, &mask, NULL);
		r->timer_ret = -1;
		(void)shim_memset(&r->timer_id, 0, sizeof(r->timer_id));
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_SYS_TIMERFD_H) &&	\
    defined(HAVE_TIMERFD_CREATE) &&	\
    defined(HAVE_TIMERFD_GETTIME) &&	\
    defined(HAVE_TIMERFD_SETTIME) &&	\
    defined(CLOCK_REALTIME)
static void resources_timerfd(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->timer_fd = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->timer_fd = timerfd_create(CLOCK_REALTIME, 0);
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->timer_fd);
		resources_poll(r->timer_fd);
		break;
	case RESOURCE_CMD_FREE:
		(void)resources_close(r->timer_fd);
		r->timer_fd = -1;
		break;
	}
}
#endif

#if defined(HAVE_INOTIFY)
static void resources_inotify(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->wd_inotify = -1;
		r->fd_inotify = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->fd_inotify = inotify_init();
		if (LIKELY(r->fd_inotify >= 0)) {
			r->wd_inotify = inotify_add_watch(
				r->fd_inotify, ".",
				0
#if defined(IN_ACCESS)
				| IN_ACCESS
#endif
#if defined(IN_MODIFY)
				| IN_MODIFY
#endif
#if defined(IN_ATTRIB)
				| IN_ATTRIB
#endif
#if defined(IN_CLOSE_WRITE)
				| IN_CLOSE_WRITE
#endif
#if defined(IN_OPEN)
				| IN_OPEN
#endif
#if defined(IN_MOVED_FROM)
				| IN_MOVED_FROM
#endif
#if defined(IN_MOVED_TO)
				| IN_MOVED_TO
#endif
#if defined(IN_CREATE)
				| IN_CREATE
#endif
#if defined(IN_DELETE)
				| IN_DELETE
#endif
#if defined(IN_DELETE_SELF)
				| IN_DELETE_SELF
#endif
#if defined(IN_MOVE_SELF)
				| IN_MOVE_SELF
#endif
				);
		} else {
			r->fd_inotify = -1;
			r->fd_inotify = -1;
		}
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->wd_inotify);
		resources_poll(r->wd_inotify);
		resources_f_getfl(r->fd_inotify);
		resources_poll(r->fd_inotify);
		if (r->fd_inotify != -1)
			VOID_RET(int, fcntl(r->fd_inotify, F_GETFL, 0));
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->wd_inotify != -1))
			(void)inotify_rm_watch(r->fd_inotify, r->wd_inotify);
		if (LIKELY(r->fd_inotify != -1))
			(void)resources_close(r->fd_inotify);
		r->wd_inotify = -1;
		r->fd_inotify = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_PTSNAME)
static void resources_pty(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->pty = -1;
		r->pty_mtx = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->pty = -1;
		r->pty_mtx = open("/dev/ptmx", O_RDWR);
		if (r->pty_mtx >= 0) {
			const char *ptyname = ptsname(r->pty_mtx);

			if (ptyname)
				r->pty = open(ptyname, O_RDWR);
		}
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->pty);
		resources_poll(r->pty);
		resources_f_getfl(r->pty_mtx);
		resources_poll(r->pty_mtx);
		break;
	case RESOURCE_CMD_FREE:
		(void)resources_close(r->pty_mtx);
		(void)resources_close(r->pty);
		r->pty = -1;
		r->pty_mtx = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_LIB_PTHREAD) &&	\
    defined(HAVE_SEM_POSIX)
static void resources_sem_posix(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->sem_ret = -1;
		(void)shim_memset(&r->sem, 0, sizeof(r->sem));
		break;
	case RESOURCE_CMD_ALLOC:
		r->sem_ret = sem_init(&r->sem, 1, 1);
		break;
	case RESOURCE_CMD_ACCESS:
		if (LIKELY((r->sem_ret == 0))) {
			int sval;

			(void)sem_getvalue(&r->sem, &sval);
		}
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->sem_ret == 0))
			(void)sem_destroy(&r->sem);
		r->sem_ret = -1;
		(void)shim_memset(&r->sem, 0, sizeof(r->sem));
		break;
	}
}
#endif

#if defined(HAVE_SEM_SYSV) &&	\
    defined(HAVE_KEY_T)
static void resources_sem_sysv(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	key_t sem_key;

	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->sem_id = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		/* Use even key so it won't clash with odd global sem key */
		sem_key = (key_t)stress_mwc32() & ~(key_t)1;
		r->sem_id = semget(sem_key, 1, IPC_CREAT | S_IRUSR | S_IWUSR);
		break;
	case RESOURCE_CMD_ACCESS:
		/* add sem ops */
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->sem_id != -1))
			(void)semctl(r->sem_id, 0, IPC_RMID);
		r->sem_id = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_MQ_SYSV) &&	\
    defined(HAVE_SYS_IPC_H) &&	\
    defined(HAVE_SYS_MSG_H)
static void resources_mq_sysv(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->msgq_id = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->msgq_id = msgget(IPC_PRIVATE, S_IRUSR | S_IWUSR | IPC_CREAT | IPC_EXCL);
		break;
	case RESOURCE_CMD_ACCESS:
#if defined(IPC_STAT)
		if (LIKELY(r->msgq_id != -1)) {
			struct msqid_ds buf;

			VOID_RET(int, msgctl(r->msgq_id, IPC_STAT, &buf));
		}
#endif
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->msgq_id != -1))
			(void)msgctl(r->msgq_id, IPC_RMID, NULL);
		r->msgq_id = -1;
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_LIB_RT) &&	\
    defined(HAVE_MQ_POSIX) &&	\
    defined(HAVE_MQUEUE_H)
static void resources_mq_posix(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	struct mq_attr attr;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->mq = -1;
		(void)shim_memset(r->mq_name, 0, sizeof(r->mq_name));
		break;
	case RESOURCE_CMD_ALLOC:
		(void)snprintf(r->mq_name, sizeof(r->mq_name),
			"/%s-%" PRIdMAX "-%" PRIu32 "-%p",
			info->args->name, (intmax_t)info->pid, info->args->instance, r);
		attr.mq_flags = 0;
		attr.mq_maxmsg = 1;
		attr.mq_msgsize = 32;
		attr.mq_curmsgs = 0;
		r->mq = mq_open(r->mq_name, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR, &attr);
		break;
	case RESOURCE_CMD_ACCESS:
		/* to do */
		break;
	case RESOURCE_CMD_FREE:
		if (r->mq != -1)
			(void)mq_close(r->mq);
		r->mq = -1;
		(void)shim_memset(r->mq_name, 0, sizeof(r->mq_name));
		break;
	default:
		break;
	}
}
#endif

#if defined(HAVE_PKEY_ALLOC) &&	\
    defined(HAVE_PKEY_FREE)
static void resources_pkey(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	(void)info;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->pkey = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->pkey = shim_pkey_alloc(0, 0);
		break;
	case RESOURCE_CMD_ACCESS:
		break;
	case RESOURCE_CMD_FREE:
		if (LIKELY(r->pkey != -1))
			(void)shim_pkey_free(r->pkey);
		r->pkey = -1;
		break;
	}
}
#endif

static void resources_fork(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->pid = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		if (info->do_fork) {
			pid_t pid;

			if (resources_low_mem(info))
				break;
			pid = fork();
			if (pid == 0) {
				(void)sleep(10);
				_exit(0);
			} else {
				r->pid = pid;
			}
		} else {
			r->pid = -1;
		}
		break;
	case RESOURCE_CMD_ACCESS:
		if ((info->do_fork) && (r->pid != -1))
			(void)kill(r->pid, 0);
		break;
	case RESOURCE_CMD_FREE:
		if ((info->do_fork) && (r->pid != -1))
			(void)stress_kill_pid_wait(r->pid, NULL);
		r->pid = -1;
		break;
	default:
		break;
	}
}

#if defined(HAVE_PIDFD_OPEN)
static void resources_pid_fd(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->pid_fd = -1;
		r->pid_fd_getfd = -1;
		break;
	case RESOURCE_CMD_ALLOC:
		r->pid_fd = shim_pidfd_open(info->ppid, 0);
#if defined(HAVE_PIDFD_GETFD)
		/* get parent pid stdout */
		if (LIKELY(r->pid_fd != -1))
			r->pid_fd_getfd = shim_pidfd_getfd(r->pid_fd, 1, 0);
#endif
		break;
	case RESOURCE_CMD_ACCESS:
		resources_f_getfl(r->pid_fd);
		resources_poll(r->pid_fd);
		resources_f_getfl(r->pid_fd_getfd);
		resources_poll(r->pid_fd_getfd);
		break;
	case RESOURCE_CMD_FREE:
		resources_close(r->pid_fd);
		resources_close(r->pid_fd_getfd);
		r->pid_fd = -1;
		r->pid_fd_getfd = -1;
		break;
	default:
		break;
	}
}
#endif

static void resources_negative_dentry(
	stress_resource_t *r,
	const stress_resource_info_t *info,
	const int cmd)
{
	int i;

	switch (cmd) {
	case RESOURCE_CMD_INIT:
		r->dentry_num = stress_mwc64();
		break;
	case RESOURCE_CMD_ALLOC:
		break;
	case RESOURCE_CMD_ACCESS:
		/*
		 *  access files that don't exist to fill up
		 *  the negative dentry cache, this eats up
		 *  free memory and will get dropped when memory
		 *  pressure increases.
		 */
		for (i = 0; i < 64; i++) {
			register uint64_t gray_code = (r->dentry_num >> 1) ^ r->dentry_num;

			r->dentry_num++;
			stress_fs_temp_filename_args(info->args, r->dentry_path,
				sizeof(r->dentry_path), gray_code);
			(void)access(r->dentry_path, R_OK);
		}
		break;
	case RESOURCE_CMD_FREE:
		r->dentry_num = 0;
		break;
	default:
		break;
	}
}

static const resource_funcs_t resource_funcs[] = {
	{ SIZE_MAX, resources_m_malloc },
	{ SIZE_MAX, resources_m_mmap },
	{ SIZE_MAX, resources_pipe },
	{ SIZE_MAX, resources_fd_file },
	{ SIZE_MAX, resources_fd_sock },
	{ SIZE_MAX, resources_fd_socketpair },
#if defined(HAVE_EVENTFD)
	{ SIZE_MAX, resources_fd_ev },
#endif
#if defined(HAVE_MEMFD_CREATE)
	{ SIZE_MAX, resources_memfd },
#endif
#if defined(__NR_memfd_secret)
	{ SIZE_MAX, resources_memfd_secret },
#endif
#if defined(HAVE_USERFAULTFD)
	{ SIZE_MAX, resources_uf },
#endif
#if defined(O_TMPFILE)
	{ SIZE_MAX, resources_fd_tmp },
#endif
#if defined(HAVE_LIB_PTHREAD)
	{ 1,  resources_pthread	},
#endif
#if defined(HAVE_LIB_PTHREAD) &&	\
    defined(HAVE_PTHREAD_MUTEX_T) &&	\
    defined(HAVE_PTHREAD_MUTEX_INIT) &&	\
    defined(HAVE_PTHREAD_MUTEX_DESTROY)
	{ SIZE_MAX,  resources_mutex },
#endif
#if defined(HAVE_LIB_PTHREAD) &&	\
    defined(HAVE_THREADS_H) &&		\
    defined(HAVE_MTX_T) &&		\
    defined(HAVE_MTX_DESTROY) &&	\
    defined(HAVE_MTX_INIT)
	{ SIZE_MAX, resources_mtx },
#endif
#if defined(HAVE_LIB_RT) &&		\
    defined(HAVE_TIMER_T) &&		\
    defined(HAVE_TIMER_CREATE) &&	\
    defined(HAVE_TIMER_DELETE) &&	\
    defined(SIGRTMIN)
	{ 1,  resources_timer },
#endif
#if defined(HAVE_SYS_TIMERFD_H) &&	\
    defined(HAVE_TIMERFD_CREATE) &&	\
    defined(HAVE_TIMERFD_GETTIME) &&	\
    defined(HAVE_TIMERFD_SETTIME) &&	\
    defined(CLOCK_REALTIME)
	{ 1,  resources_timerfd },
#endif
#if defined(HAVE_INOTIFY)
	{ SIZE_MAX,  resources_inotify },
#endif
#if defined(HAVE_PTSNAME)
	{ SIZE_MAX, resources_pty },
#endif
#if defined(HAVE_LIB_PTHREAD) &&	\
    defined(HAVE_SEM_POSIX)
	{ SIZE_MAX, resources_sem_posix },
#endif
#if defined(HAVE_SEM_SYSV) &&	\
    defined(HAVE_KEY_T)
	{ SIZE_MAX, resources_sem_sysv },
#endif
#if defined(HAVE_MQ_SYSV) &&	\
    defined(HAVE_SYS_IPC_H) &&	\
    defined(HAVE_SYS_MSG_H)
	{ SIZE_MAX, resources_mq_sysv },
#endif
#if defined(HAVE_LIB_RT) &&	\
    defined(HAVE_MQ_POSIX) &&	\
    defined(HAVE_MQUEUE_H)
	{ SIZE_MAX, resources_mq_posix },
#endif
#if defined(HAVE_PKEY_ALLOC) &&	\
    defined(HAVE_PKEY_FREE)
	{ SIZE_MAX, resources_pkey },
#endif
	{ 1, resources_fork },
#if defined(HAVE_PIDFD_OPEN)
	{ SIZE_MAX, resources_pid_fd },
#endif
	{ SIZE_MAX, resources_negative_dentry },
};

static inline ALWAYS_INLINE STRESS_SHUFFLE(stress_resources_order_shuffle, size_t)

static bool stress_resources_continue(void)
{
	if (stress_signal_alrm_pending())
		return false;
	return stress_continue_flag();
}

/*
 *  stress_resources_cmd()
 *	issue resource command over all the resources
 */
static void OPTIMIZE3 stress_resources_cmd(
	stress_resources_t *resources,
	const int cmd)
{
	size_t i;
	const stress_resource_info_t *info = &resources->info;
	const size_t num_resources = resources->num_resources;
	const size_t num_funcs = SIZEOF_ARRAY(resource_funcs);
	size_t order[num_funcs];

	if (UNLIKELY(num_resources == 0))
		return;

	for (i = 0; i < num_funcs; i++)
		order[i] = i;
	stress_resources_order_shuffle(order, num_funcs);

	for (i = 0; i < SIZEOF_ARRAY(resource_funcs); i++) {
		const size_t idx = order[i];
		const resource_funcs_t *rf = &resource_funcs[idx];
		const resource_func_t func = rf->func;
		size_t max = STRESS_MINIMUM(num_resources, rf->max);
		size_t j;

		for (j = 0; j < max; j++)  {
			stress_resource_t *r = &resources->resource[j];

			func(r, info, cmd);
		}
		if (!stress_resources_continue() && ((cmd & RESOURCE_CMD_ABORT_MASK) != 0))
			return;
	}
}

/*
 *  stress_resources_allocate()
 *	allocate a wide range of resources, perform num_resources
 *	resource allocations
 */
size_t stress_resources_allocate(
	stress_args_t *args,
	stress_resources_t *resources,
        const size_t num_resources,
	const size_t pipe_size,
	const size_t min_mem_free,
	const bool do_fork)
{
	stress_memory_info_t mem_info;
	stress_resource_info_t *info;
	const size_t sz = num_resources * sizeof(*resources->resource);

	if (UNLIKELY(!resources))
		return 0;

	stress_memory_info_get(&mem_info);
	if ((mem_info.freemem > 0) && (mem_info.freemem < min_mem_free))
		return 0;

	resources->resource = stress_mmap_populate(NULL, sz,
					PROT_READ | PROT_WRITE,
					MAP_ANONYMOUS | MAP_SHARED, -1, 0);
	if (UNLIKELY(resources->resource == MAP_FAILED)) {
		resources->num_resources = 0;
		resources->resource_size = 0;
		return 0;
	}

	resources->num_resources = num_resources;
	resources->resource_size = sz;

	stress_memory_ksm_merge(1);

	info = &resources->info;
	(void)shim_memset(info, 0, sizeof(*info));
	info->args = args;
	info->page_size = args->page_size;
	info->pipe_size = pipe_size;
	info->pid = getpid();
	info->ppid = getppid();
	info->do_fork = do_fork;
	/*
	 *  Don't worry about pipe buffer not allocating, this is checked for
	 *  before use and when unmapped later. It's not a must have requirement.
	 */
	info->pipe_buffer = stress_mmap_populate(NULL, info->pipe_size,
					PROT_READ | PROT_WRITE,
					MAP_ANONYMOUS | MAP_SHARED, -1, 0);
	if (info->pipe_buffer != MAP_FAILED)
		(void)memset(info->pipe_buffer, stress_mwc8() | 1, info->pipe_size);

	stress_resources_cmd(resources, RESOURCE_CMD_INIT);
	stress_resources_cmd(resources, RESOURCE_CMD_ALLOC);
	return num_resources;
}

/*
 *  stress_resources_access()
 *	access a wide range of resources
 */
void stress_resources_access(stress_resources_t *resources)
{
	if (UNLIKELY(!resources))
		return;
	stress_resources_cmd(resources, RESOURCE_CMD_ACCESS);
}

/*
 *  stress_resources_free()
 *	free a wide range of resources, perform num_resources
 *	resource frees
 */
void stress_resources_free(stress_resources_t *resources)
{
	if (UNLIKELY(!resources))
		return;
	stress_resources_cmd(resources, RESOURCE_CMD_FREE);
	if (UNLIKELY(resources->resource != MAP_FAILED)) {
		stress_resource_info_t *info = &resources->info;

		if (UNLIKELY(info->pipe_buffer != MAP_FAILED))
			(void)munmap((void *)info->pipe_buffer, info->pipe_size);
		(void)munmap((void *)resources->resource, resources->resource_size);
	}
}

