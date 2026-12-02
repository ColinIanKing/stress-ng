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
#include "core-mmap.h"
#include "core-numa.h"
#include "core-out-of-memory.h"

static const stress_help_t help[] = {
	{ NULL,	"mmapmany N",		"start N workers stressing many mmaps and munmaps" },
	{ NULL, "mmapmany-mlock",	"attempt to mlock pages into memory" },
	{ NULL, "mmapmany-numa",	"bind memory mappings to randomly selected NUMA nodes" },
	{ NULL,	"mmapmany-ops N",	"stop after N mmapmany bogo operations" },
	{ NULL, "mmapmany-mappings N",	"perform N mmap mappings" },
	{ NULL,	NULL,		  	NULL }
};

#define MAX_2x4K_MAPPINGS	((((size_t)MAX_MEM_LIMIT) >> 1) >> 12)
#define DEFAULT_MAPPINGS	(256 * 1024)

#if defined(__linux__)
static void stress_mmapmany_read_proc_file(const char *path)
{
	int fd;
	char buf[4096];

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return;
	while (read(fd, buf, sizeof(buf)) > 0) {
		if (UNLIKELY(!stress_continue_flag()))
			break;
	}
	(void)close(fd);
}
#endif

static int stress_mmapmany_child(stress_args_t *args, void *context)
{
	const size_t page_size = args->page_size;
	const size_t default_mappings = (size_t)STRESS_MAXIMUM(sysconf(_SC_MAPPED_FILES), DEFAULT_MAPPINGS);
	size_t mmapmany_mappings = default_mappings;
	size_t mappings_made = 0;
	const size_t max_mappings = (((size_t)MAX_MEM_LIMIT) >> 1) / page_size;
	uint64_t **mappings = NULL;
	const uint64_t pattern0 = stress_mwc64();
	const uint64_t pattern1 = stress_mwc64();
	const size_t offset2pages = (page_size * 2) / sizeof(uint64_t);
	bool mmapmany_mlock = false;
	bool mmapmany_numa = false;
	int rc = EXIT_SUCCESS;
#if defined(HAVE_LINUX_MEMPOLICY_H)
	stress_numa_mask_t *numa_mask = NULL;
	stress_numa_mask_t *numa_nodes = NULL;
#endif
	double mappings_duration = 0.0;
	double mappings_total = 0.0;
	double unmappings_duration = 0.0;
	double rate;

	(void)context;

	(void)stress_setting_get("mmapmany-mlock", &mmapmany_mlock);
	(void)stress_setting_get("mmapmany-numa", &mmapmany_numa);
	(void)stress_setting_get("mmapmany-mappings", &mmapmany_mappings);

	if (mmapmany_mappings > max_mappings) {
		if (stress_instance_zero(args))
			pr_inf("%s: limited to %zu mappings for %zuL page size\n",
				args->name, max_mappings, page_size >> 10);
		mmapmany_mappings = max_mappings;
	}

	mappings = (uint64_t **)calloc(mmapmany_mappings, sizeof(*mappings));
	if (UNLIKELY(!mappings)) {
		pr_fail("%s: malloc of %zu bytes failed%s, out of memory\n",
			args->name, mmapmany_mappings * sizeof(*mappings),
			stress_memory_free_get());
		return EXIT_NO_RESOURCE;
	}

	if (mmapmany_numa) {
#if defined(HAVE_LINUX_MEMPOLICY_H)
		stress_numa_mask_and_node_alloc(args, &numa_nodes,
						&numa_mask, "--mmapmany-numa",
						&mmapmany_numa);
#else
		if (stress_instance_zero(args))
			pr_inf("%s: --mmapmany-numa selected but not supported by this system, disabling option\n",
				args->name);
		mmapmany_numa = false;
#endif
	}

	if (stress_instance_zero(args))
		stress_memory_usage_get(args, mmapmany_mappings * 2 * page_size, mmapmany_mappings * 2 * page_size * args->instances);

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	do {
		size_t i;
		size_t n;
		double t;

		t = stress_time_now();
		for (n = 0; LIKELY(stress_continue_flag() && (n < mmapmany_mappings)); n++) {
			uint64_t *ptr;

			if (UNLIKELY(!stress_continue(args)))
				break;

			ptr = (uint64_t *)mmap(NULL, page_size * 3, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (UNLIKELY(ptr == MAP_FAILED))
				break;
#if defined(HAVE_LINUX_MEMPOLICY_H)
			if (mmapmany_numa)
				stress_numa_randomize_pages(args, numa_nodes, numa_mask, ptr, page_size * 3, page_size);
#endif

			if (mmapmany_mlock)
				(void)shim_mlock(ptr, page_size * 3);
			mappings[n] = ptr;
			*ptr = pattern0 ^ (uint64_t)n;
			ptr += offset2pages;
			*ptr = pattern1 ^ (uint64_t)n;

			if (UNLIKELY(stress_munmap_force((void *)(((uintptr_t)mappings[n]) + page_size), page_size) < 0))
				break;
			stress_bogo_inc(args);
		}
		mappings_duration += (stress_time_now() - t);
		mappings_total += (double)n;

		if (n > mappings_made)
			mappings_made = n;

#if defined(__linux__)
		/* Exercise map traversal */
		stress_mmapmany_read_proc_file("/proc/self/smaps");
		stress_mmapmany_read_proc_file("/proc/self/maps");
#endif

		t = stress_time_now();
		for (i = 0; i < n; i++) {
			uint64_t *ptr;
			uint64_t val;

			ptr = mappings[i];
			val = (uint64_t)i ^ pattern0;
			if (UNLIKELY(*ptr != val)) {
				pr_fail("%s: failed: mapping %zu at %p was %" PRIx64 " and not %" PRIx64 "\n",
					args->name, i, (void *)ptr, *ptr, val);
				rc = EXIT_FAILURE;
			}
			ptr += offset2pages;
			val = (uint64_t)i ^ pattern1;
			if (UNLIKELY(*ptr != val)) {
				pr_fail("%s: failed: mapping %zu at %p was %" PRIx64 " and not %" PRIx64 "\n",
					args->name, i, (void *)ptr, *ptr, val);
				rc = EXIT_FAILURE;
			}

			(void)stress_munmap_force((void *)mappings[i], page_size);
			(void)stress_munmap_force((void *)(((uintptr_t)mappings[i]) + page_size), page_size);
			(void)stress_munmap_force((void *)(((uintptr_t)mappings[i]) + page_size + page_size), page_size);
		}
		unmappings_duration += (stress_time_now() - t);
	} while ((rc == EXIT_SUCCESS) && stress_continue(args));

	rate = (mappings_duration > 0.0) ? mappings_total / mappings_duration : 0.0;
	stress_metrics_set(args, "mmaps per sec", rate, STRESS_METRIC_MAXIMUM);
	rate = (unmappings_duration > 0.0) ? mappings_total / unmappings_duration : 0.0;
	stress_metrics_set(args, "munmaps per sec", rate, STRESS_METRIC_MAXIMUM);
	stress_metrics_set(args, "mappings", (double)mappings_made, STRESS_METRIC_MAXIMUM);
	stress_metrics_set(args, "mappings", (double)mappings_made, STRESS_METRIC_GEOMETRIC_MEAN);

	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

#if defined(HAVE_LINUX_MEMPOLICY_H)
	stress_numa_mask_nodes_free(numa_mask, numa_nodes);
#endif
	free(mappings);
	return rc;
}

/*
 *  stress_mmapmany()
 *	stress mmap with many pages being mapped
 */
static int stress_mmapmany(stress_args_t *args)
{
	return stress_oomable_child(args, NULL, stress_mmapmany_child, STRESS_OOMABLE_NORMAL);
}

static const stress_opt_t opts[] = {
	{ OPT_mmapmany_mlock,    "mmapmany-mlock",    TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_mmapmany_numa,     "mmapmany-numa",     TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_mmapmany_mappings, "mmapmany-mappings", TYPE_ID_SIZE_T, 1, MAX_2x4K_MAPPINGS, NULL },
	END_OPT,
};

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("memory-stalls"),
	STRESS_EX_FEATURE("system-time"),

	STRESS_EX_SYSCALL("mmap"),
	STRESS_EX_SYSCALL("munmap"),

	STRESS_EX_END,
};

const stressor_info_t stress_mmapmany_info = {
	.stressor = stress_mmapmany,
	.classifier = CLASS_VM | CLASS_OS,
	.opts = opts,
	.verify = VERIFY_ALWAYS,
	.help = help,
	.exercises = exercises,
};
