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
#include "core-mmap.h"
#include "core-out-of-memory.h"

#define MIN_MSYNC_BYTES		(1 * STRESS_MB)  /* MUST NOT BE page size or less! */
#define MAX_MSYNC_BYTES		(MAX_FILE_LIMIT)
#define DEFAULT_MSYNC_BYTES	(256 * STRESS_MB)

#if defined(HAVE_MSYNC) &&	\
    defined(HAVE_SIGLONGJMP)

static sigjmp_buf jmp_env;
static uint64_t sigbus_count;
#endif

static const stress_help_t help[] = {
	{ NULL,	"msync N",	 "start N workers syncing mmap'd data with msync" },
	{ NULL,	"msync-bytes N", "size of file and memory mapped region to msync" },
	{ NULL,	"msync-ops N",	 "stop msync workers after N bogo msyncs" },
	{ NULL,	NULL,		 NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_msync_bytes, "msync-bytes", TYPE_ID_UINT64_BYTES_FS, MIN_MSYNC_BYTES, MAX_MSYNC_BYTES, NULL },
	END_OPT,
};

#if defined(HAVE_MSYNC) &&	\
    defined(HAVE_SIGLONGJMP)
/*
 *  stress_page_check()
 *	check if mmap'd data is sane, sz is a page size
 *	check in 64 bit byte chunks
 */
static int OPTIMIZE3 stress_page_check(
	const uint64_t *buf,
	const uint8_t val,
	const size_t sz)
{
#if defined(__FreeBSD__)
	(void)buf;
	(void)val;
	(void)sz;
#else
	uint16_t val16 = (uint16_t)((uint16_t)val << 8) | val;
	uint32_t val32 = (uint32_t)val16 << 16 | val16;
	register uint64_t val64 = (uint64_t)val32 << 32 | val32;
	register const uint64_t *bufend = (const uint64_t *)((uintptr_t)buf + sz);

	while (buf < bufend) {
		if (UNLIKELY(*(buf++) != val64))
			return -1;
		if (UNLIKELY(*(buf++) != val64))
			return -1;
		if (UNLIKELY(*(buf++) != val64))
			return -1;
		if (UNLIKELY(*(buf++) != val64))
			return -1;
	}
#endif
	return 0;
}

/*
 *  stress_sigbus_handler()
 *     SIGBUS handler
 */
static void MLOCKED_TEXT NORETURN stress_sigbus_handler(int signum)
{
	sigbus_count++;

	stress_signal_siglongjmp(signum, jmp_env, 1);
}

/*
 *  stress_msync()
 *	stress msync
 */
static int stress_msync(stress_args_t *args)
{
	uint64_t * CLOBBERED buf = NULL;
	uint64_t *data = NULL;
	const size_t page_size = args->page_size;
	const size_t min_size = 2 * page_size;
	uint64_t msync_bytes;
	uint64_t msync_bytes_total = DEFAULT_MSYNC_BYTES;
	CLOBBERED uint64_t sz;
	ssize_t ret;
	CLOBBERED ssize_t rc = EXIT_SUCCESS;
	CLOBBERED int fd = -1;
	char filename[PATH_MAX];

	ret = sigsetjmp(jmp_env, 1);
	if (ret) {
		pr_fail("%s: sigsetjmp failed\n", args->name);
		return EXIT_FAILURE;
	}
	if (stress_signal_handler(args->name, SIGBUS, stress_sigbus_handler, NULL) < 0)
		return EXIT_FAILURE;

	if (!stress_setting_get("msync-bytes", &msync_bytes_total)) {
		if (g_opt_flags & OPT_FLAGS_MAXIMIZE)
			msync_bytes_total = MAXIMIZED_FILE_SIZE;
		if (g_opt_flags & OPT_FLAGS_MINIMIZE)
			msync_bytes_total = MIN_MSYNC_BYTES;
	}
	if (msync_bytes_total < MIN_MSYNC_BYTES) {
		msync_bytes_total = MIN_MSYNC_BYTES;
		if (stress_instance_zero(args))
			pr_inf("%s: --msync-bytes too small, using %" PRIu64 " instead\n",
				args->name, msync_bytes_total);
	}
	if (msync_bytes_total > MAX_MSYNC_BYTES) {
		msync_bytes_total = MAX_MSYNC_BYTES;
		if (stress_instance_zero(args))
			pr_inf("%s: --msync-bytes too large, using %" PRIu64 " instead\n",
				args->name, msync_bytes_total);
	}

	msync_bytes = msync_bytes_total / args->instances;
	if (msync_bytes < MIN_MSYNC_BYTES)
		msync_bytes = MIN_MSYNC_BYTES;
	if (msync_bytes < page_size)
		msync_bytes = page_size;
	if (stress_instance_zero(args))
		stress_memory_usage_get(args, msync_bytes, msync_bytes_total);
	sz = msync_bytes & ~(page_size - 1);
	if (sz < (uint64_t)min_size)
		sz = (uint64_t)min_size;

	/* Make sure this is killable by OOM killer */
	stress_set_oom_adjustment(args, true);

	rc = stress_fs_temp_dir_make_args(args);
	if (rc < 0)
		return stress_exit_status((int)-rc);

	(void)stress_fs_temp_filename_args(args,
		filename, sizeof(filename), stress_mwc32());

	if ((fd = open(filename, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR)) < 0) {
		rc = stress_exit_status(errno);
		pr_fail("%s: open '%s' failed, errno=%d (%s)\n",
			args->name, filename, errno, strerror(errno));
		(void)shim_unlink(filename);
		(void)stress_fs_temp_dir_rm_args(args);

		return (int)rc;
	}
	(void)shim_unlink(filename);

	if (ftruncate(fd, (off_t)sz) < 0) {
		pr_err("%s: ftruncate failed, errno=%d (%s)\n",
			args->name, errno, strerror(errno));
		(void)close(fd);
		(void)stress_fs_temp_dir_rm_args(args);

		return EXIT_FAILURE;
	}

	buf = (uint64_t *)stress_mmap_populate(NULL, sz,
		PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (buf == MAP_FAILED) {
		pr_err("%s: mmap memory of size %" PRIu64 " bytes failed%s, errno=%d (%s)\n",
			args->name, sz,
			stress_memory_free_get(), errno, strerror(errno));
		rc = EXIT_NO_RESOURCE;
		goto err;
	}
	data = (uint64_t *)stress_mmap_populate(NULL, page_size,
		PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (data == MAP_FAILED) {
		pr_err("%s: mmap memory of size %zu bytes failed%s, errno=%d (%s)\n",
			args->name, page_size,
			stress_memory_free_get(), errno, strerror(errno));
		rc = EXIT_NO_RESOURCE;
		goto err_unmap;
	}
	stress_memory_anon_name_set(data, page_size, "read-buffer");

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	do {
		off_t offset;
		uint8_t val;
		void *ptr;

		ret = sigsetjmp(jmp_env, 1);
		if (ret) {
			/* Try again */
			continue;
		}
		/*
		 *  Change data in memory, msync to disk
		 */
		offset = (off_t)stress_mwc64modn(sz - page_size) & ~((off_t)page_size - 1);
		ptr = (void *)((uint8_t *)buf + offset);
		val = stress_mwc8();

		(void)shim_memset(ptr, val, page_size);
		ret = shim_msync(ptr, page_size, MS_SYNC);
		if (UNLIKELY(ret < 0)) {
			pr_fail("%s: msync MS_SYNC on "
				"offset %" PRIdMAX " failed, errno=%d (%s)\n",
				args->name, (intmax_t)offset, errno,
				strerror(errno));
			goto do_invalidate;
		}
		ret = lseek(fd, offset, SEEK_SET);
		if (UNLIKELY(ret == (off_t)-1)) {
			pr_err("%s: cannot seek to offset %" PRIdMAX ", "
				"errno=%d (%s)\n",
				args->name, (intmax_t)offset, errno,
				strerror(errno));
			rc = EXIT_NO_RESOURCE;
			break;
		}
		ret = read(fd, data, page_size);
		if (UNLIKELY(ret < (ssize_t)page_size)) {
			pr_fail("%s: read failed, errno=%d (%s)\n",
				args->name, errno, strerror(errno));
			goto do_invalidate;
		}
		if (UNLIKELY(stress_page_check(data, val, page_size) < 0)) {
			pr_fail("%s: msync'd data in file different "
				"to data in memory\n", args->name);
		}

do_invalidate:
		/*
		 *  Now change data on disc, msync invalidate
		 */
		offset = (off_t)stress_mwc64modn(sz - page_size) & ~((off_t)page_size - 1);
		ptr = (void *)((uint8_t *)buf + offset);
		val = stress_mwc8();

		(void)shim_memset(ptr, val, page_size);

		ret = lseek(fd, offset, SEEK_SET);
		if (UNLIKELY(ret == (off_t)-1)) {
			pr_err("%s: cannot seek to offset %" PRIdMAX ", errno=%d (%s)\n",
				args->name, (intmax_t)offset, errno,
				strerror(errno));
			rc = EXIT_NO_RESOURCE;
			break;
		}
		ret = read(fd, data, page_size);
		if (UNLIKELY(ret < (ssize_t)page_size)) {
			pr_fail("%s: read failed, errno=%d (%s)\n",
				args->name, errno, strerror(errno));
			goto do_next;
		}
		ret = shim_msync(ptr, page_size, MS_INVALIDATE);
		if (UNLIKELY(ret < 0)) {
			pr_fail("%s: msync MS_INVALIDATE on "
				"offset %" PRIdMAX " failed, errno=%d (%s)\n",
				args->name, (intmax_t)offset, errno,
				strerror(errno));
			goto do_next;
		}
		if (UNLIKELY(stress_page_check((uint64_t *)ptr, val, page_size) < 0)) {
			pr_fail("%s: msync'd data in memory "
				"different to data in file\n", args->name);
		}

		/* Exercise invalid msync flags */
		VOID_RET(int, shim_msync(ptr, page_size, MS_ASYNC | MS_SYNC));
		VOID_RET(int, shim_msync(ptr, page_size, stress_invalid_int()));

		/* Exercise invalid address wrap-around */
		VOID_RET(int, shim_msync((void *)(~(uintptr_t)0 & ~(page_size - 1)),
				page_size << 1, MS_ASYNC));

		/* Exercise start == end no-op msync */
		VOID_RET(int, shim_msync(ptr, 0, MS_ASYNC));

#if defined(HAVE_MLOCK) &&	\
    defined(MS_INVALIDATE)
		/* Force EBUSY when invalidating on a locked page */
		ret = shim_mlock(ptr, page_size);
		if (LIKELY(ret == 0)) {
			VOID_RET(int, shim_msync(ptr, page_size, MS_INVALIDATE));
			VOID_RET(int, shim_munlock(ptr, page_size));
		}
#endif

do_next:
		stress_bogo_inc(args);
	} while (stress_continue(args));


	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	(void)munmap((void *)data, page_size);
err_unmap:
	(void)munmap((void *)buf, sz);
err:
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);
	(void)close(fd);
	(void)stress_fs_temp_dir_rm_args(args);

	if (sigbus_count)
		pr_inf("%s: caught %" PRIu64 " SIGBUS signals\n",
			args->name, sigbus_count);
	return (int)rc;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("io-wait"),
	STRESS_EX_FEATURE("io-write"),

	STRESS_EX_SYSCALL("msync"),
	STRESS_EX_END,
};

const stressor_info_t stress_msync_info = {
	.stressor = stress_msync,
	.classifier = CLASS_VM | CLASS_OS,
	.opts = opts,
	.verify = VERIFY_ALWAYS,
	.help = help,
	.exercises = exercises,
};
#else
const stressor_info_t stress_msync_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_VM | CLASS_OS,
	.opts = opts,
	.verify = VERIFY_ALWAYS,
	.help = help,
	.unimplemented_reason = "built without msync() or siglongjmp()"
};
#endif
