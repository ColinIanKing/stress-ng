/*
 * Copyright (C) 2013-2021 Canonical, Ltd.
 * Copyright (C) 2021-2026 Colin Ian King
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
#include "core-arch.h"
#include "core-builtin.h"
#include "core-mmap.h"
#include "core-numa.h"

#if defined(HAVE_LINUX_MEMPOLICY_H) &&  \
    defined(__NR_mbind)
#include <linux/mempolicy.h>
#define HAVE_NUMA_LOCKBUS	(1)
#endif

#if defined(HAVE_LIB_RT) &&		\
    defined(HAVE_TIMER_T) &&		\
    defined(HAVE_TIMER_CREATE) &&	\
    defined(HAVE_TIMER_DELETE) &&	\
    defined(HAVE_TIMER_GETOVERRUN) &&	\
    defined(HAVE_TIMER_SETTIME)
#include <time.h>
#define HAVE_TIMER_FUNCS
#endif

#define MIN_LOCKBUS_BYTES	(64 * STRESS_KB)
#define MAX_LOCKBUS_BYTES	(MAX_MEM_LIMIT)
#define DEFAULT_LOCKBUS_BYTES	(16 * STRESS_MB)

static const stress_help_t help[] = {
	{ NULL,	"lockbus N",	 	"start N workers locking a memory increment" },
	{ NULL, "lockbus-bytes N",	"size of lockbus memory region" },
	{ NULL, "lockbus-nosplit",	"disable split locks" },
	{ NULL,	"lockbus-ops N", 	"stop after N lockbus bogo operations" },
	{ NULL, NULL,			NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_lockbus_bytes,   "lockbus-bytes",   TYPE_ID_SIZE_T_BYTES_VM, MIN_LOCKBUS_BYTES, MAX_LOCKBUS_BYTES, NULL },
	{ OPT_lockbus_nosplit, "lockbus-nosplit", TYPE_ID_BOOL, 0, 1, NULL },
	END_OPT,
};

#if (defined(HAVE_SIGLONGJMP) &&			\
     ((defined(HAVE_COMPILER_GCC_OR_MUSL) ||		\
       defined(HAVE_COMPILER_CLANG) ||			\
       defined(HAVE_COMPILER_ICC) ||			\
       defined(HAVE_COMPILER_ICX) ||			\
       defined(HAVE_COMPILER_TCC)) &&			\
       defined(STRESS_ARCH_X86)) ||			\
     (defined(HAVE_COMPILER_GCC_OR_MUSL) && 		\
      (defined(HAVE_ATOMIC_ADD_FETCH) ||		\
       defined(HAVE_ATOMIC_FETCH_ADD)) &&		\
      defined(__ATOMIC_SEQ_CST) &&			\
      NEED_GNUC(4,7,0) && 				\
      (defined(STRESS_ARCH_ALPHA) ||			\
       defined(STRESS_ARCH_ARM) ||			\
       defined(STRESS_ARCH_HPPA) ||			\
       defined(STRESS_ARCH_M68K) ||			\
       defined(STRESS_ARCH_MIPS) ||			\
       defined(STRESS_ARCH_PPC64) ||			\
       defined(STRESS_ARCH_PPC) ||			\
       defined(STRESS_ARCH_RISCV) ||			\
       defined(STRESS_ARCH_S390) ||			\
       defined(STRESS_ARCH_SH4) ||			\
       defined(STRESS_ARCH_SPARC)) ))

#if defined(HAVE_ATOMIC_ADD_FETCH)
#define MEM_LOCK(ptr, inc)				\
do {							\
	 __atomic_add_fetch(ptr, inc, __ATOMIC_SEQ_CST);\
} while (0)
#elif defined(HAVE_ATOMIC_FETCH_ADD)
#define MEM_LOCK(ptr, inc)				\
do {							\
	 __atomic_fetch_add(ptr, inc, __ATOMIC_SEQ_CST);\
} while (0)
#else
#define MEM_LOCK(ptr, inc)				\
do {							\
	__asm__ __volatile__("lock addl %1,%0" :	\
			     "+m" (*ptr) :		\
			     "ir" (inc));		\
} while (0)
#endif

#define CHUNK_SIZE		(64 * 4)

#if defined(HAVE_SYNC_BOOL_COMPARE_AND_SWAP)
/* basically locked cmpxchg */
#define SYNC_BOOL_COMPARE_AND_SWAP(ptr, old_val, new_val) 	\
do {								\
	__sync_bool_compare_and_swap(ptr, old_val, new_val);	\
} while (0)
#else
/* no-op */
#define SYNC_BOOL_COMPARE_AND_SWAP(ptr, old_val, new_val)	\
do {								\
	(void)ptr;						\
	(void)old_val;						\
	(void)new_val;						\
} while (0)
#endif

#define MEM_LOCK_AND_INC(ptr, inc)		\
do {						\
	MEM_LOCK(ptr, inc);			\
	ptr++;					\
} while (0)

#define MEM_LOCK_AND_INCx8(ptr, inc)		\
do {						\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
	MEM_LOCK_AND_INC(ptr, inc);		\
} while (0)

#define MEM_LOCKx8(ptr)				\
do {						\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
	MEM_LOCK(ptr, 0);			\
} while (0)

static sigjmp_buf jmp_env;
static bool do_misaligned;
#if defined(STRESS_ARCH_X86)
static bool do_splitlock;
#endif
static bool do_sigill;
static uint32_t *shared_buffer = (uint32_t *)MAP_FAILED;
static size_t lockbus_bytes = (size_t)DEFAULT_LOCKBUS_BYTES;
static size_t lockbus_buffer_size = (size_t)(DEFAULT_LOCKBUS_BYTES >> 1);

static void stress_lockbus_init(const uint32_t instances)
{
	const size_t pages2_size = stress_memory_page_size_get() << 1;

	(void)instances;

	lockbus_bytes = DEFAULT_LOCKBUS_BYTES;
	(void)stress_setting_get("lockbus-bytes", &lockbus_bytes);

	lockbus_bytes = (lockbus_bytes + pages2_size - 1) & ~(pages2_size - 1);
	lockbus_buffer_size = lockbus_bytes >> 1;

	shared_buffer = (uint32_t *)stress_mmap_populate(NULL, lockbus_buffer_size,
		PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
	if (shared_buffer != MAP_FAILED)
		stress_memory_anon_name_set(shared_buffer, lockbus_buffer_size, "lockbus-shared-data");
}

static void stress_lockbus_deinit(void)
{
	if (shared_buffer != MAP_FAILED) {
		(void)munmap((void *)shared_buffer, lockbus_buffer_size);
		shared_buffer = (uint32_t *)MAP_FAILED;
	}
}

static void NORETURN MLOCKED_TEXT stress_sigill_handler(int signum)
{
	if (signum == SIGILL) {
#if defined(STRESS_ARCH_S390)
		do_misaligned = false;
#else
		do_sigill = true;
#endif
	}
	stress_signal_siglongjmp(signum, jmp_env, 1);
}

static void NORETURN MLOCKED_TEXT stress_sigbus_misaligned_handler(int signum)
{
	do_misaligned = false;
	stress_signal_siglongjmp(signum, jmp_env, 1);
}

#if defined(STRESS_ARCH_X86)
static void NORETURN MLOCKED_TEXT stress_sigbus_splitlock_handler(int signum)
{
	(void)signum;

	do_splitlock = false;
	stress_signal_siglongjmp(signum, jmp_env, 1);
}
#endif

/*
 *  stress_lockbus()
 *      stress memory with lock and increment
 */
static int stress_lockbus(stress_args_t *args)
{
	uint32_t *local_buffer;
	double t;
	double rate;
	CLOBBERED double duration = 0.0;
	CLOBBERED double count = 0.0;
	CLOBBERED int rc = EXIT_SUCCESS;
	uint32_t *misaligned_ptr1;
	uint32_t *misaligned_ptr2;
#if defined(HAVE_TIMER_FUNCS)
	timer_t timerid;
	CLOBBERED int timer_ret = -1;
#endif
#if defined(HAVE_NUMA_LOCKBUS)
	stress_numa_mask_t * CLOBBERED numa_mask;
#endif
#if defined(STRESS_ARCH_X86)
	uint32_t *splitlock_ptr1;
	uint32_t *splitlock_ptr2;
	bool lockbus_nosplit = false;

	do_sigill = false;
	(void)stress_setting_get("lockbus-nosplit", &lockbus_nosplit);

	if (stress_signal_handler(args->name, SIGBUS, stress_sigbus_splitlock_handler, NULL) < 0)
		return EXIT_FAILURE;
#endif

	if (shared_buffer == MAP_FAILED) {
		pr_inf_skip("%s: mmap %zu shared bytes failed%s, errno=%d (%s), skipping stressor\n",
			args->name, (size_t)lockbus_buffer_size,
			stress_memory_free_get(), errno, strerror(errno));
		return EXIT_NO_RESOURCE;
	}

	local_buffer = (uint32_t *)stress_mmap_populate(NULL, lockbus_buffer_size,
			PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
	if (local_buffer == MAP_FAILED) {
		pr_inf_skip("%s: mmap %zu bytes failed%s, errno=%d (%s), skipping stressor\n",
			args->name, (size_t)lockbus_buffer_size,
			stress_memory_free_get(), errno, strerror(errno));
		return EXIT_NO_RESOURCE;
	}
	stress_memory_anon_name_set(local_buffer, lockbus_buffer_size, "lockbus-data");

#if defined(STRESS_ARCH_M68K)
	do_misaligned = false;
#else
	do_misaligned = true;
	misaligned_ptr1 = (uint32_t *)(uintptr_t)((uint8_t *)local_buffer + 1);
	misaligned_ptr2 = (uint32_t *)(uintptr_t)((uint8_t *)local_buffer + 10);
#endif

	if (stress_signal_handler(args->name, SIGBUS, stress_sigbus_misaligned_handler, NULL) < 0) {
		rc = EXIT_FAILURE;
		goto unmap_local_buffer;
	}
#if defined(HAVE_TIMER_FUNCS)
	if (stress_signal_handler(args->name, SIGRTMIN, stress_sigbus_misaligned_handler, NULL) < 0) {
		rc = EXIT_FAILURE;
		goto unmap_local_buffer;
	}
#endif
	if (stress_signal_handler(args->name, SIGILL, stress_sigill_handler, NULL) < 0) {
		rc = EXIT_FAILURE;
		goto unmap_local_buffer;
	}
	if (sigsetjmp(jmp_env, 1))
		goto misaligned_done;

#if defined(HAVE_TIMER_FUNCS)
	/*
	 *  Use a 1 second timer to jmp out of a hung
	 *  misaligned splitlock.
	 */
	{
		struct sigevent sev;
		struct itimerspec timer;

		(void)shim_memset(&sev, 0, sizeof(sev));
		sev.sigev_notify = SIGEV_SIGNAL;
		sev.sigev_signo = SIGRTMIN;
		sev.sigev_value.sival_ptr = &timerid;

#if defined(CLOCK_PROCESS_CPUTIME_ID)
		timer_ret = timer_create(CLOCK_PROCESS_CPUTIME_ID, &sev, &timerid);
#else
		timer_ret = timer_create(CLOCK_REALTIME, &sev, &timerid);
#endif
		if (timer_ret == 0) {
			timer.it_value.tv_sec = 1;
			timer.it_value.tv_nsec = 0;
			timer.it_interval.tv_sec = 1;
			timer.it_interval.tv_nsec = 0;
			if (timer_settime(timerid, 0, &timer, NULL) < 0) {
				(void)timer_delete(timerid);
				timer_ret = -1;
			}
		}
	}
#endif

#if !defined(STRESS_ARCH_M68K)
	/* These can hang on old ppc64 linux kernels */
	MEM_LOCK_AND_INC(misaligned_ptr1, 1);
	MEM_LOCK_AND_INC(misaligned_ptr2, 1);
#endif

misaligned_done:
#if defined(HAVE_TIMER_FUNCS)
	if (timer_ret == 0) {
		(void)timer_delete(timerid);
		timer_ret = -1;
	}
#endif
	if (do_sigill) {
		pr_inf_skip("%s: SIGILL occurred on atomic lock operations "
			"(possibly unsupported opcodes), skipping stressor\n",
			args->name);
		rc = EXIT_NO_RESOURCE;
		goto done;
	}
	if (stress_instance_zero(args))
		pr_dbg("%s: misaligned splitlocks %s\n", args->name,
			do_misaligned ? "enabled" : "disabled");

#if defined(STRESS_ARCH_X86)
	if (stress_signal_handler(args->name, SIGBUS, stress_sigbus_splitlock_handler, NULL) < 0)
		return EXIT_FAILURE;
	/* Split lock on a page boundary */
	splitlock_ptr1 = (uint32_t *)(uintptr_t)(((uint8_t *)local_buffer) + args->page_size - (sizeof(*splitlock_ptr1) >> 1));
	/* Split lock on a cache boundary */
	splitlock_ptr2 = (uint32_t *)(uintptr_t)(((uint8_t *)local_buffer) + 64 - (sizeof(*splitlock_ptr2) >> 1));
	do_splitlock = !lockbus_nosplit;
	if (stress_instance_zero(args))
		pr_dbg("%s: splitlocks %s\n", args->name,
			do_splitlock ? "enabled" : "disabled");
	if (sigsetjmp(jmp_env, 1) && !stress_continue(args))
		goto done;
#endif

#if defined(HAVE_NUMA_LOCKBUS)
	numa_mask = stress_numa_mask_alloc();
	if (numa_mask) {
		stress_numa_mask_t *numa_nodes;

		numa_nodes = stress_numa_mask_alloc();
		if (numa_nodes) {
			if (stress_numa_mask_nodes_get(numa_nodes) > 0) {
				stress_numa_randomize_pages(args, numa_nodes, numa_mask, local_buffer, lockbus_buffer_size, args->page_size);
				stress_numa_randomize_pages(args, numa_nodes, numa_mask, shared_buffer, lockbus_buffer_size, args->page_size);
			}
			stress_numa_mask_free(numa_nodes);
		}
		stress_numa_mask_free(numa_mask);
	}
#endif

	if (stress_instance_zero(args)) {
		const size_t page_size = stress_memory_page_size_get();
		const size_t total_bytes = lockbus_buffer_size + (lockbus_buffer_size * args->instances);
		const size_t stressor_bytes = ((total_bytes / args->instances) + page_size - 1) & ~(page_size - 1);

		stress_memory_usage_get(args, stressor_bytes, total_bytes);
	}

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	do {
		uint32_t *ptr0 = stress_mwc1() ?
			local_buffer + (stress_mwc32modn(lockbus_buffer_size - CHUNK_SIZE) >> 2) :
			shared_buffer + (stress_mwc32modn(lockbus_buffer_size - CHUNK_SIZE) >> 2);
#if defined(STRESS_ARCH_X86)
		uint32_t *ptr1 = do_splitlock ? splitlock_ptr1 : ptr0;
		uint32_t *ptr2 = do_splitlock ? splitlock_ptr2 : ptr0;
#else
		uint32_t *ptr1 = ptr0;
		uint32_t *ptr2 = ptr0;
#endif
		const uint32_t inc = 1;

		t = stress_time_now();
		MEM_LOCK_AND_INCx8(ptr0, inc);
		MEM_LOCKx8(ptr1);
		MEM_LOCKx8(ptr2);
		MEM_LOCK_AND_INCx8(ptr0, inc);
		MEM_LOCKx8(ptr1);
		MEM_LOCKx8(ptr2);
		MEM_LOCK_AND_INCx8(ptr0, inc);
		MEM_LOCKx8(ptr1);
		MEM_LOCKx8(ptr2);
		MEM_LOCK_AND_INCx8(ptr0, inc);
		MEM_LOCKx8(ptr1);
		MEM_LOCKx8(ptr2);

#if defined(HAVE_SYNC_BOOL_COMPARE_AND_SWAP)
		{
			register uint32_t val;
			register const uint32_t zero = 0;

			val = *ptr0;
			SYNC_BOOL_COMPARE_AND_SWAP(ptr0, val, zero);
			SYNC_BOOL_COMPARE_AND_SWAP(ptr0, zero, val);

			val = *ptr1;
			SYNC_BOOL_COMPARE_AND_SWAP(ptr1, val, zero);
			SYNC_BOOL_COMPARE_AND_SWAP(ptr1, zero, val);

			val = *ptr2;
			SYNC_BOOL_COMPARE_AND_SWAP(ptr2, val, zero);
			SYNC_BOOL_COMPARE_AND_SWAP(ptr2, zero, val);
		}
#endif
		if (do_misaligned) {
			MEM_LOCK_AND_INCx8(misaligned_ptr1, inc);
			MEM_LOCK_AND_INCx8(misaligned_ptr2, inc);
			count += (8.0 * 2.0);
		}

		duration += (stress_time_now() - t);
#if defined(HAVE_SYNC_BOOL_COMPARE_AND_SWAP)
		count += (8.0 * 12.0) + 6.0;
#else
		count += (8.0 * 12.0);
#endif
		stress_bogo_inc(args);
	} while (stress_continue(args));

done:
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	rate = (count > 0.0) ? duration / count : 0.0;
	stress_metrics_set(args, "nanosecs per memory lock operation",
		rate * STRESS_DBL_NANOSECOND, STRESS_METRIC_HARMONIC_MEAN);

unmap_local_buffer:
	(void)munmap((void *)local_buffer, lockbus_buffer_size);

	return rc;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("bus-lock"),
	STRESS_EX_FEATURE("chaotic-load"),
	STRESS_EX_FEATURE("d-cache"),
	STRESS_EX_FEATURE("memory-bus"),
#if !defined(STRESS_ARCH_M68K)
	STRESS_EX_FEATURE("memory-misaligned"),
#endif

#if defined(HAVE_LIB_RT)
	STRESS_EX_LIBRARY("rt"),
#endif

	STRESS_EX_END,
};

const stressor_info_t stress_lockbus_info = {
	.stressor = stress_lockbus,
	.classifier = CLASS_CPU_CACHE | CLASS_MEMORY,
	.opts = opts,
	.help = help,
	.init = stress_lockbus_init,
	.deinit = stress_lockbus_deinit,
	.exercises = exercises,
};
#else
const stressor_info_t stress_lockbus_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_CPU_CACHE | CLASS_MEMORY,
	.opts = opts,
	.help = help,
	.unimplemented_reason = "built without gcc __atomic* lock builtins or siglongjmp() support"
};
#endif
