/*
 * Copyright (C) 2018-2021 Canonical, Ltd.
 * Copyright (C) 2021-2026 Colin Ian King.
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
#include "core-affinity.h"
#include "core-arch.h"
#include "core-asm-x86.h"
#include "core-builtin.h"
#include "core-cpu-cache.h"
#include "core-mmap.h"
#include "core-numa.h"
#include "core-pthread.h"

static const stress_help_t help[] = {
	{ NULL,	"mcontend N",	  "start N workers that produce memory contention" },
	{ NULL, "mcontend-numa",  "bind memory mappings to randomly selected NUMA nodes" },
	{ NULL,	"mcontend-ops N", "stop memory contention workers after N bogo-ops" },
	{ NULL,	NULL,		  NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_mcontend_numa, "mcontend-numa", TYPE_ID_BOOL, 0, 1, NULL },
	END_OPT,
};


#if defined(HAVE_LIB_PTHREAD)

static sigset_t set;

#define MAX_READ_THREADS	(4)
#define MAX_MAPPINGS		(2)

#if defined(HAVE_SCHED_SETAFFINITY)
static uint32_t n_cpus;
static uint32_t *cpus;
#endif

/*
 *  stress_mcontend_page_write_sync()
 *	write a whole page of zeros to the backing file and
 *	ensure it is sync'd to disc for mmap'ing to avoid any
 *	bus errors on the mmap.
 */
static int stress_mcontend_page_write_sync(const int fd, const size_t page_size)
{
	char ALIGN64 buffer[256];
	size_t n = 0;

	(void)shim_memset(buffer, 0, sizeof(buffer));

	while (n < page_size) {
		ssize_t rc;

		rc = write(fd, buffer, sizeof(buffer));
		if (rc < (ssize_t)sizeof(buffer))
			return (int)rc;
		n += (size_t)rc;
	}
	shim_sync();

	return 0;
}

/*
 *  stress_mcontend_read64()
 *	read 64 bytes using 64 bit reads
 */
static inline OPTIMIZE3 void stress_mcontend_read64(uint64_t *data)
{
	register uint64_t v;
	const volatile uint64_t *vdata = data;

	shim_builtin_prefetch(data);
	v = vdata[0];
	(void)v;
	stress_asm_mb();
	v = vdata[1];
	(void)v;
	stress_asm_mb();
	v = vdata[2];
	(void)v;
	stress_asm_mb();
	v = vdata[3];
	(void)v;
	stress_asm_mb();
	v = vdata[4];
	(void)v;
	stress_asm_mb();
	v = vdata[5];
	(void)v;
	stress_asm_mb();
	v = vdata[6];
	(void)v;
	stress_asm_mb();
	v = vdata[7];
	(void)v;
	stress_asm_mb();
}

#if defined(HAVE_ASM_X86_LFENCE)
/*
 *  stress_mcontend_read64()
 *	read 64 bytes using lfences and 64 bit reads
 */
static inline OPTIMIZE3 void stress_mcontend_read64_lfence(uint64_t *data)
{
	register uint64_t v;
	const volatile uint64_t *vdata = data;

	v = vdata[0];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[1];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[2];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[3];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[4];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[5];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[6];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
	v = vdata[7];
	(void)v;
	stress_asm_x86_lfence();
	stress_asm_mb();
}
#else
static inline void stress_mcontend_read64_lfence(uint64_t *data)
{
	(void)data;
}
#endif

/*
 *  stress_mcontend_exercise()
 *	perform orderly memory writes
 */
static inline OPTIMIZE3 void stress_mcontend_exercise(const stress_pthread_args_t *pa)
{
	uint64_t **mappings = (uint64_t **)pa->data;
	volatile uint64_t *vdata0 = mappings[0];
	volatile uint64_t *vdata1 = mappings[1];
	uint64_t *data0 = mappings[0];
	uint64_t *data1 = mappings[1];
	register int i;

	for (i = 0; i < 1024; i++) {
		vdata0[0] = (uint64_t)i;
		stress_asm_mb();
		vdata1[0] = (uint64_t)i;
		stress_asm_mb();
		vdata0[1] = (uint64_t)i;
		stress_asm_mb();
		vdata1[1] = (uint64_t)i;
		stress_asm_mb();
		vdata0[2] = (uint64_t)i;
		stress_asm_mb();
		vdata1[2] = (uint64_t)i;
		stress_asm_mb();
		vdata0[3] = (uint64_t)i;
		stress_asm_mb();
		vdata1[3] = (uint64_t)i;
		stress_asm_mb();
		vdata0[4] = (uint64_t)i;
		stress_asm_mb();
		vdata1[4] = (uint64_t)i;
		stress_asm_mb();
		vdata0[5] = (uint64_t)i;
		stress_asm_mb();
		vdata1[5] = (uint64_t)i;
		stress_asm_mb();
		vdata0[6] = (uint64_t)i;
		stress_asm_mb();
		vdata1[6] = (uint64_t)i;
		stress_asm_mb();
		vdata0[7] = (uint64_t)i;
		stress_asm_mb();
		vdata1[7] = (uint64_t)i;
		stress_asm_mb();
		stress_mcontend_read64(data0);
		stress_asm_mb();
		stress_mcontend_read64(data1);
		stress_asm_mb();
		stress_mcontend_read64_lfence(data0);
		stress_asm_mb();
		stress_mcontend_read64_lfence(data1);
		stress_asm_mb();
	}

	for (i = 0; i < 1024; i++) {
		vdata0[0] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[0] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[1] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[1] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[2] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[2] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[3] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[3] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[4] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[4] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[5] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[5] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[6] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[6] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata0[7] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		vdata1[7] = (uint64_t)i;
		shim_mfence();
		stress_asm_mb();
		stress_mcontend_read64(data0);
		stress_asm_mb();
		stress_mcontend_read64(data1);
		stress_asm_mb();
	}

	for (i = 0; i < 1024; i++) {
		vdata0[0] = (uint64_t)i;
		stress_asm_mb();
		vdata1[0] = (uint64_t)i;
		stress_asm_mb();
		vdata0[1] = (uint64_t)i;
		stress_asm_mb();
		vdata1[1] = (uint64_t)i;
		stress_asm_mb();
		vdata0[2] = (uint64_t)i;
		stress_asm_mb();
		vdata1[2] = (uint64_t)i;
		stress_asm_mb();
		vdata0[3] = (uint64_t)i;
		stress_asm_mb();
		vdata1[3] = (uint64_t)i;
		stress_asm_mb();
		vdata0[4] = (uint64_t)i;
		stress_asm_mb();
		vdata1[4] = (uint64_t)i;
		stress_asm_mb();
		vdata0[5] = (uint64_t)i;
		stress_asm_mb();
		vdata1[5] = (uint64_t)i;
		stress_asm_mb();
		vdata0[6] = (uint64_t)i;
		stress_asm_mb();
		vdata1[6] = (uint64_t)i;
		stress_asm_mb();
		vdata0[7] = (uint64_t)i;
		stress_asm_mb();
		vdata1[7] = (uint64_t)i;
		stress_asm_mb();
		shim_clflush(data0);
		stress_asm_mb();
		shim_clflush(data1);
		stress_asm_mb();
		stress_mcontend_read64(data0);
		stress_asm_mb();
		stress_mcontend_read64(data1);
		stress_asm_mb();
	}

#if defined(STRESS_ARCH_X86) &&	\
    defined(HAVE_ASM_X86_PAUSE)
	for (i = 0; i < 1024; i++) {
		vdata0[0] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[0] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[1] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[1] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[2] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[2] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[3] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[3] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[4] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[4] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[5] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[5] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[6] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[6] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata0[7] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		vdata1[7] = (uint64_t)i;
		stress_asm_x86_pause();
		stress_asm_mb();
		stress_mcontend_read64(data0);
		stress_asm_mb();
		stress_mcontend_read64(data1);
		stress_asm_mb();
	}
#endif
	for (i = 0; i < 1024; i++) {
		vdata0[0] = (uint64_t)i;
		stress_asm_mb();
		vdata1[0] = (uint64_t)i;
		stress_asm_mb();
		vdata0[1] = (uint64_t)i;
		stress_asm_mb();
		vdata1[1] = (uint64_t)i;
		stress_asm_mb();
		vdata0[2] = (uint64_t)i;
		stress_asm_mb();
		vdata1[2] = (uint64_t)i;
		stress_asm_mb();
		vdata0[3] = (uint64_t)i;
		stress_asm_mb();
		vdata1[3] = (uint64_t)i;
		stress_asm_mb();
		vdata0[4] = (uint64_t)i;
		stress_asm_mb();
		vdata1[4] = (uint64_t)i;
		stress_asm_mb();
		vdata0[5] = (uint64_t)i;
		stress_asm_mb();
		vdata1[5] = (uint64_t)i;
		stress_asm_mb();
		vdata0[6] = (uint64_t)i;
		stress_asm_mb();
		vdata1[6] = (uint64_t)i;
		stress_asm_mb();
		vdata0[7] = (uint64_t)i;
		stress_asm_mb();
		vdata1[7] = (uint64_t)i;
		stress_asm_mb();
		stress_mcontend_read64(data0);
		stress_asm_mb();
		stress_mcontend_read64(data1);
		stress_asm_mb();
	}
	(void)stress_cpu_cache_data_flush((void *)data0, 64);
	(void)stress_cpu_cache_data_flush((void *)data1, 64);
}

/*
 *  stress_mcontend_thread
 */
static void *stress_mcontend_thread(void *arg)
{
	const stress_pthread_args_t *pa = (const stress_pthread_args_t *)arg;

	/*
	 *  Block all signals, let controlling thread
	 *  handle these
	 */
	(void)sigprocmask(SIG_BLOCK, &set, NULL);

	stress_random_small_sleep();

	while (LIKELY(stress_continue_flag())) {
		stress_mcontend_exercise(pa);

#if defined(HAVE_SCHED_SETAFFINITY)
		if (n_cpus > 0) {
			cpu_set_t mask;
			const uint32_t cpu = cpus[stress_mwc32modn(n_cpus)];

			CPU_ZERO(&mask);
			CPU_SET(cpu, &mask);
			(void)sched_setaffinity(0, sizeof(mask), &mask);
		}
#endif
	}

	return &g_nowt;
}

/*
 *  stress_mcontend
 *	memory contention stress
 */
static int stress_mcontend(stress_args_t *args)
{
	size_t i;
	const size_t page_size = args->page_size;
	pthread_t pthreads[MAX_READ_THREADS];
	int ret[MAX_READ_THREADS];
	void *data[MAX_MAPPINGS];
	char filename[PATH_MAX];
	stress_pthread_args_t pa;
	bool mcontend_numa = false;
	int fd;
	int rc;
#if defined(HAVE_LINUX_MEMPOLICY_H)
	stress_numa_mask_t *numa_mask = NULL;
	stress_numa_mask_t *numa_nodes = NULL;
#endif

	(void)stress_setting_get("mcontend-numa", &mcontend_numa);

#if defined(HAVE_SCHED_SETAFFINITY)
	n_cpus = stress_affinity_cpus_get(&cpus, true);
#endif

	rc = stress_fs_temp_dir_make_args(args);
	if (rc < 0) {
#if defined(HAVE_SCHED_SETAFFINITY)
		stress_affinity_cpus_free(&cpus);
#endif
		return stress_exit_status(-rc);
	}
	(void)stress_fs_temp_filename_args(args,
		filename, sizeof(filename), stress_mwc32());

	fd = open(filename, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
	if (fd < 0) {
		pr_inf("%s: open '%s' failed, errno=%d (%s)\n",
			args->name, filename, errno, strerror(errno));
		(void)shim_unlink(filename);
		(void)stress_fs_temp_dir_rm_args(args);
#if defined(HAVE_SCHED_SETAFFINITY)
		stress_affinity_cpus_free(&cpus);
#endif
		return EXIT_NO_RESOURCE;
	}
	(void)shim_unlink(filename);

	rc = stress_mcontend_page_write_sync(fd, page_size);
	if (rc < 0) {
		pr_inf("%s: mmap backing file write failed, errno=%d (%s)\n",
			args->name, errno, strerror(errno));
		(void)close(fd);
		(void)stress_fs_temp_dir_rm_args(args);
#if defined(HAVE_SCHED_SETAFFINITY)
		stress_affinity_cpus_free(&cpus);
#endif
		return EXIT_NO_RESOURCE;

	}

	pa.args = args;
	/*
	 *  Get two different mappings of the same physical page
	 *  just to make things more interesting
	 */
	data[0] = stress_mmap_populate(NULL, page_size, PROT_READ | PROT_WRITE,
			MAP_PRIVATE, fd, 0);
	if (data[0] == MAP_FAILED) {
		pr_inf("%s: mmap of %zu bytes failed%s, errno=%d (%s)\n",
			args->name, page_size, stress_memory_free_get(),
			errno, strerror(errno));
		(void)close(fd);
		(void)stress_fs_temp_dir_rm_args(args);
#if defined(HAVE_SCHED_SETAFFINITY)
		stress_affinity_cpus_free(&cpus);
#endif
		return EXIT_NO_RESOURCE;
	}
	data[1] = stress_mmap_populate(NULL, page_size , PROT_READ | PROT_WRITE,
			MAP_PRIVATE, fd, 0);
	if (data[1] == MAP_FAILED) {
		pr_inf("%s: mmap of %zu bytes failed%s, errno=%d (%s)\n",
			args->name, page_size, stress_memory_free_get(),
			errno, strerror(errno));
		(void)munmap(data[0], page_size);
		(void)close(fd);
		(void)stress_fs_temp_dir_rm_args(args);
#if defined(HAVE_SCHED_SETAFFINITY)
		stress_affinity_cpus_free(&cpus);
#endif
		return EXIT_NO_RESOURCE;
	}
	(void)close(fd);

	if (mcontend_numa) {
#if defined(HAVE_LINUX_MEMPOLICY_H)
		stress_numa_mask_and_node_alloc(args, &numa_nodes, &numa_mask,
						"--mcontend-numa", &mcontend_numa);
#else
		pr_inf_once("%s: --mcontend-numa selected but not supported by this system, disabling option\n",
			args->name);
		mcontend_numa = false;
#endif
	}

#if defined(HAVE_LINUX_MEMPOLICY_H)
	if (mcontend_numa && numa_mask && numa_nodes) {
		if (stress_numa_mask_nodes_get(numa_nodes) > 0) {
			stress_numa_randomize_pages(args, numa_nodes, numa_mask, data[0], page_size, page_size);
			stress_numa_randomize_pages(args, numa_nodes, numa_mask, data[1], page_size, page_size);
		}
		stress_numa_mask_free(numa_nodes);
		stress_numa_mask_free(numa_mask);
	}
#endif
	(void)shim_mlock(data[0], page_size);
	(void)shim_mlock(data[1], page_size);

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	pa.data = data;
	for (i = 0; i < MAX_READ_THREADS; i++) {
		ret[i] = pthread_create(&pthreads[i], NULL,
				stress_mcontend_thread, &pa);
	}

	do {
		stress_mcontend_exercise(&pa);
#if defined(HAVE_MSYNC)
		(void)msync(data[0], page_size, MS_ASYNC);
		(void)msync(data[1], page_size, MS_ASYNC);
#endif
		stress_bogo_inc(args);
	} while (stress_continue(args));


	for (i = 0; i < MAX_READ_THREADS; i++) {
		if (ret[i] == 0)
			(void)pthread_join(pthreads[i], NULL);
	}

	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	(void)munmap(data[0], page_size);
	(void)munmap(data[1], page_size);

	(void)stress_fs_temp_dir_rm_args(args);
#if defined(HAVE_SCHED_SETAFFINITY)
	stress_affinity_cpus_free(&cpus);
#endif

	return EXIT_SUCCESS;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("chaotic-load"),
	STRESS_EX_FEATURE("load-average"),
	STRESS_EX_FEATURE("memory-bus"),

#if defined(HAVE_SCHED_SETAFFINITY)
	STRESS_EX_SYSCALL("sched_affinity"),
#endif
	STRESS_EX_SYSCALL("msync"),

#if defined(HAVE_LIB_PTHREAD)
	STRESS_EX_LIBRARY("pthread"),
#endif

	STRESS_EX_END,
};

const stressor_info_t stress_mcontend_info = {
	.stressor = stress_mcontend,
	.classifier = CLASS_MEMORY,
	.opts = opts,
	.help = help,
	.exercises = exercises,
};
#else
const stressor_info_t stress_mcontend_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_MEMORY,
	.opts = opts,
	.help = help,
	.unimplemented_reason = "built without pthread support"
};
#endif
