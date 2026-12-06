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
#include "core-builtin.h"
#include "core-capabilities.h"
#include "core-madvise.h"
#include "core-mmap.h"
#include "core-out-of-memory.h"
#include "core-pragma.h"
#include "core-thrash.h"

#define MIN_FORKS		(1)
#define MAX_FORKS		(16000)
#define DEFAULT_FORKS		(1)

#define MIN_VFORKS		(1)
#define MAX_VFORKS		(16000)
#define DEFAULT_VFORKS		(1)

static const stress_help_t fork_help[] = {
	{ "f N","fork N",	"start N workers spinning on fork() and exit()" },
	{ NULL,	"fork-max P",	"create P forked processes per iteration, default is 1" },
	{ NULL,	"fork-ops N",	"stop after N fork bogo operations" },
	{ NULL, "fork-pageout",	"force pageout memory resident pages" },
	{ NULL,	"fork-unmap",	"forcibly unmap unused shared library pages (dangerous)" },
	{ NULL, "fork-unshare", "forcible unshare parts of execution context with other processes" },
	{ NULL, "fork-vm",	"enable extra virtual memory pressure" },
	{ NULL,	NULL,		NULL }
};

static const stress_help_t vfork_help[] = {
	{ NULL,	"vfork N",	"start N workers spinning on vfork() and exit()" },
	{ NULL,	"vfork-ops N",	"stop after N vfork bogo operations" },
	{ NULL,	"vfork-max P",	"create P vforked processes per iteration, default is 1" },
	{ NULL,	NULL,		NULL }
};

#define STRESS_FORK	(0)
#define STRESS_VFORK	(1)

#define STRESS_MODE_DONTNEED	(0x01)
#define STRESS_MODE_FORK_VM	(0x02)
#define STRESS_MODE_PAGEOUT	(0x04)
#define STRESS_MODE_UNMAP	(0x08)
#define STRESS_MODE_UNSHARE	(0x10)

/*
 *  stress_fork_shim_exit()
 *	perform _exit(), try and use syscall first to
 *	avoid any shared library late binding of _exit(),
 *	if the direct syscall fails do _exit() call.
 */
static inline ALWAYS_INLINE NORETURN void stress_fork_shim_exit(int status)
{
#if defined(__NR_exit) && \
    defined(HAVE_SYSCALL)
        (void)syscall(__NR_exit, status);
	/* in case __NR_exit fails, do _exit anyhow */
#endif
	_exit(status);
}

/*
 *  stress_force_bind()
 *	the child process performs various system calls via the libc
 *	shared library and this involves doing late binding on these
 *	libc functions. Since the child process has to do this many
 *	times it's useful to avoid the late binding overhead by forcing
 *	binding by calling the functions before the child uses them.
 *
 *	This could be avoided by compiling with late binding disabled
 *	via LD_FLAGS -znow however this can break on some distros due
 *	to symbol resolving ordering, so we do it using this ugly way.
 */
static void stress_force_bind(void)
{
	pid_t pid;

	pid = getpid();
#if defined(HAVE_GETPGID)
	(void)getpgid(pid);
#endif
	(void)setpgid(0, 0);
#if defined(HAVE_SYS_CAPABILITY_H)
	stress_capabilities_getset();
#endif
#if defined(__NR_getpid) && \
    defined(HAVE_SYSCALL)
	(void)syscall(__NR_getpid);
#endif
	(void)pid;
}

/*
 *  stress_fork_unshare()
 *	unshare as much as possible
 */
static inline void stress_fork_unshare(void)
{
#if defined(CLONE_FS) |		\
    defined(CLONE_FILES) |	\
    defined(CLONE_NEWNS) |	\
    defined(CLONE_VM)
	static const int flags[] = {
#if defined(CLONE_FS)
		CLONE_FS,
#endif
#if defined(CLONE_FILES)
		CLONE_FILES,
#endif
#if defined(CLONE_NEWNS)
		CLONE_NEWNS,
#endif
#if defined(CLONE_VM)
		CLONE_VM,
#endif
	};
	size_t i;

	/*
	 *  One or more of the flags may fail, so
	 *  work through them one by one to ensure
	 *  at least some of the workable flags
	 *  succeed.
	 */
	for (i = 0; i < SIZEOF_ARRAY(flags); i++)
		(void)shim_unshare(flags[i]);
#endif
}

#if defined(__linux__)
/*
 *  shared libraries that stress-ng currently
 *  uses and can be potentially be force unmapped
 */
static const char * const stress_fork_shlibs[] = {
	"libacl.so",
	"libapparmor.so",
	"libcrypt.so",
	"libdrm.so",
	"libEGL.so",
	"libgbm.so",
	"libGLdispatch.so",
	"libGLESv2.so",
	"libgmp.so",
	"libIPSec_MB.so",
	"libjpeg.so",
	"libJudy.so",
	"libmd.so",
	"libmpfr.so",
	"libpthread.so",
	"libsctp.so",
	"libxxhash.so",
	"libz.so",
	"libkmod.so",
	"liblzma.so",
	"libwayland-server.so",
	"libzstd.so",
};

/*
 *  stress_fork_maps_reduce()
 *	force non-resident shared library pages to be unmapped
 *	to reduce vma copying. This is a Linux-only ugly hack
 *	and we expect _exit() to be called at the end of the
 *	parent and child processes.
 */
static void stress_fork_maps_reduce(const size_t page_size, const int reduce_mode)
{
	stress_mmaps_t mmaps;
	int ret;
	const int mask = STRESS_MMAP_EXEC | STRESS_MMAP_WRITE;
	size_t i;

	ret = stress_mmaps_get(-1, page_size, 0, false, true, &mmaps);
	if (ret < 0)
		return;

	for (i = 0; i < mmaps.n_mmaps; i++) {
		const stress_mmap_t *mmap = &mmaps.mmaps[i];
		size_t j;

		if (((mmap->prot & mask) == 0) ||
		    ((mmap->prot & mask) == mask))
			continue;

		if (mmap->path[0] == '\0')
			continue;

#if defined(SHIM_MADV_PAGEOUT)
		if (reduce_mode & STRESS_MODE_PAGEOUT)
			(void)shim_madvise((void *)mmap->mmap_begin, mmap->size, SHIM_MADV_PAGEOUT);
#endif

		for (j = 0; j < SIZEOF_ARRAY(stress_fork_shlibs); j++) {
			if (shim_strstr(mmap->path, stress_fork_shlibs[j])) {
#if defined(SHIM_MADV_DONTNEED)
				if (reduce_mode & STRESS_MODE_DONTNEED)
					(void)shim_madvise((void *)mmap->mmap_begin, mmap->size, SHIM_MADV_DONTNEED);
#endif
				if (reduce_mode & STRESS_MODE_UNMAP) {
					unsigned char *vec;
					uint8_t *ptr;
					uint8_t *unmap_start = NULL;
					size_t unmap_len = 0;
					size_t k;

					vec = (unsigned char *)calloc(mmap->n_pages, sizeof(*vec));
					if (!vec)
						continue;

					if (shim_mincore((void *)mmap->mmap_begin, mmap->size, vec) < 0) {
						free(vec);
						continue;
					}

					/*
					 *  find longest run of pages that can be
					 *  forcibly unmapped.
					 */
					for (k = 0, ptr = (uint8_t *)mmap->mmap_begin; ptr < (uint8_t *)mmap->mmap_end; ptr += page_size, k++) {
						if (vec[k]) {
							if (unmap_len == 0) {
								unmap_start = ptr;
								unmap_len = page_size;
							} else {
								unmap_len += page_size;
							}
						} else {
							if (unmap_len != 0)
								(void)munmap((void *)unmap_start, unmap_len);
							unmap_start = NULL;
							unmap_len = 0;
						}
					}
					if (unmap_len != 0)
						(void)munmap((void *)unmap_start, unmap_len);
					free(vec);
				}
				continue;
			}
		}
	}
	stress_mmaps_free(&mmaps);
}
#endif

typedef struct {
	pid_t	pid;	/* Child PID */
	int	err;	/* Saved fork errno */
} fork_info_t;

/*
 *  stress_fork_fn()
 *	stress by forking and exiting using
 *	fork function fork_fn (fork or vfork)
 */
static int stress_fork_fn(
	stress_args_t *args,
	const int which,
	const uint32_t fork_max,
	const int mode)
{
	static fork_info_t info[MAX_FORKS] ALIGN64;
	CLOBBERED uint32_t j;
#if defined(__linux__)
	CLOBBERED bool remove_reduced = false;
#endif
	CLOBBERED int rc = EXIT_SUCCESS;

	stress_set_oom_adjustment(args, true);
#if defined(__linux__)
	{
		int reduce_mode = mode & STRESS_MODE_PAGEOUT;

		if (mode & STRESS_MODE_UNMAP)
			reduce_mode |= STRESS_MODE_DONTNEED;

		stress_fork_maps_reduce(args->page_size, reduce_mode);
	}
#else
	(void)mode;
#endif

	/* Explicitly drop capabilities, makes it more OOM-able */
	VOID_RET(int, stress_capabilities_drop(args->name));

	j = args->instance;
	do {
		CLOBBERED uint32_t i;
		CLOBBERED uint32_t n;
		const char * CLOBBERED fork_fn_name = NULL;

		(void)shim_memset(info, 0, sizeof(info));

		for (n = 0; n < fork_max; n++, j++) {
			pid_t pid;

			switch (which) {
			case STRESS_FORK:
				if (mode & STRESS_MODE_UNSHARE)
					stress_fork_unshare();
				fork_fn_name = "fork";
				pid = fork();
				break;
			case STRESS_VFORK:
				fork_fn_name = "vfork";
				pid = shim_vfork();
				if (pid == 0)
					stress_fork_shim_exit(0);
				break;
			default:
				/* This should not happen */
				fork_fn_name = "unknown";
				pid = -1;
				pr_fail("%s: bad fork/vfork function, aborting\n", args->name);
				errno = ENOSYS;
				break;
			}

			if (pid == 0) {
				stress_proc_state_set(args->name, STRESS_STATE_RUN);

				/*
				 *  50% of forks are very short lived exiting processes
				 */
				if (n & 1)
					stress_fork_shim_exit(0);

				if (mode & STRESS_MODE_FORK_VM) {
					int advice[6];
					size_t n_advice = 0;

					(void)shim_memset(advice, 0, sizeof(advice));

					switch (j & 7) {
					case 0:
#if defined(SHIM_MADV_MERGEABLE)
						advice[n_advice++] = SHIM_MADV_MERGEABLE;
#endif
#if defined(SHIM_MADV_UNMERGEABLE)
						advice[n_advice++] = SHIM_MADV_UNMERGEABLE;
#endif
#if defined(SHIM_MADV_WILLNEED)
						advice[n_advice++] = SHIM_MADV_WILLNEED;
#endif
#if defined(SHIM_MADV_NOHUGEPAGE)
						advice[n_advice++] = SHIM_MADV_NOHUGEPAGE;
#endif
#if defined(SHIM_MADV_HUGEPAGE)
						advice[n_advice++] = SHIM_MADV_HUGEPAGE;
#endif
#if defined(SHIM_MADV_RANDOM)
						advice[n_advice++] = SHIM_MADV_RANDOM;
#endif
						break;
					case 1:
#if defined(SHIM_MADV_COLD)
						advice[n_advice++] = SHIM_MADV_COLD;
#endif
						break;
					case 2:
#if defined(SHIM_MADV_PAGEOUT)
						advice[n_advice++] = SHIM_MADV_PAGEOUT;
#endif
#if defined(SHIM_MADV_POPULATE_READ)
						advice[n_advice++] = SHIM_MADV_POPULATE_READ;
#endif
						break;
					case 3:
#if defined(SHIM_MADV_WILLNEED)
						advice[n_advice++] = SHIM_MADV_WILLNEED;
#endif
#if defined(SHIM_MADV_SOFT_OFFLINE)
						advice[n_advice++] = SHIM_MADV_SOFT_OFFLINE;
#endif
						break;
					case 4:
#if defined(SHIM_MADV_NOHUGEPAGE)
						advice[n_advice++] = SHIM_MADV_NOHUGEPAGE;
#endif
#if defined(SHIM_MADV_HUGEPAGE)
						advice[n_advice++] = SHIM_MADV_HUGEPAGE;
#endif
						break;
					case 5:
#if defined(SHIM_MADV_MERGEABLE)
						advice[n_advice++] = SHIM_MADV_MERGEABLE;
#endif
#if defined(SHIM_MADV_UNMERGEABLE)
						advice[n_advice++] = SHIM_MADV_UNMERGEABLE;
#endif
						break;

					case 6:
						stress_memory_ksm_merge(1);
						break;
					/* cases 7 */
					default:
						break;
					}
					if (n_advice)
						stress_madvise_pid_all_pages(getpid(), advice, n_advice);
				}

				/* exercise some setpgid calls before we die */
				VOID_RET(int, setpgid(0, 0));
#if defined(HAVE_GETPGID)
				{
					const pid_t my_pid = getpid();
					const pid_t my_pgid = getpgid(my_pid);

					VOID_RET(int, setpgid(my_pid, my_pgid));
				}
#else
				UNEXPECTED
#endif

				/* -ve pgid is EINVAL */
				VOID_RET(int, setpgid(0, stress_invalid_pid()));
				/* -ve pid is EINVAL */
				VOID_RET(int, setpgid(stress_invalid_pid(), 0));
				stress_fork_shim_exit(0);
			} else if (pid < 0) {
				info[n].err = errno;
			}
			info[n].pid = pid;
			if (UNLIKELY(!stress_continue(args)))
				break;
		}
		for (i = 0; i < n; i++) {
			if (info[i].pid > 0) {
				int status;
				/* wait for child */
				(void)shim_waitpid(info[i].pid, &status, 0);
				stress_bogo_inc(args);
			}
		}

		for (i = 0; i < n; i++) {
			if ((info[i].pid < 0) && (g_opt_flags & OPT_FLAGS_VERIFY)) {
				switch (info[i].err) {
				case EAGAIN:
				case ENOMEM:
					break;
				default:
					pr_fail("%s: %s failed, errno=%d (%s)\n", args->name,
						fork_fn_name, info[i].err, strerror(info[i].err));
					rc = EXIT_FAILURE;
					break;
				}
			}
		}
#if defined(__APPLE__)
		/*
		 *  SIGALRMs don't get reliably delivered on OS X on
		 *  vfork so check the time in case SIGARLM was not
		 *  delivered.
		 */
		if ((which == STRESS_VFORK) && (stress_time_now() > args->time_end))
			break;
#endif
#if defined(__linux__)
		{
			int reduced_mode = mode & STRESS_MODE_PAGEOUT;

			if ((mode & STRESS_MODE_UNMAP) && !remove_reduced) {
				reduced_mode |= STRESS_MODE_UNMAP;
				remove_reduced = true;
			}
			if (reduced_mode)
				stress_fork_maps_reduce(args->page_size, reduced_mode);

		}
#endif
	} while (stress_continue(args));

	return rc;
}

/*
 *  stress_fork()
 *	stress by forking and exiting
 */
static int stress_fork(stress_args_t *args)
{
	uint32_t fork_max = DEFAULT_FORKS;
	int rc;
	int mode = 0;
	bool fork_pageout = false;
	bool fork_unmap = false;
	bool fork_unshare = false;
	bool fork_vm = false;

	(void)stress_setting_get("fork-pageout", &fork_pageout);
	(void)stress_setting_get("fork-unmap", &fork_unmap);
	(void)stress_setting_get("fork-unshare", &fork_unshare);
	(void)stress_setting_get("fork-vm", &fork_vm);

	mode = (fork_pageout ? STRESS_MODE_PAGEOUT : 0) |
	       (fork_unmap ? STRESS_MODE_UNMAP : 0) |
	       (fork_unshare ? STRESS_MODE_UNSHARE : 0) |
	       (fork_vm ? STRESS_MODE_FORK_VM : 0);

	if (!stress_setting_get("fork-max", &fork_max)) {
		if (g_opt_flags & OPT_FLAGS_MAXIMIZE)
			fork_max = MAX_FORKS;
		if (g_opt_flags & OPT_FLAGS_MINIMIZE)
			fork_max = MIN_FORKS;
	}

	if ((mode & STRESS_MODE_FORK_VM) && fork_unmap) {
		pr_inf("%s: --fork-vm and --fork-unmap cannot be enabled "
			"at the same time, disabling --fork-unmap option\n",
			args->name);
		fork_unmap = false;
		mode &= ~STRESS_MODE_UNMAP;
	}

	stress_force_bind();
	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	if (fork_unmap) {
		pid_t pid;

		pid = fork();
		if (pid == 0) {
			rc = stress_fork_fn(args, STRESS_FORK, fork_max, mode);
			stress_fork_shim_exit(rc);
		} else if (pid < 0) {
			rc = EXIT_FAILURE;
		} else {
			int status;

			(void)shim_waitpid(pid, &status, 0);
			if (WIFEXITED(status)) {
				rc = WEXITSTATUS(status);
			} else {
				rc = EXIT_FAILURE;
			}
		}
	} else {
		rc = stress_fork_fn(args, STRESS_FORK, fork_max, mode);
	}
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	return rc;
}


/*
 *  stress_vfork()
 *	stress by vforking and exiting
 */
STRESS_PRAGMA_PUSH
STRESS_PRAGMA_WARN_OFF
static int stress_vfork(stress_args_t *args)
{
	uint32_t vfork_max = DEFAULT_VFORKS;
	int rc;

	if (!stress_setting_get("vfork-max", &vfork_max)) {
		if (g_opt_flags & OPT_FLAGS_MAXIMIZE)
			vfork_max = MAX_VFORKS;
		if (g_opt_flags & OPT_FLAGS_MINIMIZE)
			vfork_max = MIN_VFORKS;
	}

	stress_force_bind();
	stress_proc_state_set(args->name, STRESS_STATE_RUN);
	rc = stress_fork_fn(args, STRESS_VFORK, vfork_max, 0);
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	return rc;
}
STRESS_PRAGMA_POP

static const stress_opt_t fork_opts[] = {
	{ OPT_fork_max,     "fork-max",     TYPE_ID_UINT32, MIN_FORKS, MAX_FORKS, NULL },
	{ OPT_fork_pageout, "fork-pageout", TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_fork_unmap,   "fork-unmap",   TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_fork_unshare, "fork-unshare", TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_fork_vm,      "fork-vm",      TYPE_ID_BOOL, 0, 1, NULL },
	END_OPT,
};

static const stress_opt_t vfork_opts[] = {
	{ OPT_vfork_max,    "vfork-max",    TYPE_ID_UINT32, MIN_VFORKS, MAX_VFORKS, NULL },
	END_OPT,
};


static const stress_exercises_t fork_exercises[] = {
	STRESS_EX_SYSCALL("fork"),
	STRESS_EX_SYSCALL("waitpid"),

	STRESS_EX_END,
};

const stressor_info_t stress_fork_info = {
	.stressor = stress_fork,
	.classifier = CLASS_SCHEDULER | CLASS_OS,
	.opts = fork_opts,
	.verify = VERIFY_OPTIONAL,
	.help = fork_help,
	.exercises = fork_exercises,
};

static const stress_exercises_t vfork_exercises[] = {
	STRESS_EX_FEATURE("bogo-ops-stable"),
	STRESS_EX_FEATURE("vmalloc"),

	STRESS_EX_SYSCALL("vfork"),
	STRESS_EX_SYSCALL("waitpid"),

	STRESS_EX_END,
};

const stressor_info_t stress_vfork_info = {
	.stressor = stress_vfork,
	.classifier = CLASS_SCHEDULER | CLASS_OS,
	.opts = vfork_opts,
	.verify = VERIFY_OPTIONAL,
	.help = vfork_help,
	.exercises = vfork_exercises,
};
