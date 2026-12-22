/*
 * Copyright (C) 2026 Artem Karavashkin.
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
#include "core-memory.h"
#include "core-mmap.h"

#if defined(STRESS_ARCH_RISCV)
#include <time.h>
#include "core-asm-riscv.h"
#if defined(HAVE_SYS_PRCTL_H)
#include <sys/prctl.h>
#endif
#endif

static const stress_help_t help[] = {
	{ NULL,	"zawrs N",        "start N workers exercising RISC-V Zawrs waits" },
	{ NULL,	"zawrs-method M", "Zawrs wait method: sto (default) or nto" },
	{ NULL,	"zawrs-ops N",    "stop after N completed Zawrs transactions" },
	{ NULL,	NULL,             NULL }
};

/*
 *  Build gate: this needs Linux, two CPUs it can pin, the
 *  GCC/Clang _n atomics, LR.W and the riscv_hwprobe ZAWRS bit.
 */
#if defined(__linux__) &&				\
    defined(STRESS_ARCH_RISCV) &&			\
    defined(STRESS_HAVE_RISCV_LR_W) &&			\
    defined(HAVE_SCHED_GETAFFINITY) &&			\
    defined(HAVE_SCHED_SETAFFINITY) &&			\
    defined(HAVE_ATOMIC_LOAD_N) &&			\
    defined(HAVE_ATOMIC_STORE_N) &&			\
    defined(HAVE_CLOCK_GETTIME) &&			\
    defined(CLOCK_MONOTONIC) &&			\
    defined(__NR_riscv_hwprobe) &&			\
    defined(RISCV_HWPROBE_KEY_IMA_EXT_0) &&		\
    defined(RISCV_HWPROBE_EXT_ZAWRS)
#define STRESS_ZAWRS_SUPPORTED
#endif

typedef enum {
	ZAWRS_METHOD_STO = 0,
	ZAWRS_METHOD_NTO,
} stress_zawrs_method_t;

static const char *stress_zawrs_method(const size_t i)
{
	static const char *methods[] = { "sto", "nto" };

	return (i < SIZEOF_ARRAY(methods)) ? methods[i] : NULL;
}

static const stress_opt_t opts[] = {
	{ OPT_zawrs_method, "zawrs-method", TYPE_ID_SIZE_T_METHOD, 0, 0, stress_zawrs_method },
	END_OPT,
};

#if defined(STRESS_ZAWRS_SUPPORTED)

/* Generous per-round watchdog, WRS.STO may be interrupted */
#define ZAWRS_STALL_SECS	(5.0)
#define ZAWRS_PROBE_RATE	(64)	/* no-store probe every N rounds */
#define ZAWRS_REAP_MS		(2000)	/* bounded SIGKILL reap, 1ms polls */

typedef enum {
	ZAWRS_PHASE_IDLE = 0,
	ZAWRS_PHASE_READY,	/* announcing round readiness */
	ZAWRS_PHASE_WAIT,	/* LR.W + WRS.STO on seq */
	ZAWRS_PHASE_ACK,	/* publishing ack */
	ZAWRS_PHASE_PROBE,	/* no-store LR.W + WRS.STO time-out probe */
} stress_zawrs_phase_t;

typedef enum {
	ZAWRS_WAIT_READY = 0,
	ZAWRS_WAIT_ACK,
} stress_zawrs_wait_t;

/* wait result: completed, normal stop, or a real failure */
typedef enum {
	ZAWRS_WAIT_OK = 0,
	ZAWRS_WAIT_STOP,
	ZAWRS_WAIT_FAIL,
} stress_zawrs_status_t;

/*
 *	Keep the protocol words apart to reduce false sharing. The
 *	writer may update seq before, during or after the LR/WRS pair.
 */
typedef struct {
	uint32_t seq ALIGNED(64);	/* writer -> waiter, starts at 1 */
	uint32_t ready ALIGNED(64);	/* waiter -> writer, per round */
	uint32_t ack ALIGNED(64);	/* waiter -> writer */
	uint32_t idle ALIGNED(64);	/* never written, STO time-out probe */
	uint32_t nto_count ALIGNED(64);	/* waiter, retired WRS.NTO count */
	uint32_t phase ALIGNED(64);	/* diagnostics only */
} stress_zawrs_shared_t;

static const char *stress_zawrs_phase_name(const uint32_t phase)
{
	static const char *names[] = {
		"idle", "ready", "lr-wrs", "ack", "timeout-probe"
	};

	return (phase < SIZEOF_ARRAY(names)) ? names[phase] : "unknown";
}

/*
 *  stress_zawrs_pin()
 *	pin only the calling process
 */
static bool stress_zawrs_pin(const int cpu)
{
	cpu_set_t mask;

	CPU_ZERO(&mask);
	CPU_SET((size_t)cpu, &mask);
	return sched_setaffinity(0, sizeof(mask), &mask) == 0;
}

/*
 *  stress_zawrs_cpus_get()
 *	fetch the allowed mask once and pick two CPUs from it,
 *	spreading worker instances over the allowed set
 */
static int stress_zawrs_cpus_get(
	const stress_args_t *args,
	cpu_set_t *mask,
	int cpus[2])
{
	int ids[CPU_SETSIZE];
	int i;
	int n = 0;
	int idx;

	if (sched_getaffinity(0, sizeof(*mask), mask) < 0)
		return -1;
	for (i = 0; i < CPU_SETSIZE; i++) {
		if (CPU_ISSET((size_t)i, mask))
			ids[n++] = i;
	}
	if (n < 2)
		return -1;
	idx = (int)((args->instance * 2U) % (uint32_t)n);
	cpus[0] = ids[idx];
	cpus[1] = ids[(idx + 1) % n];
	return 0;
}

/*
 *  stress_zawrs_supported()
 *	Linux supplies the base ISA; test Zawrs on the allowed CPUs.
 */
static const char *stress_zawrs_supported(const cpu_set_t *mask)
{
	struct riscv_hwprobe pair;

	pair.key = RISCV_HWPROBE_KEY_IMA_EXT_0;
	pair.value = 0;
	if (syscall(__NR_riscv_hwprobe, &pair, 1,
	    sizeof(*mask), mask, 0) < 0)
		return "riscv_hwprobe(IMA_EXT_0) failed";
	if (!(pair.value & RISCV_HWPROBE_EXT_ZAWRS))
		return "CPU/emulator does not implement ZAWRS";
	return NULL;
}

static double stress_zawrs_now(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
		return -1.0;
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1.0e-9;
}

/*
 *  stress_zawrs_wait()
 *	bounded wait for a shared word to reach expect. Peer status is
 *	polled with non-blocking waitpid so a dead peer is reaped and
 *	reported, not blocked on. A clean exit, a wait error or a stall
 *	while the run is live is a failure; a peer that ends during a
 *	normal stop is not.
 */
static stress_zawrs_status_t stress_zawrs_wait(
	stress_args_t *args,
	const stress_zawrs_shared_t *shared,
	const uint32_t *word,
	const uint32_t expect,
	const stress_zawrs_wait_t what,
	const pid_t pid,
	bool *peer_gone)
{
	const double start = stress_zawrs_now();
	const char *name = (what == ZAWRS_WAIT_READY) ? "round-ready" : "ack";
	uint32_t spins = 0;

	for (;;) {
		int status;
		double now;

		if (__atomic_load_n(word, __ATOMIC_ACQUIRE) == expect)
			return ZAWRS_WAIT_OK;
		if (!stress_continue(args))
			return ZAWRS_WAIT_STOP;
		now = stress_zawrs_now();
		if ((start < 0.0) || (now < 0.0)) {
			pr_fail("%s: cannot read the monotonic clock\n", args->name);
			return ZAWRS_WAIT_FAIL;
		}
		if (now - start >= ZAWRS_STALL_SECS) {
			/* The peer or a stop signal may have raced the clock read. */
			if (__atomic_load_n(word, __ATOMIC_ACQUIRE) == expect)
				return ZAWRS_WAIT_OK;
			if (!stress_continue(args))
				return ZAWRS_WAIT_STOP;
			pr_fail("%s: no peer progress for %.1fs waiting for %s, "
				"phase=%s, seq=%" PRIu32 ", ready=%" PRIu32
				", ack=%" PRIu32 " (timer interrupts may mask "
				"a stall, this is a symptom not proof)\n",
				args->name, ZAWRS_STALL_SECS, name,
				stress_zawrs_phase_name(__atomic_load_n(
					&shared->phase, __ATOMIC_RELAXED)),
				__atomic_load_n(&shared->seq, __ATOMIC_RELAXED),
				__atomic_load_n(&shared->ready, __ATOMIC_RELAXED),
				__atomic_load_n(&shared->ack, __ATOMIC_RELAXED));
			return ZAWRS_WAIT_FAIL;
		}
		/*
		 *  Polling every iteration is expensive, every 64 yields
		 *  is frequent enough to notice a dead peer quickly.
		 */
		if ((spins++ & 0x3f) == 0) {
			pid_t ret;

			do {
				ret = shim_waitpid(pid, &status, WNOHANG);
			} while ((ret < 0) && (errno == EINTR));

			if (ret == pid) {
				*peer_gone = true;
				if (WIFSIGNALED(status)) {
					if ((WTERMSIG(status) == SIGKILL) &&
					    !stress_continue(args))
						return ZAWRS_WAIT_STOP;
					pr_fail("%s: peer killed by signal %d "
						"while waiting for %s\n",
						args->name, WTERMSIG(status), name);
					return ZAWRS_WAIT_FAIL;
				}
				if (WIFEXITED(status)) {
					if ((WEXITSTATUS(status) == EXIT_SUCCESS) &&
					    !stress_continue(args))
						return ZAWRS_WAIT_STOP;
					pr_fail("%s: peer exited with status %d "
						"while waiting for %s\n",
						args->name, WEXITSTATUS(status), name);
					return ZAWRS_WAIT_FAIL;
				}
				pr_fail("%s: peer ended with unexpected "
					"status 0x%x while waiting for %s\n",
					args->name, status, name);
				return ZAWRS_WAIT_FAIL;
			}
			if (ret < 0) {
				if (errno == ECHILD)
					*peer_gone = true;
				pr_fail("%s: waitpid on peer %d failed, "
					"errno=%d (%s), peer state unknown\n",
					args->name, (int)pid, errno,
					strerror(errno));
				return ZAWRS_WAIT_FAIL;
			}
		}
		(void)shim_sched_yield();
	}
}

/*
 *  stress_zawrs()
 *	parent is the writer and supervisor and never executes WRS.STO;
 *	the forked peer performs the LR.W + WRS.STO waits
 */
static int stress_zawrs(stress_args_t *args)
{
	cpu_set_t mask;
	int cpus[2];
	int rc = EXIT_SUCCESS;
	pid_t pid;
	pid_t writer_pid;
	const char *reason;
	stress_zawrs_shared_t *shared;
	uint32_t seq = 0;
	bool peer_gone = false;
	size_t method = ZAWRS_METHOD_STO;

	if (stress_zawrs_cpus_get(args, &mask, cpus) < 0) {
		pr_inf_skip("%s: skipping stressor, needs 2 usable CPUs\n",
			args->name);
		return EXIT_NO_RESOURCE;
	}
	reason = stress_zawrs_supported(&mask);
	if (reason) {
		pr_inf_skip("%s: %s, skipping stressor\n", args->name, reason);
		return EXIT_NO_RESOURCE;
	}
	(void)stress_setting_get("zawrs-method", &method);

	shared = (stress_zawrs_shared_t *)stress_mmap_populate(NULL,
		args->page_size, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (shared == MAP_FAILED) {
		pr_inf_skip("%s: skipping stressor, mmap failed, errno=%d (%s)\n",
			args->name, errno, strerror(errno));
		return EXIT_NO_RESOURCE;
	}
	stress_memory_anon_name_set(shared, args->page_size, "zawrs-shared");
	shared->phase = ZAWRS_PHASE_IDLE;

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	writer_pid = getpid();
	pid = stress_retry_fork(args, 0);
	if (pid < 0) {
		pr_inf_skip("%s: skipping stressor, fork failed, errno=%d (%s)\n",
			args->name, errno, strerror(errno));
		(void)munmap((void *)shared, args->page_size);
		return EXIT_NO_RESOURCE;
	} else if (pid == 0) {
		uint32_t seen = 0;
		uint32_t round = 0;
		uint32_t nto_count = 0;

		stress_make_it_fail_set();
		/* Let the writer see the fault in waitpid, not a harness-wide stop. */
		if ((stress_signal_default_handler(SIGILL) < 0) ||
		    (stress_signal_default_handler(SIGBUS) < 0) ||
		    (stress_signal_default_handler(SIGSEGV) < 0))
			_exit(EXIT_FAILURE);
#if defined(HAVE_PRCTL) && defined(HAVE_SYS_PRCTL_H) &&	\
    defined(PR_SET_PDEATHSIG)
		if (prctl(PR_SET_PDEATHSIG, (unsigned long)SIGKILL, 0UL, 0UL, 0UL) < 0)
			stress_parent_died_alarm();
		/*
		 *  The writer may have died between fork and prctl, in
		 *  which case PDEATHSIG was armed for the wrong parent;
		 *  catch that with the captured writer pid.
		 */
		if (getppid() != writer_pid)
			_exit(EXIT_SUCCESS);
#else
		stress_parent_died_alarm();
		if (getppid() != writer_pid)
			_exit(EXIT_SUCCESS);
#endif
		if (!stress_zawrs_pin(cpus[1]))
			_exit(EXIT_FAILURE);

		for (;;) {
			uint32_t cur;

			/*
			 *  The peer only needs its own copy of the
			 *  continue flag; the writer stops it with
			 *  SIGKILL on a normal timeout.
			 */
			if (!stress_continue_flag())
				break;

			if ((method == ZAWRS_METHOD_STO) &&
			    ((round & (ZAWRS_PROBE_RATE - 1)) == 0)) {
				__atomic_store_n(&shared->phase,
					ZAWRS_PHASE_PROBE, __ATOMIC_RELAXED);
				/* no store ever follows, exercises STO timeout */
				stress_asm_riscv_lr_wrs_sto(&shared->idle);
			}
			round++;

			/* announce readiness before arming */
			__atomic_store_n(&shared->phase,
				ZAWRS_PHASE_READY, __ATOMIC_RELAXED);
			__atomic_store_n(&shared->ready, round, __ATOMIC_RELEASE);

			__atomic_store_n(&shared->phase,
				ZAWRS_PHASE_WAIT, __ATOMIC_RELAXED);
			for (;;) {
				uint32_t old;

				if (method == ZAWRS_METHOD_NTO) {
					/*
					 *  LR.W, compare the sign-extended
					 *  old value with the expected
					 *  sequence, WRS.NTO only if still
					 *  unchanged. Count only a retired
					 *  NTO, not a bogo handshake.
					 */
					old = stress_asm_riscv_lr_w_wrs_nto(
						&shared->seq, seen);
					/* seq is only ever seen or round */
					if ((old != seen) && (old != round))
						_exit(EXIT_FAILURE);
					if (old == seen) {
						/* saturating, one writer */
						if (nto_count != UINT32_MAX)
							nto_count++;
						__atomic_store_n(
							&shared->nto_count,
							nto_count,
							__ATOMIC_RELAXED);
					}
				} else {
					stress_asm_riscv_lr_wrs_sto(
						&shared->seq);
				}
				cur = __atomic_load_n(&shared->seq,
					__ATOMIC_ACQUIRE);
				if ((method == ZAWRS_METHOD_NTO) &&
				    (cur != seen) && (cur != round))
					_exit(EXIT_FAILURE);
				if (cur != seen)
					break;
				if (!stress_continue_flag())
					goto child_done;
				/* spurious wake or STO timeout, re-arm */
			}
			seen = cur;
			__atomic_store_n(&shared->phase,
				ZAWRS_PHASE_ACK, __ATOMIC_RELAXED);
			__atomic_store_n(&shared->ack, cur, __ATOMIC_RELEASE);
		}
child_done:
		__atomic_store_n(&shared->phase, ZAWRS_PHASE_IDLE, __ATOMIC_RELAXED);
		_exit(EXIT_SUCCESS);
	}

	if (!stress_zawrs_pin(cpus[0])) {
		pr_fail("%s: failed to pin writer to CPU %d\n",
			args->name, cpus[0]);
		rc = EXIT_FAILURE;
		goto stop;
	}

	for (;;) {
		uint32_t expect;
		stress_zawrs_status_t ret;

		if (!stress_continue(args))
			break;
		expect = seq + 1;

		ret = stress_zawrs_wait(args, shared, &shared->ready, expect,
			ZAWRS_WAIT_READY, pid, &peer_gone);
		if (ret != ZAWRS_WAIT_OK) {
			if (ret == ZAWRS_WAIT_FAIL)
				rc = EXIT_FAILURE;
			break;
		}
		if (method == ZAWRS_METHOD_NTO) {
			uint32_t i, jitter = expect & 0x3f;

			/*
			 *  Bounded post-ready busy jitter, it widens the
			 *  window in which the peer can retire WRS.NTO
			 *  and is not evidence of a stalled wait.
			 */
			for (i = 0; i < jitter; i++)
				stress_asm_riscv_pause();
		}
		__atomic_store_n(&shared->seq, expect, __ATOMIC_RELEASE);

		ret = stress_zawrs_wait(args, shared, &shared->ack, expect,
			ZAWRS_WAIT_ACK, pid, &peer_gone);
		if (ret != ZAWRS_WAIT_OK) {
			if (ret == ZAWRS_WAIT_FAIL)
				rc = EXIT_FAILURE;
			break;
		}
		seq = expect;
		stress_bogo_inc(args);
	}
stop:
	if (!peer_gone) {
		int i;
		int status = 0;
		pid_t ret = 0;

		(void)shim_kill(pid, SIGKILL);
		for (i = 0; i < ZAWRS_REAP_MS; i++) {
			do {
				ret = shim_waitpid(pid, &status, WNOHANG);
			} while ((ret < 0) && (errno == EINTR));
			if (ret != 0)
				break;
			(void)shim_nanosleep_uint64(1000000);
		}
		if (ret == pid) {
			if (WIFSIGNALED(status) && (WTERMSIG(status) != SIGKILL)) {
				pr_fail("%s: peer killed by signal %d\n",
					args->name, WTERMSIG(status));
				rc = EXIT_FAILURE;
			} else if (WIFEXITED(status) &&
				   (WEXITSTATUS(status) != EXIT_SUCCESS)) {
				pr_fail("%s: peer exited with status %d\n",
					args->name, WEXITSTATUS(status));
				rc = EXIT_FAILURE;
			}
		} else if (ret == 0) {
			pr_fail("%s: peer PID %d not reaped within %d ms "
				"of SIGKILL\n",
				args->name, (int)pid, ZAWRS_REAP_MS);
			rc = EXIT_FAILURE;
		} else {
			pr_fail("%s: waitpid on peer %d failed, errno=%d (%s)\n",
				args->name, (int)pid, errno, strerror(errno));
			rc = EXIT_FAILURE;
		}
	}
	if (method == ZAWRS_METHOD_NTO) {
		uint32_t nto = __atomic_load_n(&shared->nto_count,
			__ATOMIC_RELAXED);

		if ((rc == EXIT_SUCCESS) && (nto == 0)) {
			pr_inf_skip("%s: skipping, no WRS.NTO retired before "
				"stop\n", args->name);
			rc = EXIT_NO_RESOURCE;
		} else if (nto > 0) {
			/* A saturated peer contributes a lower bound to the total. */
			stress_metrics_set(args, "minimum WRS.NTO waits retired",
				(double)nto, STRESS_METRIC_TOTAL);
			if (args->instance == 0)
				pr_inf("%s: at least %" PRIu32 " WRS.NTO waits "
					"retired by the first worker's peer\n",
					args->name, nto);
		}
	}
	(void)munmap((void *)shared, args->page_size);
	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	return rc;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_FEATURE("cpu-opcode"),
	STRESS_EX_FEATURE("ipc"),

	STRESS_EX_END,
};

const stressor_info_t stress_zawrs_info = {
	.stressor = stress_zawrs,
	.classifier = CLASS_CPU,
	.verify = VERIFY_ALWAYS,
	.exercises = exercises,
	.help = help,
	.opts = opts,
};
#else
const stressor_info_t stress_zawrs_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_CPU,
	.verify = VERIFY_NONE,
	.help = help,
	.opts = opts,
	.unimplemented_reason = "Linux RISC-V with LR.W, ZAWRS and affinity"
};
#endif
