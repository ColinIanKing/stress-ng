/*
 * Copyright (C) 2013-2021 Canonical, Ltd.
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
#include "core-capabilities.h"
#include "core-pthread.h"
#include <sys/socket.h>

#if defined(__NR_userfaultfd)
#define HAVE_USERFAULTFD
#endif

#if defined(HAVE_SYS_EPOLL_H)
#include <sys/epoll.h>
#endif

#if defined(HAVE_SYS_EVENTFD_H)
#include <sys/eventfd.h>
#endif

#if defined(HAVE_SYS_FANOTIFY_H)
#include <sys/fanotify.h>
#endif

#if defined(HAVE_SYS_INOTIFY_H)
#include <sys/inotify.h>
#endif

#if defined(HAVE_LINUX_NETLINK_H)
#include <linux/netlink.h>
#endif

#if defined(HAVE_SYS_SIGNALFD_H)
#include <sys/signalfd.h>
#endif

#define MIN_CLOSE_FDS		(2)
#define MAX_CLOSE_FDS		(65536)
#define DEFAULT_CLOSE_FDS	(8)

static const stress_help_t help[] = {
	{ NULL,	"close N",	"start N workers that exercise races on close" },
	{ NULL, "close-fds",	"specify the number of file descriptors to exercise" },
	{ NULL,	"close-ops N",	"stop after N bogo close operations" },
	{ NULL,	NULL,		NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_close_fds, "close-fds", TYPE_ID_INT, MIN_CLOSE_FDS, MAX_CLOSE_FDS, NULL },
	END_OPT,
};

#if defined(HAVE_LIB_PTHREAD)

#define MAX_PTHREADS	(3)
#define SHM_NAME_LEN	(128)
#define FDS_START	(1024)
#define FDS_TO_DUP	(8)

typedef struct stress_close_pthread {
	pthread_t pthread;	/* pthread */
	stress_args_t *args;	/* stressor args */
	int *fds;		/* fds[] array */
	int close_fds;		/* number of fds in array */
	int ret;		/* pthread create return */
} stress_close_pthread_t;

static volatile int stress_close_fd;
static volatile int stress_close_dupfd;
static volatile uint64_t stress_close_max_delay_us = 1;
static sigset_t stress_close_set;

static const int domains[] = {
#if defined(AF_UNIX)
	AF_UNIX,
#endif
#if defined(AF_LOCAL)
	AF_LOCAL,
#endif
#if defined(AF_INET)
	AF_INET,
#endif
#if defined(AF_INET6)
	AF_INET6,
#endif
#if defined(AF_IPX)
	AF_IPX,
#endif
#if defined(AF_NETLINK)
	AF_NETLINK,
#endif
#if defined(AF_X25)
	AF_X25,
#endif
#if defined(AF_AX25)
	AF_AX25,
#endif
#if defined(AF_ATMPVC)
	AF_ATMPVC,
#endif
/*
#if defined(AF_APPLETALK)
	AF_APPLETALK,
#endif
*/
#if defined(AF_PACKET)
	AF_PACKET,
#endif
#if defined(AF_ALG)
	AF_ALG,
#endif
	0,
};

static const int types[] = {
#if defined(SOCK_STREAM)
	SOCK_STREAM,
#endif
#if defined(SOCK_DGRAM)
	SOCK_DGRAM,
#endif
#if defined(SOCK_SEQPACKET)
	SOCK_SEQPACKET,
#endif
#if defined(SOCK_RAW)
	SOCK_RAW,
#endif
#if defined(SOCK_RDM)
	SOCK_RDM,
#endif
	0,
};

static const int close_range_flags[] = {
#if defined(CLOSE_RANGE_UNSHARE)
	CLOSE_RANGE_UNSHARE,
#endif
#if defined(CLOSE_RANGE_CLOEXEC)
	CLOSE_RANGE_CLOEXEC,
#endif
	0
};

/*
 *  stress_close_check()
 *	perform close and check for unexpected close
 *	error failures. EINTR is a special case, retry
 *	these a couple of times. EBADF is an expected
 *	error condition because the multi-threaded
 *	closing of shared fds is being exercised.
 */
static int stress_close_check(stress_args_t *args, int fd)
{
	int ret;
	int saved_errno;
	int retry = 2;

	do {
		ret = close(fd);
		saved_errno = errno;

		if (ret == 0)
			break;

		switch (errno) {
		case EBADF:
			/*
			 *  This is expected since we're racing
			 *  on closing file descriptors, so
			 *  silently ignore these
			 */
			retry = 0;
			break;
		case EINTR:
			/*
			 *  If close() is interrupted by a signal the
			 *  state of fd is unspecified, to avoid
			 *  potential fd leaks, close again
			 */
			retry--;
			break;
		case ENOSPC:
		case EDQUOT:
			/* NFS failures, ignore reporting these */
			retry = 0;
			break;
		default:
			retry = 0;
			pr_fail("%s: close(%d) failed, errno=%d (%s)\n",
				args->name, fd, errno, strerror(errno));
			break;
		}
	} while (retry > 0);

	errno = saved_errno;
	return ret;
}

/*
 *  stress_close_func()
 *	pthread that close file descriptors
 */
static void *stress_close_func(void *arg)
{
	stress_close_pthread_t *pthread = (stress_close_pthread_t *)arg;
	stress_args_t *args = pthread->args;
#if defined(F_SETLK)
	const pid_t mypid = getpid();
#endif

	/*
	 *  Block all signals, let controlling thread
	 *  handle these
	 */
#if !defined(__APPLE__) &&	\
    !defined(__DragonFly__)
	(void)sigprocmask(SIG_BLOCK, &stress_close_set, NULL);
#endif

	stress_random_small_sleep();

	while (stress_continue(args)) {
		const uint64_t delay =
			stress_close_max_delay_us ? stress_mwc64modn(stress_close_max_delay_us) : 0;
		int i;
		int ret;
		int flag;
		int valid_fd = -1;

		for (i = 0; i < pthread->close_fds; i++) {
			pthread->fds[i] = dup2(fileno(stderr), i + FDS_START);
			if ((valid_fd == -1) && (pthread->fds[i] > FDS_START))
				valid_fd = pthread->fds[i];
		}
		for (; i < FDS_TO_DUP; i++)
			pthread->fds[i] = -1;

		(void)shim_usleep_interruptible(delay);
		if (stress_close_fd != -1)
			(void)stress_close_check(args, stress_close_fd);
		if (stress_close_dupfd != -1)
			(void)stress_close_check(args, stress_close_dupfd);

#if defined(F_SETLK)
		{
			/*
			 *  Advisory locks are lost on close
			 *  so attempt to lock the fd
			 */
			struct flock f;

			f.l_type = F_RDLCK;
			f.l_whence = SEEK_SET;
			f.l_start = 0;
			f.l_len = 1024;
			f.l_pid = mypid;

			if (valid_fd >= 0)
				VOID_RET(int, fcntl(valid_fd, F_SETLK, &f));
		}
#endif

#if defined(F_GETFL)
		{
			const int fd_rnd = (int)stress_mwc32() + 64;

			/*
			 *  close random unused fd to force EBADF
			 */
			if (fcntl((int)fd_rnd, F_GETFL) == -1)
				(void)close(fd_rnd);
		}
#else
		UNEXPECTED
#endif
		/*
		 *  close a valid fd
		 */
		if (valid_fd >= 0)
			(void)stress_close_check(args, valid_fd);

#if defined(CLOSE_RANGE_EXCEPT)
		VOID_RET(int, shim_close_range(0, FDS_START - 1, CLOSE_RANGE_EXCEPT));
#endif
#if defined(CLOSE_RANGE_CLOEXEC_ONLY)
		VOID_RET(int, shim_close_range(FDS_START, FDS_START + FDS_TO_DUP, CLOSE_RANGE_CLOEXEC_ONLY));
#endif
		/*
		 *  close a range of fds (valid_fd has alwready been closed
		 *  so this checks that a single fd close failure doesn't
		 *  make close_range bail out early)
		 */
		flag = close_range_flags[stress_mwc8modn(SIZEOF_ARRAY(close_range_flags))];
		ret = shim_close_range(FDS_START, FDS_START + FDS_TO_DUP, flag);
		if (ret < 0) {
			/* failed for some reason, redo close to ensure all fds are closed */
			for (i = 0; i < FDS_TO_DUP; i++)
				(void)stress_close_check(args, pthread->fds[i]);
		}
		/*
		 *  close an invalid range of fds
		 */
		VOID_RET(int, shim_close_range(FDS_START + FDS_TO_DUP, FDS_START, 0));

		/*
		 *  close with invalid fds and flags
		 */
		VOID_RET(int, shim_close_range(FDS_START + FDS_TO_DUP, FDS_START, ~0U));

		/*
		 *  close a previously valid fd than has now been closed
		 */
		if (valid_fd >= 0)
			VOID_RET(int, close(valid_fd));
	}

	return &g_nowt;
}

/*
 *  stress_close()
 *	stress by closing file descriptors
 */
static int stress_close(stress_args_t *args)
{
	stress_close_pthread_t pthreads[MAX_PTHREADS];
	int close_fds = DEFAULT_CLOSE_FDS;
	int rc = EXIT_NO_RESOURCE;
	int ret;
	const int bad_fd = stress_fs_bad_fd_get();
	size_t i;
	const uid_t uid = getuid();
	const gid_t gid = getgid();
	const bool not_root = !stress_capabilities_check(SHIM_CAP_IS_ROOT);
	bool close_failure = false;
	double max_duration = 0.0;
	double duration = 0.0;
	double count = 0.0;
	double rate;
#if defined(HAVE_FACCESSAT)
	int file_fd = -1;
	char filename[PATH_MAX];
#endif
#if defined(HAVE_LIB_RT)
	char shm_name[SHM_NAME_LEN];
#endif

#if defined(HAVE_LIB_RT)
	(void)snprintf(shm_name, SHM_NAME_LEN,
		"stress-ng-%d-%" PRIx32, (int)getpid(), stress_mwc32());
#endif

	if (!stress_setting_get("close-fds", &close_fds)) {
		if (g_opt_flags & OPT_FLAGS_MINIMIZE)
			close_fds = MIN_CLOSE_FDS;
		if (g_opt_flags & OPT_FLAGS_MAXIMIZE)
			close_fds = MAX_CLOSE_FDS;
	}

	(void)sigfillset(&stress_close_set);

	stress_close_fd = -1;
	stress_close_dupfd = -1;

	for (i = 0; i < MAX_PTHREADS; i++) {
		pthreads[i].ret = -1;
		pthreads[i].close_fds = close_fds;
		pthreads[i].args = args;
		pthreads[i].fds = NULL;
	}

	/* alloc fds per pthread */
	for (i = 0; i < MAX_PTHREADS; i++) {
		pthreads[i].fds = calloc((size_t)close_fds, sizeof(*pthreads[i].fds));
		if (!pthreads[i].fds) {
			pr_inf_skip("%s: failed to allocate %d file descriptors, skipping stressor\n",
				args->name, close_fds);
			goto tidy_fds_free;
		}
	}

	/* create pthreads */
	for (i = 0; i < MAX_PTHREADS; i++) {
		pthreads[i].ret = pthread_create(&pthreads[i].pthread, NULL, stress_close_func, &pthreads[i]);
		if (pthreads[i].ret) {
			pr_inf("%s: failed to create a pthread, error=%d (%s)\n",
				args->name, pthreads[i].ret, strerror(pthreads[i].ret));
			goto tidy_threads;
		}
	}

#if defined(HAVE_FACCESSAT)
	{
		ret = stress_fs_temp_dir_make_args(args);
		if (ret < 0) {
			rc = stress_exit_status(-ret);
			goto tidy_threads;
		}
		(void)stress_fs_temp_filename_args(args, filename, sizeof(filename), stress_mwc32());
		file_fd = open(filename, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
		if (file_fd < 0) {
			pr_err("%s: cannot open '%s'\n", args->name, filename);
			rc = stress_exit_status(errno);
			goto tidy_dir;
		}
		(void)shim_unlink(filename);
	}
#else
	UNEXPECTED
#endif
	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	do {
		size_t domain;
		size_t type;
		int pipefds[2];
		struct stat statbuf;
		double t1;
		double t2;
		double dt;

		stress_close_fd = -1;
		t1 = stress_time_now();

		switch (stress_mwc8() & 0x0f) {
		case 0:
			domain = stress_mwc8modn((uint8_t)SIZEOF_ARRAY(domains));
			type = stress_mwc8modn((uint8_t)SIZEOF_ARRAY(types));
			stress_close_fd = socket(domains[domain], types[type], 0);
			break;
		case 1:
			stress_close_fd = open("/dev/zero", O_RDONLY);
			break;
#if defined(O_TMPFILE)
		case 2:
			stress_close_fd = open("/tmp", O_TMPFILE | O_RDWR,
					S_IRUSR | S_IWUSR);
			break;
#endif
#if defined(HAVE_SYS_EPOLL_H)
		case 3:
			stress_close_fd = epoll_create(1);
			break;
#endif
#if defined(HAVE_SYS_EVENTFD_H) &&	\
    defined(HAVE_EVENTFD) &&		\
    NEED_GLIBC(2,8,0)
		case 4:
			stress_close_fd = eventfd(0, 0);
			break;
#endif
#if defined(HAVE_SYS_FANOTIFY_H) &&	\
    defined(HAVE_FANOTIFY)
		case 5:
			stress_close_fd = fanotify_init(0, 0);
			break;
#endif
#if defined(HAVE_INOTIFY) &&		\
    defined(HAVE_SYS_INOTIFY_H)
		case 6:
			stress_close_fd = inotify_init();
			break;
#endif
		case 7:
			if (LIKELY(pipe(pipefds) == 0)) {
				stress_close_fd = pipefds[0];
				pipefds[0] = -1;
				(void)close(pipefds[1]);
			}
			break;
#if defined(HAVE_SYS_SIGNALFD_H) &&     \
    NEED_GLIBC(2,8,0) &&                \
    defined(HAVE_SIGQUEUE) &&		\
    defined(SIGRTMIN)
		case 8:
			{
				sigset_t mask;

				(void)sigemptyset(&mask);
				(void)sigaddset(&mask, SIGRTMIN);
				stress_close_fd = signalfd(-1, &mask, 0);
			}
			break;
#endif
#if defined(HAVE_USERFAULTFD) &&	\
    defined(HAVE_LINUX_USERFAULTFD_H)
		case 9:
			stress_close_fd = shim_userfaultfd(0);
			break;
#endif
#if defined(O_PATH)
		case 10:
			stress_close_fd = open("/tmp", O_PATH | O_RDWR);
			break;
#endif
#if defined(O_DIRECTORY) &&	\
    defined(O_CLOEXEC)
		case 11:
			stress_close_fd = open("/tmp/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
			break;
#endif
#if defined(HAVE_LIB_RT) &&	\
    defined(HAVE_SHM_OPEN) &&	\
    defined(HAVE_SHM_UNLINK)
		case 12:
			stress_close_fd = shm_open(shm_name, O_CREAT | O_RDWR | O_TRUNC,
				S_IRUSR | S_IWUSR);
			(void)shm_unlink(shm_name);
			break;
#endif
		case 13:
			stress_close_fd = bad_fd;
			break;
		case 14:
#if defined(__linux__)
			stress_close_fd = open("/proc/self/fd/0", O_RDONLY);
#else
			stress_close_fd = dup(0);
#endif
			break;
		case 15:
			stress_close_fd = open("/dev/stdin", O_RDONLY);
			break;
		default:
			stress_close_fd = open(".", O_RDONLY | O_DIRECTORY);
			break;
		}
		if (UNLIKELY(stress_close_fd == -1))
			stress_close_fd = open("/dev/null", O_RDWR);

		if (LIKELY(stress_close_fd != -1)) {
			double t;

			stress_close_dupfd = dup(stress_close_fd);
			if (not_root) {
#if defined(HAVE_FCHOWNAT)
				VOID_RET(int, fchownat(stress_close_fd, "", uid, gid, 0));

				VOID_RET(int, fchownat(stress_close_fd, "", uid, gid, ~0));
#endif
				VOID_RET(int, fchown(stress_close_fd, uid, gid));
			}
#if defined(HAVE_FACCESSAT)
			VOID_RET(int, faccessat(stress_close_fd, "", F_OK, 0));

			/*
			 * Exercise bad dirfd resulting in Error EBADF
			 */
			VOID_RET(int, faccessat(bad_fd, "", F_OK, 0));

			/*
			 * Exercise invalid flags syscall
			 */
			VOID_RET(int, faccessat(stress_close_fd, "", ~0, 0));

			/*
			 * Invalid faccessat syscall with pathname is relative and dirfd
			 * is a file descriptor referring to a file other than a directory
			 */
			ret = faccessat(file_fd, "./", F_OK, 0);
			if (UNLIKELY(ret >= 0)) {
				pr_fail("%s: faccessat opened file descriptor succeeded unexpectedly, "
					"errno=%d (%s)\n", args->name, errno, strerror(errno));
				(void)stress_close_check(args, stress_close_fd);
				if (stress_close_dupfd != -1)
					(void)stress_close_check(args, stress_close_dupfd);
				rc = EXIT_FAILURE;
				goto tidy_fd;
			}
#else
			UNEXPECTED
#endif
			VOID_RET(int, shim_fstat(stress_close_fd, &statbuf));

			ret = dup(STDOUT_FILENO);
			if (LIKELY(ret != -1))
				(void)stress_close_check(args, ret);

			t = stress_time_now();
			if (LIKELY(close(stress_close_fd) == 0)) {
				duration += stress_time_now() - t;
				count += 1.0;

				/*
				 *  A close on a successfully closed fd should fail
				 */
				if (UNLIKELY(close(stress_close_fd) == 0)) {
					pr_fail("%s: unexpectedly able to close the same file %d twice\n",
						args->name, stress_close_fd);
					close_failure = true;
				} else {
					if (UNLIKELY((errno != EBADF) &&
						     (errno != EINTR))) {
						pr_fail("%s: expected error on close failure, error=%d (%s)\n",
							args->name,  errno, strerror(errno));
						close_failure = true;
					}
				}
			}
			if (stress_close_dupfd != -1)
				(void)stress_close_check(args, stress_close_dupfd);
		}
		t2 = stress_time_now();
		dt = t2 - t1;
		if (dt > max_duration) {
			max_duration = dt;
			/* max delay is 75% of the max duration in microseconds */
			stress_close_max_delay_us = (uint64_t)(duration * 750000);
		}

		max_duration *= 0.995;
		if (max_duration < 1.0)
			max_duration = 1.0;
		stress_bogo_inc(args);
	} while (stress_continue(args));

	rc = close_failure ? EXIT_FAILURE : EXIT_SUCCESS;
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

#if defined(HAVE_FACCESSAT)
tidy_fd:
	if (file_fd >= 0)
		(void)close(file_fd);
tidy_dir:
	(void)stress_fs_temp_dir_rm_args(args);
#else
	UNEXPECTED
#endif

tidy_threads:
	for (i = 0; i < MAX_PTHREADS; i++) {
		if (pthreads[i].ret == 0) {
			ret = pthread_join(pthreads[i].pthread, NULL);
			if ((ret) && (ret != ESRCH)) {
				pr_fail("%s: pthread_join failed (parent), errno=%d (%s)\n",
					args->name, ret, strerror(ret));
			}
		}
	}

tidy_fds_free:
	for (i = 0; i < MAX_PTHREADS; i++) {
		if (pthreads[i].fds)
			free(pthreads[i].fds);
	}

	rate = (duration > 0.0) ? count / duration : 0.0;
	stress_metrics_set(args, "close calls per sec", rate, STRESS_METRIC_HARMONIC_MEAN);

	return rc;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_SYSCALL("close"),
	STRESS_EX_FEATURE("coverage"),
	STRESS_EX_SYSCALL("dup"),
	STRESS_EX_SYSCALL("dup2"),
#if defined(HAVE_SYS_EPOLL_H)
	STRESS_EX_SYSCALL("epoll_create"),
#endif
#if defined(HAVE_SYS_EVENTFD_H) &&	\
    defined(HAVE_EVENTFD) &&		\
    NEED_GLIBC(2,8,0)
	STRESS_EX_SYSCALL("eventfd"),
#endif
#if defined(HAVE_FACCESSAT)
	STRESS_EX_SYSCALL("faccessat"),
#endif
#if defined(HAVE_SYS_FANOTIFY_H) &&	\
    defined(HAVE_FANOTIFY)
	STRESS_EX_SYSCALL("fanotify_init"),
#endif
	STRESS_EX_SYSCALL("fstat"),
#if defined(HAVE_INOTIFY) &&		\
    defined(HAVE_SYS_INOTIFY_H)
	STRESS_EX_SYSCALL("inotify_init"),
#endif
	STRESS_EX_SYSCALL("open"),
	STRESS_EX_SYSCALL("pipe"),
#if defined(HAVE_LIB_RT) &&	\
    defined(HAVE_SHM_OPEN) &&	\
    defined(HAVE_SHM_UNLINK)
	STRESS_EX_SYSCALL("shm_open"),
	STRESS_EX_SYSCALL("unlink"),
#endif
#if defined(HAVE_SYS_SIGNALFD_H) &&     \
    NEED_GLIBC(2,8,0) &&                \
    defined(HAVE_SIGQUEUE) &&		\
    defined(SIGRTMIN)
	STRESS_EX_SYSCALL("signalfd"),
#endif
	STRESS_EX_SYSCALL("socket"),
#if defined(HAVE_USERFAULTFD) &&	\
    defined(HAVE_LINUX_USERFAULTFD_H)
	STRESS_EX_SYSCALL("userfaultfd"),
#endif

#if defined(HAVE_LIB_PTHREAD)
	STRESS_EX_LIBRARY("pthread"),
#endif
#if defined(HAVE_LIB_RT)
	STRESS_EX_LIBRARY("rt"),
#endif

	STRESS_EX_END,
};

const stressor_info_t stress_close_info = {
	.stressor = stress_close,
	.classifier = CLASS_OS,
	.verify = VERIFY_ALWAYS,
	.opts = opts,
	.help = help,
	.exercises = exercises,
};
#else
const stressor_info_t stress_close_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_OS,
	.verify = VERIFY_ALWAYS,
	.opts = opts,
	.help = help,
	.unimplemented_reason = "built without pthread support"
};
#endif
