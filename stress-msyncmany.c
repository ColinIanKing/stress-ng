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
#include "core-out-of-memory.h"

#define MMAX_MIN	(1)
#define MMAP_MAX	(256 * 1024)
#define MMAP_DEFAULT	(32 * 1024)

static const stress_help_t help[] = {
	{ NULL,	"msyncmany N",          "start N workers stressing msync on many mapped pages" },
	{ NULL, "msyncmany-mappings N", "specify number of page mappings"  },
	{ NULL,	"msyncmany-ops N",      "stop after N msyncmany bogo operations" },
	{ NULL,	NULL,                   NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_msyncmany_mappings, "msyncmany-mappings", TYPE_ID_SIZE_T, MMAX_MIN, MMAP_MAX, NULL },
	END_OPT,
};

#if defined(HAVE_MSYNC)

static int stress_msyncmany_child(stress_args_t *args, void *context)
{
	const size_t page_size = args->page_size;
	long int sc_mapped_files = sysconf(_SC_MAPPED_FILES);
	uint64_t **mappings;
	int fd = *(int *)context;
	size_t i;
	size_t n;
	uint64_t *mapped = NULL;
	int rc = EXIT_SUCCESS;
	size_t msyncmany_mappings = MMAP_DEFAULT;
	double t_start;
	double duration = 0.0;
	double rate;

	(void)stress_setting_get("msyncmany-mappings", &msyncmany_mappings);

	if (sc_mapped_files < 1) {
		pr_inf_skip("%s: sysconf(_SC_MAPPED_FILES) is %ld, this is too low, skipping stressor\n",
			args->name, sc_mapped_files);
		return EXIT_NO_RESOURCE;
	}
	if (msyncmany_mappings > (size_t)sc_mapped_files) {
		msyncmany_mappings = (size_t)sc_mapped_files;
		if (stress_instance_zero(args))
			pr_inf("%s: limiting mappings to %zu pages based on sysconf(_SC_MAPPED_FILES)\n",
				args->name, msyncmany_mappings);
	}
	mappings = (uint64_t **)calloc(msyncmany_mappings, sizeof(*mappings));
	if (!mappings) {
		pr_fail("%s: calloc of %zu bytes failed%s, out of memory\n",
			args->name, msyncmany_mappings * sizeof(*mappings),
			stress_memory_free_get());
		return EXIT_NO_RESOURCE;
	}

	for (n = 0; LIKELY(stress_continue_flag() && (n < msyncmany_mappings)); n++) {
		uint64_t *ptr;

		if (UNLIKELY(!stress_continue(args)))
			break;
		if ((g_opt_flags & OPT_FLAGS_OOM_AVOID) && stress_memory_low_check(page_size))
			break;

		ptr = (uint64_t *)mmap(NULL, page_size, PROT_READ | PROT_WRITE,
			MAP_SHARED, fd, 0);
		if (UNLIKELY(ptr == MAP_FAILED))
			break;
		if (!mapped)
			mapped = ptr;
		mappings[n] = ptr;
		stress_memory_anon_name_set(ptr, page_size, "msync-rw-page");
	}

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	if (!mapped) {
		pr_inf("%s: no mappings made, out of resources%s\n",
			args->name, stress_memory_free_get());
		rc = EXIT_NO_RESOURCE;
		goto finish;
	}

	do {
		int ret;
		int failed = 0;
		const uint64_t pattern = stress_mwc64();

		*mapped = pattern;

		t_start = stress_time_now();
		ret = msync((void *)mapped, args->page_size, MS_SYNC | MS_INVALIDATE);
		if (UNLIKELY(ret < 0)) {
			pr_fail("%s: msync failed, errno=%d (%s)\n",
				args->name, errno, strerror(errno));
			rc = EXIT_FAILURE;
			break;
		}
		duration += stress_time_now() - t_start;
		for (i = 0; i < n; i++) {
			const uint64_t *ptr = (uint64_t *)mappings[i];

			/* really should never happen */
			if (UNLIKELY(!ptr))
				continue;
			if (UNLIKELY(*ptr != pattern)) {
				pr_fail("%s: failed: mapping %zu at %p contained %" PRIx64 " and not %" PRIx64 "\n",
					args->name, i, (const void *)ptr, *ptr, pattern);
				rc = EXIT_FAILURE;
				failed++;
				if (UNLIKELY(failed >= 5))
					break;
			}
		}
		stress_bogo_inc(args);
	} while (stress_continue(args));

	rate = duration > 0.0 ? (double)stress_bogo_get(args) / duration : 0.0;
	stress_metrics_set(args, "msync() calls per sec", rate, STRESS_METRIC_HARMONIC_MEAN);

finish:
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	for (i = 0; i < n; i++)
		(void)munmap((void *)mappings[i], page_size);

	free(mappings);
	(void)close(fd);
	return rc;
}

/*
 *  stress_msyncmany()
 *	stress mmap with many pages being mapped
 */
static int stress_msyncmany(stress_args_t *args)
{
	int ret;
	int fd;
	char filename[PATH_MAX];

	ret = stress_fs_temp_dir_make_args(args);
        if (ret < 0)
                return stress_exit_status(-ret);

	(void)stress_fs_temp_filename_args(args, filename, sizeof(filename), stress_mwc32());
	fd = open(filename, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
	if (fd < 0) {
		pr_inf_skip("%s: open '%s' failed, skipping stressor\n", args->name, filename);
		(void)stress_fs_temp_dir_rm_args(args);
		return EXIT_NO_RESOURCE;
	}
	(void)shim_unlink(filename);

	ret = shim_fallocate(fd, 0, 0, (off_t)args->page_size);
	if (ret < 0) {
		pr_inf_skip("%s: cannot allocate data for file '%s', skipping stressor\n", args->name, filename);
		(void)stress_fs_temp_dir_rm_args(args);
		(void)close(fd);
		return EXIT_NO_RESOURCE;
	}
	ret = stress_oomable_child(args, (void *)&fd, stress_msyncmany_child, STRESS_OOMABLE_NORMAL);
	(void)close(fd);
	(void)stress_fs_temp_dir_rm_args(args);

	return ret;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("d-cache-miss"),
	STRESS_EX_FEATURE("io-wait"),
	STRESS_EX_FEATURE("kmem-cache-alloc"),
	STRESS_EX_FEATURE("page-faults-minor"),

	STRESS_EX_SYSCALL("msync"),
	STRESS_EX_END,
};

const stressor_info_t stress_msyncmany_info = {
	.stressor = stress_msyncmany,
	.classifier = CLASS_VM | CLASS_OS,
	.verify = VERIFY_ALWAYS,
	.help = help,
	.opts = opts,
	.exercises = exercises,
};
#else
const stressor_info_t stress_msyncmany_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_VM | CLASS_OS,
	.verify = VERIFY_ALWAYS,
	.help = help,
	.opts = opts,
	.unimplemented_reason = "built without msync() system call support"
};
#endif
