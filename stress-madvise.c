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
#include "core-madvise.h"
#include "core-mincore.h"
#include "core-mmap.h"
#include "core-out-of-memory.h"
#include "core-pthread.h"

#define MIN_MADVISE_BYTES	(4 * STRESS_KB)
#define MAX_MADVISE_BYTES	(64 * STRESS_MB)
#define DEFAULT_MADVISE_BYTES	(4 * STRESS_MB)

static const stress_help_t help[] = {
	{ NULL,	"madvise N",	 	"start N workers exercising madvise on memory" },
	{ NULL, "madvise-bytes N",	"specify size of memory being madvise'd" },
	{ NULL,	"madvise-hwpoison",	"enable hardware page poisoning (disabled by default)" },
	{ NULL,	"madvise-ops N",	"stop after N bogo madvise operations" },
	{ NULL,	NULL,			NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_madvise_bytes,    "madvise-bytes", TYPE_ID_SIZE_T_BYTES_VM, MIN_MADVISE_BYTES, MAX_MADVISE_BYTES, NULL },
	{ OPT_madvise_hwpoison,	"madvise-hwpoison", TYPE_ID_BOOL, 0, 1, NULL },
	END_OPT,
};

#if defined(HAVE_MADVISE) &&	\
    defined(HAVE_SIGLONGJMP)

#define NUM_MEM_RETRIES_MAX	(256)
#define NUM_HWPOISON_MAX	(2)
#define NUM_PTHREADS		(8)
#if defined(SHIM_MADV_SOFT_OFFLINE)
#define NUM_SOFT_OFFLINE_MAX	(2)
#endif

typedef struct madvise_ctxt {
	stress_args_t *args;
	void *buf;
	char smaps[PATH_MAX];
	char maps[PATH_MAX];
	size_t madvise_bytes;
	bool  is_thread;
	bool  hwpoison;
} madvise_ctxt_t;

static sigjmp_buf jmp_env;
static uint64_t sigbus_count;

/*
 *  stress_sigbus_handler()
 *     SIGBUS handler
 */
static void NORETURN MLOCKED_TEXT stress_sigbus_handler(int signum)
{
	sigbus_count++;

	stress_signal_siglongjmp(signum, jmp_env, 1);
}

/*
 *  stress_read_proc_file()
 *	read smaps file for extra kernel exercising
 */
static void stress_read_proc_file(const char *filename, bool *ignore)
{
	int fd;

	if (*ignore)
		return;

	fd = open(filename, O_RDONLY);
	if (fd < 0) {
		*ignore = true;
		return;
	}
	(void)stress_fs_read_discard(fd);
	(void)close(fd);
}

/*
 *  stress_read_proc_smaps()
 *	read smaps file for extra kernel exercising
 */
static inline void stress_read_proc_smaps(const char *smaps)
{
	static bool ignore = false;

	stress_read_proc_file(smaps, &ignore);
}

/*
 *  stress_read_proc_maps()
 *	read maps file for extra kernel exercising
 */
static inline void stress_read_proc_maps(const char *maps)
{
	static bool ignore = false;

	stress_read_proc_file(maps, &ignore);
}

/*
 *  stress_random_advise()
 *	get a random advise option
 */
static int stress_random_advise(
	stress_args_t *args,
	void *addr,
	const size_t size,
	const bool hwpoison)
{
	int advice = madvise_options[stress_mwcsizemodn(madvise_options_elements)];
#if defined(SHIM_MADV_HWPOISON) || defined(SHIM_MADV_SOFT_OFFLINE)
	static int hwpoison_count = 0;
#if defined(SHIM_MADV_NORMAL)
	const int madv_normal = SHIM_MADV_NORMAL;
#else
	const int madv_normal = 0;
#endif
#endif

	advice = stress_advice_check(advice);

#if defined(SHIM_MADV_HWPOISON)
	if (advice == SHIM_MADV_HWPOISON) {
		if (hwpoison) {
			const size_t page_size = args->page_size;
			const size_t vec_size = (size + page_size - 1) / page_size;
			unsigned char *vec;
			const uint8_t *ptr = (uint8_t *)addr;

			/*
			 * Try for another madvise option if
			 * we've poisoned too many pages.
			 * We really need to use this sparingly
			 * else we run out of free memory
			 */
			if ((args->instance > 0) ||
			    (hwpoison_count >= NUM_HWPOISON_MAX)) {
				return madv_normal;
			}

			vec = (unsigned char *)calloc(vec_size, sizeof(*vec));
			if (LIKELY(vec != NULL)) {
				size_t i;
				int ret;

				/*
				 * Don't poison mapping if it's not physically backed
				 */
				ret = shim_mincore(addr, size, vec);
				if (ret < 0) {
					free(vec);
					return madv_normal;
				}
				for (i = 0; i < vec_size; i++) {
					if (vec[i] == 0) {
						free(vec);
						return madv_normal;
					}
				}
				/*
				 * Don't poison page if it's all zero as it may
				 * be mapped to the common zero page and poisoning
				 * this shared page can cause issues.
				 */
				for (i = 0; i < size; i++) {
					if (ptr[i])
						break;
				}
				/* ..all zero? then don't madvise it */
				if (i == size) {
					free(vec);
					return madv_normal;
				}
				hwpoison_count++;
				free(vec);
			}
		} else {
			/* hwpoison disabled */
			return madv_normal;
		}
	}
#else
	UNEXPECTED
	(void)hwpoison;
	(void)args;
	(void)addr;
	(void)size;
#endif

#if defined(SHIM_MADV_SOFT_OFFLINE)
	if (advice == SHIM_MADV_SOFT_OFFLINE) {
		static int soft_offline_count = 0;

		/* ..and minimize number of soft offline pages */
		if ((soft_offline_count >= NUM_SOFT_OFFLINE_MAX) ||
		    (hwpoison_count >= NUM_HWPOISON_MAX))
			return madv_normal;
		soft_offline_count++;
	}
#endif
	return advice;
}

/*
 *  stress_madvise_pages()
 *	exercise madvise settings
 */
static void *stress_madvise_pages(void *arg)
{
	size_t n;
	const madvise_ctxt_t *ctxt = (const madvise_ctxt_t *)arg;
	stress_args_t *args = ctxt->args;
	void *buf = ctxt->buf;
	const size_t madvise_bytes = ctxt->madvise_bytes;
	const size_t page_size = args->page_size;

	if (ctxt->is_thread) {
		sigset_t set;

		(void)sigemptyset(&set);
		(void)sigaddset(&set, SIGBUS);
		(void)pthread_sigmask(SIG_SETMASK, &set, NULL);

		stress_random_small_sleep();
	}

	for (n = 0; n < madvise_bytes; n += page_size) {
		void *ptr = (void *)(((uint8_t *)buf) + n);
		const int advice = stress_random_advise(args, ptr, page_size, ctxt->hwpoison);

		(void)shim_madvise(ptr, page_size, advice);
		if (stress_mwc8() < 16)
			stress_read_proc_smaps(ctxt->smaps);
		if (stress_mwc8() < 16)
			stress_read_proc_maps(ctxt->maps);
#if defined(SHIM_MADV_GUARD_INSTALL) && defined(SHIM_MADV_NORMAL)
		/* avoid segfaults by setting back to normal */
		if (advice == SHIM_MADV_GUARD_INSTALL)
			(void)shim_madvise(ptr, page_size, SHIM_MADV_NORMAL);
#endif
		(void)shim_msync(ptr, page_size, MS_ASYNC);
	}
	for (n = 0; n < madvise_bytes; n += page_size) {
		const size_t m = (size_t)(stress_mwc64modn((uint64_t)madvise_bytes) & ~(page_size - 1));
		void *ptr = (void *)(((uint8_t *)buf) + m);
		const int advice = stress_random_advise(args, ptr, page_size, ctxt->hwpoison);

		(void)shim_madvise(ptr, page_size, advice);
#if defined(SHIM_MADV_GUARD_INSTALL) && defined(SHIM_MADV_NORMAL)
		/* avoid segfaults by setting back to normal */
		if (advice == SHIM_MADV_GUARD_INSTALL)
			(void)shim_madvise(ptr, page_size, SHIM_MADV_NORMAL);
#endif
		(void)shim_msync(ptr, page_size, MS_ASYNC);
	}
#if defined(SHIM_MADV_PAGEOUT) && defined(MS_SYNC)
	if (g_opt_flags & OPT_FLAGS_AGGRESSIVE) {
		(void)shim_madvise(buf, madvise_bytes, SHIM_MADV_PAGEOUT);
		(void)shim_msync(buf, madvise_bytes, MS_SYNC);
#if defined(SHIM_MADV_POPULATE_WRITE)
		(void)shim_madvise(buf, madvise_bytes, SHIM_MADV_POPULATE_WRITE);
		(void)shim_msync(buf, madvise_bytes, MS_SYNC);
#endif
	}
#endif

	/*
	 *  Exercise a highly likely bad advice option
	 */
	(void)shim_madvise(buf, page_size, stress_invalid_int());

#if defined(SHIM_MADV_NORMAL)
	/*
	 *  Exercise with non-page aligned address
	 */
	(void)shim_madvise(((uint8_t *)buf) + 1, page_size, SHIM_MADV_NORMAL);
#endif
#if defined(_POSIX_MEMLOCK_RANGE) &&	\
    defined(HAVE_MLOCK) &&		\
    (defined(SHIM_MADV_REMOVE) || defined(SHIM_MADV_DONTNEED))
	{
		int ret;

		/*
		 *  Exercise MADV_REMOVE on locked page, should
		 *  generate EINVAL
		 */
		ret = shim_mlock(buf, page_size);
		if (ret == 0) {
#if defined(SHIM_MADV_REMOVE)
			(void)shim_madvise(buf, page_size, SHIM_MADV_REMOVE);
#endif
#if defined(SHIM_MADV_DONTNEED)
			(void)shim_madvise(buf, page_size, SHIM_MADV_DONTNEED);
#endif
			shim_munlock(buf, page_size);
		}
	}
#endif

#if defined(SHIM_MADV_NORMAL)
	{
		void *unmapped;

		/*
		 *  Exercise an unmapped page
		 */
		unmapped = mmap(NULL, page_size, PROT_READ | PROT_WRITE,
				MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
		if (unmapped != MAP_FAILED) {
			(void)stress_munmap_force(unmapped, page_size);
			(void)shim_madvise(unmapped, page_size, SHIM_MADV_NORMAL);
		}
	}
#endif

	return &g_nowt;
}

#if defined(HAVE_IOVEC)
static void stress_process_madvise(const pid_t pid, void *buf, const size_t madvise_bytes)
{
	int pidfd;
	struct iovec vec;

	(void)pid;

	vec.iov_base = buf;
	vec.iov_len = madvise_bytes;

	pidfd = shim_pidfd_open(pid, 0);
	if (pidfd >= 0) {
#if defined(SHIM_MADV_PAGEOUT)
		VOID_RET(ssize_t, shim_process_madvise(pidfd, &vec, 1, SHIM_MADV_PAGEOUT, 0));
#endif
#if defined(SHIM_MADV_COLD)
		VOID_RET(ssize_t, shim_process_madvise(pidfd, &vec, 1, SHIM_MADV_COLD, 0));
#endif

		/* exercise invalid behaviour */
		VOID_RET(ssize_t, shim_process_madvise(pidfd, &vec, 1, stress_invalid_int(), 0));

#if defined(SHIM_MADV_PAGEOUT)
		/* exercise invalid flags */
		VOID_RET(ssize_t, shim_process_madvise(pidfd, &vec, 1, SHIM_MADV_PAGEOUT, ~0U));
#endif

		(void)close(pidfd);
	}

#if defined(SHIM_MADV_PAGEOUT)
	/* exercise invalid pidfd */
	VOID_RET(ssize_t, shim_process_madvise(stress_invalid_int(), &vec, 1, SHIM_MADV_PAGEOUT, 0));
#endif
}
#endif

/*
 *  stress_madvise()
 *	stress madvise
 */
static int stress_madvise(stress_args_t *args)
{
	const size_t page_size = args->page_size;
	const pid_t pid = getpid();
	int fd = -1;
	CLOBBERED size_t advice = 0;
	CLOBBERED int ret;
	CLOBBERED int num_mem_retries;
	char filename[PATH_MAX];
	char *page;
	size_t n;
	madvise_ctxt_t ctxt;
#if defined(SHIM_MADV_FREE)
	CLOBBERED uint64_t madv_frees_raced;
	CLOBBERED uint64_t madv_frees;
	CLOBBERED uint8_t madv_tries;
#endif

	(void)shim_memset(&ctxt, 0, sizeof(ctxt));
	ctxt.madvise_bytes = DEFAULT_MADVISE_BYTES;
	(void)stress_setting_get("madvise-bytes", &ctxt.madvise_bytes);
	ctxt.madvise_bytes = (ctxt.madvise_bytes + page_size - 1) & ~(page_size - 1);
	(void)stress_setting_get("madvise-hwpoison", &ctxt.hwpoison);

	num_mem_retries = 0;
#if defined(SHIM_MADV_FREE)
	madv_frees_raced = 0;
	madv_frees = 0;
	madv_tries = 0;
#endif

	page = (char *)stress_mmap_populate(NULL, page_size, PROT_READ | PROT_WRITE,
			MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	if (page == MAP_FAILED) {
		pr_inf_skip("%s: mmap %zu byte page failed%s, errno=%d (%s), skipping stressor\n",
			args->name, page_size, stress_memory_free_get(),
			errno, strerror(errno));
		return EXIT_NO_RESOURCE;
	}
	stress_memory_anon_name_set(page, page_size, "data-page");

	/* Don't use /proc/self/, use more direct /proc/$PID/ */
	(void)snprintf(ctxt.smaps, sizeof(ctxt.smaps), "/proc/%" PRIdMAX "/smaps", (intmax_t)pid);
	(void)snprintf(ctxt.maps, sizeof(ctxt.maps), "/proc/%" PRIdMAX "/maps", (intmax_t)pid);

	ret = sigsetjmp(jmp_env, 1);
	if (ret) {
		pr_fail("%s: sigsetjmp failed\n", args->name);
		(void)munmap((void *)page, page_size);
		return EXIT_NO_RESOURCE;
	}

	if (stress_signal_handler(args->name, SIGBUS, stress_sigbus_handler, NULL) < 0) {
		(void)munmap((void *)page, page_size);
		return EXIT_FAILURE;
	}

	/* Make sure this is killable by OOM killer */
	stress_set_oom_adjustment(args, true);

	(void)shim_memset(page, 0xa5, page_size);

	ret = stress_fs_temp_dir_make_args(args);
	if (ret < 0) {
		(void)munmap((void *)page, page_size);
		return stress_exit_status(-ret);
	}

	(void)stress_fs_temp_filename_args(args,
		filename, sizeof(filename), stress_mwc32());

	if ((fd = open(filename, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR)) < 0) {
		ret = stress_exit_status(errno);
		pr_fail("%s: open '%s' failed, errno=%d (%s)\n",
			args->name, filename, errno, strerror(errno));
		(void)shim_unlink(filename);
		(void)stress_fs_temp_dir_rm_args(args);
		(void)munmap((void *)page, page_size);
		return ret;
	}

	(void)shim_unlink(filename);

	stress_fs_file_rw_hint_short(fd);

	for (n = 0; n < ctxt.madvise_bytes; n += page_size) {
		VOID_RET(ssize_t, write(fd, page, page_size));
	}

	if (stress_instance_zero(args))
		stress_memory_usage_get(args, ctxt.madvise_bytes, ctxt.madvise_bytes * args->instances);

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	do {
		uint8_t * CLOBBERED buf;
		CLOBBERED bool file_mapped;

		if (UNLIKELY(num_mem_retries >= NUM_MEM_RETRIES_MAX)) {
			pr_err("%s: gave up trying to mmap, no available memory\n",
				args->name);
			break;
		}

		if (UNLIKELY(!stress_continue_flag()))
			break;

		file_mapped = stress_mwc1();
		if (file_mapped) {
			buf = (uint8_t *)stress_mmap_populate(NULL, ctxt.madvise_bytes,
							      PROT_READ | PROT_WRITE,
							      MAP_PRIVATE, fd, 0);
		} else {
			buf = (uint8_t *)stress_mmap_populate(NULL, ctxt.madvise_bytes,
							      PROT_READ | PROT_WRITE,
							      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
		}
		if (buf == MAP_FAILED) {
			/* Force MAP_POPULATE off, just in case */
			num_mem_retries++;
			if (num_mem_retries > 1)
				(void)shim_usleep(100000);
			continue;	/* Try again */
		}
		ret = sigsetjmp(jmp_env, 1);
		if (ret) {
			(void)munmap((void *)buf, ctxt.madvise_bytes);
			/* Try again */
			continue;
		}

		(void)shim_memset(buf, 0xff, ctxt.madvise_bytes);
		(void)stress_madvise_randomize(buf, ctxt.madvise_bytes);
		(void)stress_mincore_touch_pages(buf, ctxt.madvise_bytes);
#if defined(HAVE_IOVEC)
		stress_process_madvise(pid, buf, ctxt.madvise_bytes);
#endif

		ctxt.args = args;
		ctxt.buf = buf;

#if defined(HAVE_LIB_PTHREAD)
		{
			pthread_t pthreads[NUM_PTHREADS];
			int rets[NUM_PTHREADS];
			size_t i;

			ctxt.is_thread = true;

			for (i = 0; i < NUM_PTHREADS; i++) {
				rets[i] = pthread_create(&pthreads[i], NULL,
						stress_madvise_pages, (void *)&ctxt);
			}
			for (i = 0; i < NUM_PTHREADS; i++) {
				if (rets[i] == 0)
					(void)pthread_join(pthreads[i], NULL);
			}
		}
#else
		{
			ctxt.is_thread = false;
			stress_madvise_pages(&ctxt);
		}
#endif

#if defined(SHIM_MADV_NORMAL)
		{
			size_t invalid_size;

			/* Exercise no-op madvise on 0 size */
			invalid_size = (size_t)stress_uint64_zero_get();
			(void)shim_madvise((void *)buf, invalid_size, SHIM_MADV_NORMAL);

			/* Invalid sizes, EINVAL */
			invalid_size = stress_invalid_size_t() & ~(page_size - 1);
			(void)shim_madvise((void *)buf, invalid_size, SHIM_MADV_NORMAL);

			/* Invalid sizes, ENOMEM */
			invalid_size = stress_invalid_size_t() & ~(page_size - 1) & 0xffffffff;
			(void)shim_madvise((void *)buf, invalid_size, SHIM_MADV_NORMAL);

			/* Invalid advice option, EINVAL */
			(void)shim_madvise((void *)buf, ctxt.madvise_bytes, stress_invalid_int());
		}
#endif

#if defined(SHIM_MADV_FREE)
		if (file_mapped) {
			register uint8_t val;

			madv_tries++;
			if (madv_tries < 16)
				goto madv_free_out;

			madv_tries = 0;
			val = stress_mwc8();

			for (n = 0; n < ctxt.madvise_bytes; n += page_size) {
				register const uint8_t v = (uint8_t)(val + n);

				buf[n] = v;
			}
			if (shim_madvise((void *)buf, ctxt.madvise_bytes, SHIM_MADV_FREE) != 0)
				goto madv_free_out;
			if (lseek(fd, 0, SEEK_SET) != 0)
				goto madv_free_out;
			if (read(fd, buf, ctxt.madvise_bytes) != (ssize_t)ctxt.madvise_bytes)
				goto madv_free_out;

			for (n = 0; n < ctxt.madvise_bytes; n += page_size) {
				register const uint8_t v = (uint8_t)(val + n);

				if (buf[n] != v)
					madv_frees_raced++;
			}
			madv_frees += ctxt.madvise_bytes / page_size;
		}
madv_free_out:
#endif
		(void)munmap((void *)buf, ctxt.madvise_bytes);

#if defined(SHIM_MADV_NORMAL)
		{
			void *bad_addr = (void *)(~(uintptr_t)0 & ~(page_size -1));

			/* Invalid madvise on unmapped pages */
			(void)shim_madvise((void *)buf, ctxt.madvise_bytes, SHIM_MADV_NORMAL);

			/* Invalid madvise on wrapped address */
			(void)shim_madvise(bad_addr, page_size * 2, SHIM_MADV_NORMAL);
		}
#endif

		/*
		 * Some systems allow zero sized page zero madvise
		 * to see if that madvice is implemented, so try this
		 */
		(void)shim_madvise(NULL, 0, stress_advice_check(madvise_options[advice]));
		advice++;
		advice = (advice >= madvise_options_elements) ? 0: advice;

		stress_bogo_inc(args);
	} while (stress_continue(args));

	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	(void)close(fd);
	(void)stress_fs_temp_dir_rm_args(args);
	(void)munmap((void *)page, page_size);

#if defined(SHIM_MADV_FREE)
	if (madv_frees_raced)
		pr_inf("%s: MADV_FREE: %" PRIu64" of %" PRIu64 " were racy\n",
			args->name, madv_frees_raced, madv_frees);
#endif

	if (sigbus_count)
		pr_inf("%s: caught %" PRIu64 " SIGBUS signal%s\n",
			args->name, sigbus_count, sigbus_count == 1 ? "" : "s");
	return EXIT_SUCCESS;
}

static const stress_exercises_t exercises[] = {
#if defined(SHIM_MADV_PAGEOUT)
	STRESS_EX_FEATURE("swap"),
#endif

	STRESS_EX_SYSCALL("madvise"),
	STRESS_EX_SYSCALL("mincore"),
#if defined(_POSIX_MEMLOCK_RANGE) &&	\
    defined(HAVE_MLOCK) &&		\
    (defined(SHIM_MADV_REMOVE) || defined(SHIM_MADV_DONTNEED))
	STRESS_EX_SYSCALL("mlock"),
	STRESS_EX_SYSCALL("munlock"),
#endif
	STRESS_EX_SYSCALL("mmap"),
	STRESS_EX_SYSCALL("munmap"),

#if defined(HAVE_LIB_PTHREAD)
	STRESS_EX_LIBRARY("pthread"),
#endif

	STRESS_EX_END,
};

const stressor_info_t stress_madvise_info = {
	.stressor = stress_madvise,
	.classifier = CLASS_VM | CLASS_OS,
	.opts = opts,
	.help = help,
	.exercises = exercises,
};
#else
const stressor_info_t stress_madvise_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_VM | CLASS_OS,
	.opts = opts,
	.help = help,
	.unimplemented_reason = "built without siglongjmp() or madvise()"
};
#endif
