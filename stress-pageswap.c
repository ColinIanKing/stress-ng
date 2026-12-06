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

#define MIN_PAGESWAP_PAGES	(1)
#define MAX_PAGESWAP_PAGES	(1024 * 1024)
#define DEFAULT_PAGESWAP_PAGES	(65536)

static const stress_help_t help[] = {
	{ NULL,	"pageswap N",       "start N workers that swap pages out and in" },
	{ NULL,	"pageswap-ops N",   "stop after N page swap bogo operations" },
	{ NULL, "pageswap-pages N", "specify maximum number of pages to swap out" },
	{ NULL,	NULL,               NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_pageswap_pages, "pageswap-pages", TYPE_ID_SIZE_T, MIN_PAGESWAP_PAGES, MAX_PAGESWAP_PAGES, NULL },
	END_OPT,
};

typedef struct page_info {
	struct page_info *self;		/* address of page info for verification */
	struct page_info *next;		/* next page in list */
	size_t size;			/* size of page */
} page_info_t;

static int stress_pageswap_supported(const char *name)
{
#if defined(SHIM_MADV_PAGEOUT)
	(void)name;

	return 0;
#else
	pr_inf_skip("%s: stressor will be skipped, madvise MADV_PAGEOUT is not "
		"implemented on this system\n", name);
		return -1;
#endif
}

#if defined(SHIM_MADV_PAGEOUT)

static void stress_pageswap_count_paged_out(void *page, const size_t page_size, double *count)
{
#if defined(HAVE_MINCORE) &&    \
    NEED_GLIBC(2,2,0)
	unsigned char vec[1];
	int ret;

	ret = shim_mincore(page, page_size, vec);
	if ((ret == 0) && ((vec[0] & 0x01) == 0))
		(*count) += 1.0;
#else
	(void)page;
	(void)page_size;
	(void)count;
#endif
}

static void stress_pageswap_unmap(
	stress_args_t *args,
	page_info_t **head,
	double *count,
	int *rc)
{
	page_info_t *pi = *head;
	const bool verify = !!(g_opt_flags & OPT_FLAGS_VERIFY);

	while (pi) {
		page_info_t *next = pi->next;
		const size_t size = pi->size;

		(void)shim_madvise(pi, size, SHIM_MADV_PAGEOUT);
		stress_pageswap_count_paged_out(pi, size, count);
		if (UNLIKELY(verify && (pi->self != pi))) {
			pr_fail("%s: page at %p does not contain expected data\n",
				args->name, (void *)pi);
			*rc = EXIT_FAILURE;
		}
		(void)munmap((void *)pi, size);
		pi = next;
	}
	*head = NULL;
}

/*
 *  stress_pageswap_child()
 *	oomable process that maps pages and force pages them out with
 *	madvise. Once MAX_PAGES pages (or we run out of mappings) occurs
 *	the pages are unmapped - the walking of the list pages them back
 *	in before they are unmapped.
 */
static int stress_pageswap_child(stress_args_t *args, void *context)
{
	const size_t page_size = STRESS_MAXIMUM(args->page_size, sizeof(page_info_t));
	size_t max = 0;
	const size_t pageswap_pages = *(size_t *)context;
	page_info_t *head = NULL;
	double count = 0.0;
	double t;
	double duration;
	double rate;
	int rc = EXIT_SUCCESS;

	t = stress_time_now();
	do {
		page_info_t *pi;

		if ((g_opt_flags & OPT_FLAGS_OOM_AVOID) && stress_memory_low_check(page_size)) {
			stress_pageswap_unmap(args, &head, &count, &rc);
			max = 0;
		}

		pi = (page_info_t *)mmap(NULL, page_size, PROT_READ | PROT_WRITE,
			MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
		if (UNLIKELY(pi == MAP_FAILED)) {
			stress_pageswap_unmap(args, &head, &count, &rc);
			max = 0;
		} else {
			page_info_t *oldhead = head;

			pi->size = page_size;
			pi->next = head;
			pi->self = pi;
			head = pi;

			(void)shim_madvise(pi, pi->size, SHIM_MADV_PAGEOUT);
			if (oldhead)
				(void)shim_madvise(oldhead, oldhead->size, SHIM_MADV_PAGEOUT);

#if defined(SHIM_MADV_POPULATE_READ)
			if (g_opt_flags & OPT_FLAGS_AGGRESSIVE)
				(void)shim_madvise(pi, pi->size, SHIM_MADV_POPULATE_READ);
#endif

			if (UNLIKELY(max++ >= pageswap_pages)) {
				stress_pageswap_unmap(args, &head, &count, &rc);
				max = 0;
			}
			stress_bogo_inc(args);
		}
	} while ((rc == EXIT_SUCCESS) && stress_continue(args));
	duration = stress_time_now() - t;

	stress_pageswap_unmap(args, &head, &count, &rc);

	rate = (count > 0.0) ? duration / count : 0.0;
	if (rate > 0.0)
		stress_metrics_set(args, "microsecs per page swapout",
			rate * 1000000, STRESS_METRIC_HARMONIC_MEAN);

	return rc;
}

/*
 *  stress_pageswap()
 *	stress page swap in and swap out
 */
static int stress_pageswap(stress_args_t *args)
{
	int rc;
	size_t pageswap_pages = DEFAULT_PAGESWAP_PAGES;

	if (!stress_setting_get("pageswap-pages", &pageswap_pages)) {
		if (g_opt_flags & OPT_FLAGS_MAXIMIZE)
			pageswap_pages = MAX_PAGESWAP_PAGES;
		if (g_opt_flags & OPT_FLAGS_MINIMIZE)
			pageswap_pages = MIN_PAGESWAP_PAGES;
	}

	if (stress_instance_zero(args))
		stress_memory_usage_get(args, args->page_size * pageswap_pages, args->page_size * pageswap_pages * args->instances);

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	rc = stress_oomable_child(args, &pageswap_pages, stress_pageswap_child, STRESS_OOMABLE_DROP_CAP);
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	return rc;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("io-read"),
	STRESS_EX_FEATURE("io-wait"),
	STRESS_EX_FEATURE("swap"),

	STRESS_EX_SYSCALL("madvise"),
	STRESS_EX_SYSCALL("mincore"),
	STRESS_EX_SYSCALL("mmap"),
	STRESS_EX_SYSCALL("munmap"),
	STRESS_EX_END,
};

const stressor_info_t stress_pageswap_info = {
	.stressor = stress_pageswap,
	.supported = stress_pageswap_supported,
	.classifier = CLASS_OS | CLASS_VM,
	.verify = VERIFY_OPTIONAL,
	.opts = opts,
	.help = help,
	.exercises = exercises,
};

#else

const stressor_info_t stress_pageswap_info = {
	.stressor = stress_unimplemented,
	.supported = stress_pageswap_supported,
	.classifier = CLASS_OS | CLASS_VM,
	.verify = VERIFY_OPTIONAL,
	.opts = opts,
	.help = help,
	.unimplemented_reason = "built without madvise() MADV_PAGEOUT defined"
};

#endif
