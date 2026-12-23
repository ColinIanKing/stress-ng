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
#include "core-affinity.h"
#include "core-attribute.h"
#include "core-bitops.h"
#include "core-builtin.h"
#include "core-clocksource.h"
#include "core-cpuidle.h"
#include "core-config-check.h"
#include "core-filesystem.h"
#include "core-ftrace.h"
#include "core-hash.h"
#include "core-ignite-cpu.h"
#include "core-interrupts.h"
#include "core-io-priority.h"
#include "core-job.h"
#include "core-klog.h"
#include "core-limit.h"
#include "core-madvise.h"
#include "core-mlock.h"
#include "core-mmap.h"
#include "core-numa.h"
#include "core-opts.h"
#include "core-out-of-memory.h"
#include "core-perf.h"
#include "core-pragma.h"
#include "core-prime.h"
#include "core-put.h"
#include "core-rapl.h"
#include "core-resctrl.h"
#include "core-shared-cache.h"
#include "core-shared-heap.h"
#include "core-signal.h"
#include "core-smart.h"
#include "core-sort.h"
#include "core-stressors.h"
#include "core-syslog.h"
#include "core-thermal-zone.h"
#include "core-thrash.h"
#include "core-vmstat.h"

#include <ctype.h>
#include <sched.h>
#include <time.h>
#include <math.h>
#include <float.h>

#include <sys/times.h>

#if defined(HAVE_SYS_UTSNAME_H)
#include <sys/utsname.h>
#endif

#if defined(HAVE_SYSLOG_H)
#include <syslog.h>
#endif

#if defined(HAVE_LINUX_FS_H)
#include <linux/fs.h>
#endif

#define DEFAULT_SEQUENTIAL	(0)	/* Disabled */
#define DEFAULT_PARALLEL	(0)	/* Disabled */
#define DEFAULT_TIMEOUT		(60 * 60 * 24)
#define DEFAULT_BACKOFF		(0)
#define DEFAULT_CACHE_LEVEL     (3)

#define STRESS_REPORT_EXIT_SIGNALED		(1)

/* stress_stressor_info ignore value. 2 bits */
#define STRESS_STRESSOR_NOT_IGNORED		(0)
#define STRESS_STRESSOR_UNSUPPORTED		(1)
#define STRESS_STRESSOR_EXCLUDED		(2)

typedef void (*stress_signal_handler_t)(int signum);

/* Map signals to handlers */
typedef struct {
	const int signum;		/* signal number */
	const stress_signal_handler_t handler;	/* signal handler */
} stress_signal_map_t;

/* Stress test classes */
typedef struct {
	const stress_class_t classifier;/* Class type bit mask */
	const char *name;		/* Name of class */
} stress_class_info_t;

typedef struct {
	const int opt;			/* optarg option */
	const uint64_t opt_flag;	/* global options flag bit setting */
	const uint32_t pr_log_flag;	/* global pr log flag bit setting */
} stress_opt_flag_t;

/* Per stressor linked list */
typedef struct {
	stress_list_item_t *head;	/* list head */
	stress_list_item_t *tail;	/* list tail */
	size_t n_items;			/* total number of items in list */
	size_t n_instances;		/* total number of instances */
} stress_stressor_list_t;

/* hash table of stats */
typedef struct {
	stress_stats_t **table;		/* hash table */
	size_t size;			/* hash table size */
} stress_stats_hash_t;

/* binary tree of sorted feature names */
typedef struct stress_feature_tree {
	struct stress_feature_tree *left;
	struct stress_feature_tree *right;
	const char *name;		/* feature name */
} stress_feature_tree_t;

static stress_stressor_list_t stress_stressor_list;

/* Various option settings and flags */
static uint64_t opt_seed;			/* --seed value */
static pid_t main_pid;				/* stress-ng main pid */
static int32_t opt_sequential = DEFAULT_SEQUENTIAL; /* # of sequential stressors */
static int32_t opt_parallel = DEFAULT_PARALLEL;	/* # of parallel stressors */
static int32_t opt_permute = DEFAULT_PARALLEL;	/* # of permuted stressors */
static int32_t ionice_class = UNDEFINED;	/* ionice class */
static int32_t ionice_level = UNDEFINED;	/* ionice level */
static uint32_t opt_pause = 0;			/* pause between stressor invocations */
static bool *sigalarmed = NULL;			/* pointer to stressor stats->sigalarmed */
static bool opt_exercise_used = false;		/* --exercise-* option used */

/* Globals */
stress_list_item_t *g_item_current;		/* current stressor item */
uint64_t g_opt_timeout = TIMEOUT_NOT_SET;	/* timeout in seconds */
uint64_t g_opt_flags = OPT_FLAGS_MMAP_MADVISE;	/* enable madvise by default */
uint32_t g_pr_log_flags = PR_LOG_FLAGS_ERROR |	/* default pr_log flags */
		          PR_LOG_FLAGS_INFO;

volatile bool g_stress_continue_flag = true;	/* false to exit stressor */
const char g_prog_name[] = "stress-ng";		/* Name of programme*/
stress_shared_t *g_shared;			/* shared memory */
jmp_buf g_error_env;				/* parsing error env */
stress_put_val_t g_put_val;			/* sync data to somewhere */
void *g_nowt = NULL;				/* used by thread returns */

#if defined(SA_SIGINFO)
typedef struct {
	int	code;				/* signal code */
	pid_t	pid;				/* PID of signalled process */
	uid_t	uid;				/* UID of signalled process */
	struct timeval when;			/* When signal occurred */
	bool 	triggered;			/* true when signal handled */
} stress_sigalrm_info_t;

static stress_sigalrm_info_t sigalrm_info;
#endif

/* stats hash table for fast stats lookup */
static stress_stats_hash_t stress_stats_hash;

/*
 *  optarg option to global setting option flags
 */
static const stress_opt_flag_t opt_flags[] = {
	{ OPT_abort,		OPT_FLAGS_ABORT, 0 },
	{ OPT_aggressive,	OPT_FLAGS_AGGRESSIVE_MASK, 0 },
	{ OPT_autogroup,	OPT_FLAGS_AUTOGROUP, 0 },
	{ OPT_buildinfo,	OPT_FLAGS_BUILDINFO, 0 },
	{ OPT_c_states,		OPT_FLAGS_C_STATES, 0 },
	{ OPT_change_cpu,	OPT_FLAGS_CHANGE_CPU, 0 },
	{ OPT_dry_run,		OPT_FLAGS_DRY_RUN, 0 },
	{ OPT_drop_caches,	OPT_FLAGS_DROP_CACHES, 0 },
	{ OPT_exercised,	OPT_FLAGS_EXERCISED, 0 },
	{ OPT_ftrace,		OPT_FLAGS_FTRACE, 0 },
	{ OPT_ignite_cpu,	OPT_FLAGS_IGNITE_CPU, 0 },
	{ OPT_interrupts,	OPT_FLAGS_INTERRUPTS, 0 },
	{ OPT_ios,		OPT_FLAGS_IOS, 0 },
	{ OPT_keep_files, 	OPT_FLAGS_KEEP_FILES, 0 },
	{ OPT_keep_name, 	OPT_FLAGS_KEEP_NAME, 0 },
	{ OPT_klog_check,	OPT_FLAGS_KLOG_CHECK, 0 },
	{ OPT_ksm,		OPT_FLAGS_KSM, 0 },
	{ OPT_log_brief,	0, PR_LOG_FLAGS_BRIEF },
	{ OPT_log_lockless,	0, PR_LOG_FLAGS_LOCKLESS },
	{ OPT_make_it_fail,	OPT_FLAGS_MAKE_IT_FAIL, 0 },
	{ OPT_maximize,		OPT_FLAGS_MAXIMIZE, 0 },
	{ OPT_metrics,		OPT_FLAGS_METRICS, PR_LOG_FLAGS_METRICS },
	{ OPT_metrics_brief,	OPT_FLAGS_METRICS_BRIEF | OPT_FLAGS_METRICS, PR_LOG_FLAGS_METRICS },
	{ OPT_minimize,		OPT_FLAGS_MINIMIZE, 0 },
	{ OPT_no_oom_adjust,	OPT_FLAGS_NO_OOM_ADJUST, 0 },
	{ OPT_no_rand_seed,	OPT_FLAGS_NO_RAND_SEED, 0 },
	{ OPT_oomable,		OPT_FLAGS_OOMABLE, 0 },
	{ OPT_oom_no_child,	OPT_FLAGS_OOM_NO_CHILD, 0 },
	{ OPT_oom_avoid,	OPT_FLAGS_OOM_AVOID, 0 },
	{ OPT_page_in,		OPT_FLAGS_MMAP_MINCORE, 0 },
	{ OPT_pathological,	OPT_FLAGS_PATHOLOGICAL, 0 },
#if defined(STRESS_PERF_STATS) && 	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	{ OPT_perf_stats,	OPT_FLAGS_PERF_STATS, 0 },
#endif
	{ OPT_progress,		OPT_FLAGS_PROGRESS, 0 },
	{ OPT_randprocname,	OPT_FLAGS_RANDPROCNAME, 0 },
	{ OPT_rapl,		OPT_FLAGS_RAPL | OPT_FLAGS_RAPL_REQUIRED, 0 },
	{ OPT_sched_reclaim,	OPT_FLAGS_SCHED_RECLAIM, 0 },
	{ OPT_settings,		OPT_FLAGS_SETTINGS, 0 },
	{ OPT_skip_silent,	0, PR_LOG_FLAGS_SKIP_SILENT },
	{ OPT_smart,		OPT_FLAGS_SMART, 0 },
	{ OPT_sn,		OPT_FLAGS_SN, 0 },
	{ OPT_sock_nodelay,	OPT_FLAGS_SOCKET_NODELAY, 0 },
	{ OPT_stderr,		0, PR_LOG_FLAGS_STDERR },
	{ OPT_stdout,		0, PR_LOG_FLAGS_STDOUT },
	{ OPT_stressor_time,	OPT_FLAGS_STRESSOR_TIME, 0 },
	{ OPT_sync_start,	OPT_FLAGS_SYNC_START, 0 },
#if defined(HAVE_SYSLOG_H)
	{ OPT_syslog,		0, PR_LOG_FLAGS_SYSLOG },
#endif
	{ OPT_taskset_random,	OPT_FLAGS_TASKSET_RANDOM, 0 },
	{ OPT_thrash, 		OPT_FLAGS_THRASH, 0 },
	{ OPT_times,		OPT_FLAGS_TIMES, 0 },
	{ OPT_timestamp,	0, PR_LOG_FLAGS_TIMESTAMP },
	{ OPT_thermal_zones,	OPT_FLAGS_THERMAL_ZONES | OPT_FLAGS_TZ_INFO, 0 },
	{ OPT_verbose,		0, PR_LOG_FLAGS_ALL },
	{ OPT_verify,		OPT_FLAGS_VERIFY, PR_LOG_FLAGS_FAIL },
};

/*
 *  main stressor global options
 */
static const stress_opt_t main_opts[] = {
	{ OPT_all,              "all",              TYPE_ID_INT32_CPU_PERCENT, -STRESS_PROCS_MAX, STRESS_PROCS_MAX, NULL },
	{ OPT_backoff,          "backoff",          TYPE_ID_INT64, 0, 10000000, NULL },
	{ OPT_buddystat,        "buddystat",        TYPE_ID_INT32_TIME, 1, 3600, NULL },
	{ OPT_cache_level,      "cache-level",      TYPE_ID_INT16, 1, 5, NULL },
	{ OPT_cache_size,       "cache-size",       TYPE_ID_UINT64_BYTES_VM, 1 * STRESS_KB, 4 * STRESS_GB, NULL },
	{ OPT_cache_ways,       "cache-ways",       TYPE_ID_UINT32, 1, 1024, NULL },
	{ OPT_class,            "class",            TYPE_ID_STR, 0, 0, NULL },
	{ OPT_compact_memory,   "compact-memory",   TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_dentrystat,       "dentrystat",       TYPE_ID_INT32_TIME, 1, 3600, NULL },
	{ OPT_exclude,	        "exclude",          TYPE_ID_STR, 0, 0, NULL },
	{ OPT_exercise_feature, "exercise-feature", TYPE_ID_STR, 0, 0, NULL },
	{ OPT_exercise_library, "exercise-library", TYPE_ID_STR, 0, 0, NULL },
	{ OPT_exercise_syscall, "exercise-syscall", TYPE_ID_STR, 0, 0, NULL },
	{ OPT_ionice_class,     "ionice-class",     TYPE_ID_STR, 0, 0, NULL },
	{ OPT_ionice_level,     "ionice-level",     TYPE_ID_INT32, 0, 7, NULL },
	{ OPT_iostat,           "iostat",           TYPE_ID_INT32_TIME, 1, 3600, NULL },
	{ OPT_job,	        "job",              TYPE_ID_STR, 0, 0, NULL },
	{ OPT_limit_as,         "limit-as",         TYPE_ID_UINT64_BYTES, 1 * STRESS_MB, RLIM_INFINITY, NULL },
	{ OPT_limit_data,       "limit-data",       TYPE_ID_UINT64_BYTES, 1 * STRESS_MB, RLIM_INFINITY, NULL },
	{ OPT_limit_stack,      "limit-stack",      TYPE_ID_UINT64_BYTES, 1 * STRESS_MB, RLIM_INFINITY, NULL },
	{ OPT_log_file,         "log-file",         TYPE_ID_STR, 0, 0, NULL },
	{ OPT_max_fd,           "max-fd",           TYPE_ID_CALLBACK, 16, 0xffffffffffffffffULL, stress_fs_max_fd },
	{ OPT_mbind,            "mbind",            TYPE_ID_STR, 0, 0, NULL },
	{ OPT_no_madvise,       "no-madvise",       TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_no_madvise_opts,	"no-madvise-opts",  TYPE_ID_STR, 0, 0, NULL },
	{ OPT_oom_avoid_bytes,  "oom-avoid-bytes",  TYPE_ID_SIZE_T_BYTES_VM, 4096, 0xffffffffffffffffULL, NULL },
	{ OPT_pause,            "pause",            TYPE_ID_UINT32_TIME, 0, 0xffffffffULL, NULL },
	{ OPT_permute,          "permute",          TYPE_ID_INT32_CPU_PERCENT, -STRESS_PROCS_MAX, STRESS_PROCS_MAX, NULL },
	{ OPT_quiet,            "quiet",            TYPE_ID_BOOL, 0, 1, NULL },
	{ OPT_raplstat,         "raplstat",         TYPE_ID_INT32_TIME, 1, 3600, NULL },
	{ OPT_random,           "random",           TYPE_ID_INT32_CPU_PERCENT, -STRESS_PROCS_MAX, STRESS_PROCS_MAX, NULL },
	{ OPT_resctrl,          "resctrl",          TYPE_ID_STR, 0, 0, NULL },
	{ OPT_sched,            "sched",            TYPE_ID_STR, 0, 0, NULL },
	{ OPT_sched_deadline,   "sched-deadline",   TYPE_ID_UINT64, 0, 1000000000000000ULL, NULL },
	{ OPT_sched_runtime,    "sched-runtime",    TYPE_ID_UINT64, 0, 1000000000000000ULL, NULL },
	{ OPT_sched_period,     "sched-period",     TYPE_ID_UINT64, 0, 1000000000000000ULL, NULL },
	{ OPT_sched_prio,       "sched-prio",       TYPE_ID_INT32, 1, 99, NULL },
	{ OPT_seed,             "seed",             TYPE_ID_UINT64, 0, 0xffffffffffffffffULL, NULL },
	{ OPT_sequential,       "sequential",       TYPE_ID_INT32_CPU_PERCENT, -STRESS_PROCS_MAX, STRESS_PROCS_MAX, NULL },
	{ OPT_status,           "status",           TYPE_ID_INT32, 1, 3600, NULL },
	{ OPT_taskset,          "taskset",          TYPE_ID_STR, 0, 0, NULL },
	{ OPT_temp_path,        "temp-path",        TYPE_ID_STR, 0, 0, NULL },
	{ OPT_thermalstat,      "thermalstat",      TYPE_ID_INT32_TIME, 1, 3600, NULL },
	{ OPT_timeout,          "timeout",          TYPE_ID_UINT64_TIME, 0, 0xffffffffffffffffULL, NULL },
	{ OPT_timer_slack,      "timer-slack",      TYPE_ID_UINT32, 0, 0xffffffffULL, NULL },
	{ OPT_vmstat,           "vmstat",           TYPE_ID_INT32_TIME, 1, 3600, NULL },
	{ OPT_vmstat_units,     "vmstat-units",     TYPE_ID_STR, 0, 0, NULL },
	{ OPT_with,             "with",             TYPE_ID_STR, 0, 0, NULL },
	{ OPT_yaml,             "yaml",             TYPE_ID_STR, 0, 0, NULL },
	END_OPT,
};

static void MLOCKED_TEXT stress_terminate_handle(int signum);

static const stress_signal_map_t stress_signal_map[] = {
	/* POSIX.1-1990 */
#if defined(SIGHUP)
	{ SIGHUP, 	stress_terminate_handle },
#endif
#if defined(SIGINT)
	{ SIGINT,	stress_terminate_handle },
#endif
#if defined(SIGILL)
	{ SIGILL,	stress_terminate_handle },
#endif
#if defined(SIGQUIT)
	{ SIGQUIT,	stress_terminate_handle },
#endif
#if defined(SIGABRT)
	{ SIGABRT,	stress_terminate_handle },
#endif
#if defined(SIGFPE)
	{ SIGFPE,	stress_terminate_handle },
#endif
#if defined(SIGSEGV)
	{ SIGSEGV,	stress_terminate_handle },
#endif
#if defined(SIGTERM)
	{ SIGTERM,	stress_terminate_handle },
#endif
#if defined(SIGXCPU)
	{ SIGXCPU,	stress_terminate_handle },
#endif
#if defined(SIGXFSZ)
	{ SIGXFSZ,	stress_terminate_handle },
#endif
	/* Linux various */
#if defined(SIGIOT)
	{ SIGIOT,	stress_terminate_handle },
#endif
#if defined(SIGSTKFLT)
	{ SIGSTKFLT,	stress_terminate_handle },
#endif
#if defined(SIGPWR)
	{ SIGPWR,	stress_terminate_handle },
#endif
#if defined(SIGINFO)
	{ SIGINFO,	stress_terminate_handle },
#endif
#if defined(SIGVTALRM)
	{ SIGVTALRM,	stress_terminate_handle },
#endif
#if defined(SIGUSR1)
	{ SIGUSR1,	SIG_IGN },
#endif
#if defined(SIGUSR2)
	{ SIGUSR2,	SIG_IGN },
#endif
#if defined(SIGTTOU)
	{ SIGTTOU,	SIG_IGN },
#endif
#if defined(SIGTTIN)
	{ SIGTTIN,	SIG_IGN },
#endif
#if defined(SIGWINCH)
	{ SIGWINCH,	SIG_IGN },
#endif
};

/* Stressor id values */
enum {
	STRESS_START = -1,
	STRESSORS(STRESSOR_ENUM)
};

/*
 *  Human readable stress test names, can't be const
 *  because name is munged to human readable form
 *  at start
 */
static stress_stressor_t stressors[] = {
	STRESSORS(STRESSOR_ELEM)
};

/*
 *  Different stress classes
 */
static const stress_class_info_t stress_classes[] = {
	{ CLASS_COMPUTE,	"compute" },
	{ CLASS_CPU_CACHE,	"cpu-cache" },
	{ CLASS_CPU,		"cpu" },
	{ CLASS_DEV,		"device" },
	{ CLASS_FILESYSTEM,	"filesystem" },
	{ CLASS_FP,		"fp" },
	{ CLASS_GPU,		"gpu" },
	{ CLASS_HOT,		"hot" },
	{ CLASS_INTEGER,	"integer" },
	{ CLASS_INTERRUPT,	"interrupt" },
	{ CLASS_IO,		"io" },
	{ CLASS_IPC,		"ipc" },
	{ CLASS_MEMORY,		"memory" },
	{ CLASS_NETWORK,	"network" },
	{ CLASS_OS,		"os" },
	{ CLASS_PIPE_IO,	"pipe" },
	{ CLASS_SCHEDULER,	"scheduler" },
	{ CLASS_SEARCH,		"search" },
	{ CLASS_SECURITY,	"security" },
	{ CLASS_SIGNAL,		"signal" },
	{ CLASS_SORT,		"sort" },
	{ CLASS_SOUND,		"sound" },
	{ CLASS_TLB,		"tlb" },
	{ CLASS_VECTOR,		"vector" },
	{ CLASS_VM,		"vm" },
};

/*
 *  Generic help options
 */
static const stress_help_t help_generic[] = {
	{ NULL,		"abort",		"abort all stressors if any stressor fails" },
	{ NULL,		"aggressive",		"enable all aggressive options" },
	{ NULL,		"autogroup",		"set /proc/self/autogroup when nice(2) is used" },
	{ "a N",	"all N",		"start N workers of each stress test" },
	{ "b N",	"backoff N",		"wait of N microseconds before work starts" },
	{ NULL,		"buddystat S",		"show Linux buddy allocator info every S seconds" },
	{ NULL,		"buildinfo",		"show build information" },
	{ NULL,		"c-states",		"report CPU C-state residencies" },
	{ NULL,		"change-cpu",		"force child processes to use different CPU to that of parent" },
	{ NULL,		"class name",		"specify a class of stressors, use with --sequential" },
	{ NULL,		"compact-memory",	"attempt to compact memory before stressor is started" },
	{ NULL,		"config",		"show build configuration settings" },
	{ NULL,		"dentrystat S",		"show Linux dentry cache usage info every S seconds"  },
	{ "n",		"dry-run",		"do not run" },
	{ NULL,		"drop-caches",		"drop page cache, inode and dentry caches (Linux only)" },
	{ NULL,		"exercised",		"show features, libraries and system calls used by a stressor" },
	{ NULL,		"exercise-feature list","select stressors by a list of stress features" },
	{ NULL,		"exercise-library list","select stressors by a list of libraries used" },
	{ NULL,		"exercise-syscall list","select stressors by a list of system calls heavily used" },
	{ NULL,		"ftrace",		"enable kernel function call tracing" },
	{ "h",		"help",			"show help" },
	{ NULL,		"ignite-cpu",		"alter kernel controls to make CPU run hot" },
	{ NULL,		"interrupts",		"check for error interrupts" },
	{ NULL,		"ionice-class C",	"specify ionice class (idle, besteffort, realtime)" },
	{ NULL,		"ionice-level L",	"specify ionice level (0 max, 7 min)" },
	{ NULL,		"ios",			"report I/O average read/write rates" },
	{ "I",		"iostat S",		"show I/O statistics every S seconds" },
	{ "j",		"job jobfile",		"run the named jobfile" },
	{ NULL,		"keep-files",		"do not remove files or directories" },
	{ "k",		"keep-name",		"keep stress worker names to be 'stress-ng'" },
	{ "K",		"klog-check",		"check kernel message log for errors" },
	{ NULL,		"ksm",			"enable kernel samepage merging" },
	{ NULL,		"limit-as N",		"set size limit on process's address space usage" },
	{ NULL,		"limit-data N",		"set size limit on process's data segment usage" },
	{ NULL,		"limit-stack N",	"set size limit on process's stack usage" },
	{ NULL,		"log-brief",		"less verbose log messages" },
	{ "L",		"log-file filename",	"log messages to a log file" },
	{ NULL,		"log-lockless",		"log messages without message locking" },
	{ NULL,		"make-it-fail",		"enable per stressor process fault injection failures" },
	{ NULL,		"maximize",		"enable maximum stress options" },
	{ NULL,		"max-fd N",		"set maximum file descriptor limit" },
	{ NULL,		"mbind",		"set NUMA memory binding to specific nodes" },
	{ "M",		"metrics",		"print pseudo metrics of activity" },
	{ NULL,		"metrics-brief",	"enable metrics and only show non-zero results" },
	{ NULL,		"minimize",		"enable minimal stress options" },
	{ NULL,		"no-madvise",		"don't use random madvise options for each mmap" },
	{ NULL,		"no-madvise-opts list",	"specify a list of madvise advice not to use" },
	{ NULL,		"no-oom-adjust",	"disable all forms of out-of-memory score adjustments" },
	{ NULL,		"no-rand-seed",		"seed random numbers with the same constant" },
	{ NULL,		"oom-avoid",		"try to avoid stressors from being OOM'd" },
	{ NULL,		"oom-avoid-bytes N",	"number of bytes free to stop further memory allocations" },
	{ NULL,		"oom-no-child",		"disable sub-child process for OOM'able stressors" },
	{ NULL,		"oomable",		"do not respawn a stressor if it gets OOM'd" },
	{ NULL,		"page-in",		"touch allocated pages that are not in core" },
	{ NULL,		"parallel N",		"synonym for 'all N'" },
	{ NULL,		"pathological",		"enable stressors that are known to hang a machine" },
	{ NULL,		"pause N",		"pause N seconds between each stressor start" },
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	{ NULL,		"perf",			"display perf statistics" },
#endif
	{ NULL,		"permute N",		"run permutations of stressors with N stressors per permutation" },
	{ NULL,		"progress",		"show run progress" },
	{ "q",		"quiet",		"quiet output" },
	{ "r",		"random N",		"start N random workers" },
	{ NULL,		"randprocname",		"randomize stressor process name" },
	{ NULL,		"rapl",			"report RAPL power domain measurements over entire run (Linux x86 only)" },
	{ NULL,		"raplstat S",		"show RAPL power domain stats every S seconds (Linux x86 only)" },
	{ NULL,		"resctrl list",		"specify resource control cache partitioning" },
	{ NULL,		"sched type",		"set scheduler type" },
	{ NULL,		"sched-prio N",		"set scheduler priority level N" },
	{ NULL,		"sched-period N",	"set period for SCHED_DEADLINE to N nanosecs (Linux only)" },
	{ NULL,		"sched-runtime N",	"set runtime for SCHED_DEADLINE to N nanosecs (Linux only)" },
	{ NULL,		"sched-deadline N",	"set deadline for SCHED_DEADLINE to N nanosecs (Linux only)" },
	{ NULL,		"sched-reclaim",        "set reclaim cpu bandwidth for deadline scheduler (Linux only)" },
	{ NULL,		"seed N",		"set the random number generator seed with a 64 bit value" },
	{ NULL,		"settings",		"report option settings" },
	{ NULL,		"sequential N",		"run all stressors one by one, invoking N of them" },
	{ NULL,		"skip-silent",		"silently skip unimplemented stressors" },
	{ NULL,		"smart",		"show changes in S.M.A.R.T. data" },
	{ NULL,		"sn",			"use scientific notation for metrics" },
	{ NULL,		"status S",		"show stress-ng progress status every S seconds" },
	{ NULL,		"stderr",		"all output to stderr" },
	{ NULL,		"stdout",		"all output to stdout (now the default)" },
	{ NULL,		"stressor-time",	"log start and end run times of each stressor" },
	{ NULL,		"stressors",		"show available stress tests" },
#if defined(HAVE_SYSLOG_H)
	{ NULL,		"syslog",		"log messages to the syslog" },
#endif
	{ NULL,		"taskset",		"use specific CPUs (set CPU affinity)" },
	{ NULL,		"temp-path path",	"specify path for temporary directories and files" },
	{ NULL,		"thermalstat S",	"show CPU and thermal load stats every S seconds" },
	{ NULL,		"thrash",		"force all pages in causing swap thrashing" },
	{ "t N",	"timeout T",		"timeout after T seconds" },
	{ NULL,		"timer-slack N",	"set slack slack to N nanoseconds, 0 for default" },
	{ NULL,		"times",		"show run time summary at end of the run" },
	{ NULL,		"timestamp",		"timestamp log output " },
#if defined(STRESS_THERMAL_ZONES)
	{ NULL,		"tz",			"collect temperatures from thermal zones (Linux only)" },
#endif
	{ "v",		"verbose",		"verbose output" },
	{ NULL,		"verify",		"verify results (not available on all tests)" },
	{ NULL,		"verifiable",		"show stressors that enable verification via --verify" },
	{ "V",		"version",		"show version" },
	{ NULL,		"vmstat S",		"show memory and process statistics every S seconds" },
	{ NULL,		"vmstat-units U",	"vmstat memory units, one of k | m | g | t | p | e" },
	{ "w",		"with list",		"specify stressors to run with --all, --seq, --permute" },
	{ "x",		"exclude list",		"list of stressors to exclude (not run)" },
	{ "w",		"with list",		"list of stressors to invoke (use with --seq or --all)" },
	{ "Y",		"yaml file",		"output results to YAML formatted file" },
	{ NULL,		NULL,			NULL }
};

/*
 *  stress_reseed()
 *	reseed using opt_seed if --seed is used, otherwise
 *	using the mwc reseed
 */
static void stress_reseed(void)
{
	if (g_opt_flags & OPT_FLAGS_SEED) {
		const uint32_t mask = 0xffffffffUL;
		uint32_t w = (uint32_t)((opt_seed >> 32) & mask);
		uint32_t z = (uint32_t)(opt_seed & mask);
		stress_mwc_seed_set(w, z);
	} else {
		stress_mwc_reseed();
	}
}

/*
 *  stress_drop_caches()
 *	drop drop page cache, inode and dentry caches
 */
static void stress_drop_caches(void)
{
	if (g_opt_flags & OPT_FLAGS_DROP_CACHES)
		(void)stress_fs_drop_caches(STRESS_DROP_CACHE_ALL);
}

/*
 *  stress_ksm_merge()
 *	kernel same memory merge
 */
static void stress_ksm_merge(void)
{
	if (g_opt_flags & OPT_FLAGS_KSM)
		stress_memory_ksm_merge(1);
}

/*
 *  stress_stats_hash_table_alloc()
 *	allocate a prime sized stress_stats_t hash table based
 *	on a hint of n elements
 */
static int COLD stress_stats_hash_table_alloc(void)
{
	stress_stats_hash.size = (size_t)stress_prime64_next_get((uint64_t)stress_stressor_list.n_instances);
	stress_stats_hash.table = (stress_stats_t **)calloc(stress_stats_hash.size, sizeof(*stress_stats_hash.table));
	if (UNLIKELY(stress_stats_hash.table == NULL)) {
		pr_err("failed to allocate %zu sized stats hash table\n", stress_stats_hash.size);
		return -1;
	}
	return 0;
}

/*
 *  stress_stats_hash_table_free()
 *	free tress_stats_t hash table
 */
static inline void COLD stress_stats_hash_table_free(void)
{
	free(stress_stats_hash.table);
	stress_stats_hash.table = NULL;
	stress_stats_hash.size = 0;
}

/*
 *  stress_stats_pid_to_hash()
 *	generate a hash based on a unique PID
 */
static inline size_t stress_stats_pid_to_hash(const pid_t pid)
{
	return (size_t)pid % stress_stats_hash.size;
}

/*
 *  stress_stats_pid_find()
 *	find the associated stress_stats_t struct for a given PID
 */
static inline stress_stats_t *stress_stats_pid_find(const pid_t pid)
{
	const size_t hash = stress_stats_pid_to_hash(pid);
	register stress_stats_t *stats = stress_stats_hash.table[hash];

	while (stats && (stats->s_pid.pid != pid))
		stats = stats->hash_next;

	return stats;
}

/*
 *  stress_args_pid_find()
 *	return args of a given stressor pid, NULL if can't find
 */
stress_args_t *stress_args_pid_find(const pid_t pid)
{
	stress_stats_t *stats = stress_stats_pid_find(pid);

	if (UNLIKELY(stats == NULL))
		return NULL;
	return &stats->args;
}

/*
 *  stress_stats_hash_table_add()
 *	add stats to the stress_stats hash table
 */
static inline void stress_stats_hash_table_add(stress_stats_t *stats)
{
	const size_t hash = stress_stats_pid_to_hash(stats->s_pid.pid);

	stats->hash_next = stress_stats_hash.table[hash];
	stress_stats_hash.table[hash] = stats;
}

/*
 *  stress_hash_checksum()
 *	generate a hash of the checksum data
 */
static inline uint32_t stress_hash_checksum(stress_counter_t *count)
{
	return stress_hash_jenkin((uint8_t *)count, sizeof(*count));
}

/*
 *  stress_stressor_list_item_remove()
 *	remove stressor from stressor list, returns next item in list
 */
static stress_list_item_t *stress_stressor_list_item_remove(stress_list_item_t *item)
{
	stress_list_item_t *next;

	if (stress_stressor_list.head == item)
		stress_stressor_list.head = item->next;
	if (stress_stressor_list.tail == item)
		stress_stressor_list.tail = item->prev;

	next = item->next;
	if (item->prev)
		item->prev->next = next;
	if (next)
		next->prev = item->prev;

	stress_stressor_list.n_items--;
	stress_stressor_list.n_instances -= item->instances;
	free(item);
	return next;
}

/*
 *  stress_class_id_get()
 *	find the class id of a given class name
 */
static uint32_t PURE stress_class_id_get(const char *const str)
{
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stress_classes); i++) {
		if (!shim_strcmp(stress_classes[i].name, str))
			return stress_classes[i].classifier;
	}
	return 0;
}

/*
 *  stress_stressor_find()
 *	return of stressor that matches
 *	the given stressor name, return -1;
 */
ssize_t stress_stressor_find(const char *name)
{
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		if (!stress_strcmp_munged(name, stressors[i].name))
			return (ssize_t)i;
	}
	return (ssize_t)-1;
}

/*
 *  stress_exclude()
 *  	parse -x --exclude exclude list
 */
static int COLD stress_exclude(void)
{
	char *str;
	char *token;
	char *opt_exclude = NULL;
	char *saveptr = NULL;

	if (!stress_setting_get("exclude", &opt_exclude))
		return 0;

	for (str = opt_exclude; (token = shim_strtok_r(str, ",", &saveptr)) != NULL; str = NULL) {
		stress_list_item_t *item = stress_stressor_list.head;

		if (stress_stressor_find(token) < 0) {
			(void)fprintf(stderr, "exclude option specifies unknown stressor: '%s'\n", token);
			return -1;
		}

		while (item) {
			stress_list_item_t *next = item->next;

			if (!stress_strcmp_munged(token, item->stressor->name)) {
				stress_stressor_list_item_remove(item);
				break;
			}
			item = next;
		}
	}
	return 0;
}

/*
 *  stress_bogo_max_ops_zero()
 *	zero'ing all the bogo_max_ops stops all stressors
 *	that are checking on stress_continue()
 */
void COLD stress_bogo_max_ops_zero(void)
{
	stress_list_item_t *item;

	for (item = stress_stressor_list.head; item; item = item->next) {
		register int32_t i;

		for (i = 0; i < item->instances; i++)
			stress_bogo_stop(&item->stats[i]->args);
	}
}

/*
 *  stress_stressors_force_sigkill()
 *	keep track signals sent, turn signum to SIGKILL after 5 tries
 */
static inline void stress_stressors_force_sigkill(int *signum)
{
	static int count = 0;
	static double kill_last = 0.0;

	/* multiple calls will always fallback to SIGKILL */
	if (getpid() == main_pid) {
		const double t_now = stress_time_now();
		const double t_delta = t_now - kill_last;

		/* Throttle spammy messages to 1/10th second */
		kill_last = t_now;
		if (t_delta > 0.10) {
			const uint32_t total = g_shared->instance_count.started +
					       g_shared->instance_count.exited;

			if (count == 0) {
				pr_inf("stopping %" PRIu32 " stressors\n", total);
			} else {
				pr_inf("stopping %" PRIu32 " of %" PRIu32 " stressors (%" PRIu32 " terminated)%s\n",
					g_shared->instance_count.started,
					total,
					g_shared->instance_count.exited,
					(count > 5) ? ", please be patient" : "");
			}
		}
	}
	if (count++ > 5)
		*signum = SIGKILL;
}

/*
 *  stress_stressors_kill()
 * 	kill stressor tasks using signal sig
 */
static void stress_stressors_kill(const int sig, const bool force_sigkill)
{
	int signum = sig;
	stress_list_item_t *item;

	if (force_sigkill)
		stress_stressors_force_sigkill(&signum);

	for (item = stress_stressor_list.head; item; item = item->next) {
		int32_t i;

		for (i = 0; i < item->instances; i++) {
			stress_stats_t *const stats = item->stats[i];
			const pid_t pid = stats->s_pid.pid;

			/* Don't kill -1 (group), or init processes! */
			if ((pid > 1) && !stats->s_pid.reaped && !stats->signalled) {
				(void)shim_kill(pid, signum);
				stats->signalled = true;
			}
		}
	}
}

/*
 *  stress_sigint_handler()
 *	catch signals and set flag to break out of stress loops
 */
static void MLOCKED_TEXT stress_sigint_handler(int signum)
{
	const int saved_errno = errno;

	(void)signum;

	if (LIKELY(g_shared != NULL))
		g_shared->caught_sigint = true;
	stress_continue_set_flag(false);

	/* Send alarm to all stressors */
	stress_stressors_kill(SIGALRM, true);

	errno = saved_errno;
}

/*
 *  stress_sigalrm_handler()
 *	handle signal in parent process, don't block on waits
 */
static void MLOCKED_TEXT stress_sigalrm_handler(int signum)
{
	const int saved_errno = errno;

	if (LIKELY(g_shared != NULL)) {
		g_shared->caught_sigint = true;
		if ((sigalarmed) && (!*sigalarmed)) {
			g_shared->instance_count.alarmed++;
			*sigalarmed = true;
		}
	}
	stress_bogo_max_ops_zero();

	if (getpid() == main_pid) {
		/* Parent */
		stress_stressors_kill(SIGALRM, false);
	} else {
		/* Child */
		stress_signal_stop_stressing_realarm(signum);
	}

	errno = saved_errno;
}

/*
 *  stress_signals_block()
 *	block signals
 */
static void COLD stress_signals_block(void)
{
	sigset_t set;

	(void)sigfillset(&set);
	(void)sigprocmask(SIG_SETMASK, &set, NULL);
}

#if defined(SA_SIGINFO)
/*
 *  stress_sigalrm_action_handler()
 *	handle SIGALRM signal
 */
static void MLOCKED_TEXT stress_sigalrm_action_handler(
	const int signum,
	siginfo_t *info,
	void *ucontext)
{
	const int saved_errno = errno;

	(void)ucontext;

	if (g_shared && 			/* shared mem initialized */
	    !g_shared->caught_sigint &&		/* and SIGINT not already handled */
	    info && 				/* and info is valid */
	    (info->si_code == SI_USER) &&	/* and not from kernel SIGALRM */
	    (!sigalrm_info.triggered)) {	/* and not already handled */
		sigalrm_info.code = info->si_code;
		sigalrm_info.pid = info->si_pid;
		sigalrm_info.uid = info->si_uid;
		(void)gettimeofday(&sigalrm_info.when, NULL);
		sigalrm_info.triggered = true;
	}
	stress_sigalrm_handler(signum);

	errno = saved_errno;
}
#endif

#if defined(SIGUSR2)
/*
 *  stress_stats_handler()
 *	dump current system stats to stdout
 */
static void MLOCKED_TEXT stress_stats_handler(int signum)
{
	stress_memory_info_t memory_info;
	stress_load_average_info_t load_average_info;
	static char buffer[80];
	char *hdr = buffer;
	const int fd = pr_fd();
	int len = 0;
	int ret;
#if defined(HAVE_ATOMIC_ADD_FETCH) &&	\
    defined(__ATOMIC_RELAXED)
	static int counter = 0;
#endif
	const int saved_errno = errno;

	(void)signum;

	if (fd < 0)
		return;
#if defined(HAVE_ATOMIC_ADD_FETCH) &&	\
    defined(__ATOMIC_RELAXED)
	if (__atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED) > 1)
		return;
#endif
	*hdr = '\0';
	ret = snprintf(buffer, sizeof(buffer), "%s: info:  [%" PRIdMAX "] ",
		g_prog_name, (intmax_t)getpid());
	if (LIKELY(ret > 0)) {
		hdr += ret;
		len += ret;
	}
	if (LIKELY(stress_load_average_get(&load_average_info) == 0)) {
		ret = snprintf(hdr, sizeof(buffer) - len,
			"Load Average: %.2f %.2f %.2f\n",
			load_average_info.min1,
			load_average_info.min5,
			load_average_info.min15);
		if (ret > 0)
			VOID_RET(ssize_t, write(fd, buffer, len + ret));
	}
	stress_memory_info_get(&memory_info);
	if ((memory_info.totalmem > 0) || (memory_info.freeswap > 0)) {
		ret = snprintf(hdr, sizeof(buffer) - len,
			"Mem Free: %zu MB, Mem Total: %zu MB\n",
			memory_info.freemem / (size_t)STRESS_MB,
			memory_info.totalmem / (size_t)STRESS_MB);
		if (ret > 0)
			VOID_RET(ssize_t, write(fd, buffer, len + ret));
	}
	if ((memory_info.freeswap > 0) || (memory_info.totalswap > 0)) {
		ret = snprintf(hdr, sizeof(buffer) - len,
			"Swap Free: %zu MB, Swap Total: %zu MB\n",
			memory_info.freeswap / (size_t)STRESS_MB,
			memory_info.totalswap / (size_t)STRESS_MB);
		if (ret > 0)
			VOID_RET(ssize_t, write(fd, buffer, len + ret));
	}
#if defined(HAVE_ATOMIC_ADD_FETCH) &&	\
    defined(__ATOMIC_RELAXED)
	(void)__atomic_sub_fetch(&counter, 1, __ATOMIC_RELAXED);
#endif

	errno = saved_errno;
}
#endif

/*
 *  stress_handler_set()
 *	set signal handler to catch SIGINT, SIGALRM, SIGHUP
 */
static int COLD stress_handler_set(const char *stress, const bool child)
{
#if defined(SA_SIGINFO)
	struct sigaction sa;
#endif
	if (UNLIKELY(stress_signal_handler(stress, SIGINT, stress_sigint_handler, NULL) < 0))
		return -1;
	if (UNLIKELY(stress_signal_handler(stress, SIGHUP, stress_sigint_handler, NULL) < 0))
		return -1;
#if defined(SIGUSR2)
	if (!child) {
		if (stress_signal_handler(stress, SIGUSR2,
			stress_stats_handler, NULL) < 0) {
			return -1;
		}
	}
#endif
#if defined(SA_SIGINFO)
	(void)shim_memset(&sa, 0, sizeof(sa));
	(void)sigemptyset(&sa.sa_mask);
	/*
	 *  Signals intended to stop stress-ng should never be interrupted
	 *  by a signal with a handler which may not return to the caller.
	 */
	stress_signal_longjump_mask(&sa.sa_mask);
	sa.sa_sigaction = stress_sigalrm_action_handler;
	sa.sa_flags = SA_SIGINFO;
	if (UNLIKELY(sigaction(SIGALRM, &sa, NULL) < 0)) {
		pr_fail("%s: sigaction SIGALRM failed, errno=%d (%s)\n",
                        stress, errno, strerror(errno));
	}
#else
	if (UNLIKELY(stress_signal_handler(stress, SIGALRM, stress_sigalrm_handler, NULL) < 0))
		return -1;
#endif
	return 0;
}

/*
 *  stress_version()
 *	print program version info
 */
static void COLD stress_version(void)
{
	(void)printf("%s, version " VERSION " (%s, %s)%s\n",
		g_prog_name, stress_compiler_get(), stress_uname_info_get(),
		stress_is_dev_tty(STDOUT_FILENO) ? "" : " \U0001F4BB\U0001F525");
}

/*
 *  stress_usage_help()
 *	show generic help information
 */
static void COLD stress_usage_help(const stress_help_t help_info[])
{
	size_t i;
	const int cols = stress_tty_width_get();

	for (i = 0; help_info[i].description; i++) {
		char opt_s[10] = "";
		int wd = 0;
		bool first = true;
		const char *ptr;
		const char *space = NULL;
		const char *start = help_info[i].description;

		if (UNLIKELY(!start))
			continue;

		if (help_info[i].opt_s)
			(void)snprintf(opt_s, sizeof(opt_s), "-%s,",
					help_info[i].opt_s);
		(void)printf("%-6s--%-22s", opt_s, help_info[i].opt_l);

		for (ptr = start; *ptr; ptr++) {
			if (*ptr == ' ')
				space = ptr;
			wd++;
			if (wd >= cols - 30) {
				const size_t n = space ? (size_t)(space - start) : (size_t)(ptr - start);

				if (!first)
					(void)printf("%-30s", "");
				first = false;
				(void)printf("%*.*s\n", (int)n, (int)n, start);
				if (space)
					start = space + 1;
				wd = 0;
			}
		}
		if (start != ptr) {
			const int n = (int)(ptr - start);

			if (!first)
				(void)printf("%-30s", "");
			(void)printf("%*.*s\n", n, n, start);
		}
	}
}

/*
 *  stress_verifiable_mode()
 *	show the stressors that are verified by their verify mode
 */
static void COLD stress_verifiable_mode(const stress_verify_t mode)
{
	size_t i;
	bool space = false;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		if (stressors[i].info->verify == mode) {
			(void)printf("%s%s", space ? " " : "", stressors[i].name);
			space = true;
		}
	}
	(void)putchar('\n');
}

/*
 *  stress_verfiable()
 *	show the stressors that have --verify ability
 */
static inline void COLD stress_verifiable(void)
{
	(void)printf("verification always enabled:\n");
	stress_verifiable_mode(VERIFY_ALWAYS);
	(void)printf("\nverification enabled by --verify option:\n");
	stress_verifiable_mode(VERIFY_OPTIONAL);
	(void)printf("\nverification not implemented:\n");
	stress_verifiable_mode(VERIFY_NONE);
}

/*
 *  stress_stressor_usage_help()
 *	show per stressor help information
 */
static void COLD stress_stressor_usage_help(void)
{
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		if (stressors[i].info->help)
			stress_usage_help(stressors[i].info->help);
	}
}

/*
 *  stress_stressor_names_show()
 *	show stressor names
 */
static inline void COLD stress_stressor_names_show(void)
{
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++)
		(void)printf("%s%s", i ? " " : "", stressors[i].name);
	(void)putchar('\n');
}

/*
 *  stress_usage()
 *	print some help
 */
static void NORETURN COLD stress_usage(void)
{
	stress_version();
	(void)printf("\nusage: %s [OPTION [ARG]]\n", g_prog_name);
	(void)printf("\ngeneral control options:\n");
	stress_usage_help(help_generic);
	(void)printf("\nstressor specific options:\n");
	stress_stressor_usage_help();
	(void)printf("\nexample: %s --cpu 8 --iomix 4 --vm 2 --vm-bytes 128M "
		"--fork 4 --timeout 10s\n\n"
		"note: sizes can be suffixed with B, K, M, G and times with "
		"s, m, h, d, y\n", g_prog_name);
	stress_setting_free();
	exit(EXIT_SUCCESS);
}

/*
 *  stress_opt_name_find()
 *	find name associated with an option value
 */
static const char PURE *stress_opt_name_find(const int opt_val)
{
	size_t i;

	for (i = 0; stress_long_options[i].name; i++)
		if (stress_long_options[i].val == opt_val)
			return stress_long_options[i].name;

	return "unknown";
}

/*
 *  stress_stressor_finished()
 *	mark a stressor process as complete
 */
static inline void stress_stressor_finished(pid_t *pid)
{
	*pid = 0;
	g_shared->instance_count.reaped++;
}

/*
 *  stress_exit_status_to_string()
 *	map stress-ng exit status returns into text
 */
static const char * PURE stress_exit_status_to_string(const int status)
{
	typedef struct {
		const int status;		/* exit status */
		const char *description;	/* exit description */
	} stress_exit_status_map_t;

	static const stress_exit_status_map_t stress_exit_status_map[] = {
		{ EXIT_SUCCESS,			"success" },
		{ EXIT_FAILURE,			"stress-ng core failure " },
		{ EXIT_NOT_SUCCESS,		"stressor failed" },
		{ EXIT_NO_RESOURCE,		"no resources" },
		{ EXIT_NOT_IMPLEMENTED,		"not implemented" },
		{ EXIT_SIGNALED,		"killed by signal" },
		{ EXIT_BY_SYS_EXIT,		"stressor terminated using _exit()" },
		{ EXIT_METRICS_UNTRUSTWORTHY,	"metrics may be untrustworthy" },
	};
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stress_exit_status_map); i++) {
		if (status == stress_exit_status_map[i].status)
			return stress_exit_status_map[i].description;
	}
	return "unknown";
}

/*
 *  stress_wait_reap_count()
 *	determine number of children that are pending reaping
 */
static int32_t stress_wait_reap_count(stress_list_item_t *stressors_list)
{
	int32_t reap_count = 0;
	stress_list_item_t *item;

	for (item = stressors_list; item; item = item->next) {
		int32_t j;

		if (item->ignore_permute)
			continue;

		for (j = 0; j < item->instances; j++) {
			stress_stats_t const * const stats = item->stats[j];

			if ((stats->s_pid.pid > 0) && !stats->s_pid.reaped)
				reap_count++;
		}
	}
	return reap_count;
}

/*
 *   stress_wait_status()
 *	handle child wait status
 */
static void stress_wait_status(
	stress_stats_t *stats,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	int status;
	int wexit_status;
	bool do_abort = false;
	stress_list_item_t *item = stats->item;
	const char *name = item->stressor->name;
	const pid_t pid = stats->s_pid.pid;

	/* not reaped, don't bother */
	if (!stats->s_pid.reaped) {
		pr_warn("stress-ng: wait status check on pid %" PRIdMAX " that has not been waited for\n",
			(intmax_t)stats->s_pid.pid);
		return;
	}

	status = stats->s_pid.wait_status;
	wexit_status = WEXITSTATUS(status);

	if (WIFSIGNALED(status)) {
#if defined(WTERMSIG)
		const int wterm_signal = WTERMSIG(status);

		if (wterm_signal != SIGALRM) {
			const char *signame = stress_signal_str(wterm_signal);

			pr_dbg("%s: [%" PRIdMAX "] terminated on %s\n",
				name, (intmax_t)pid, signame);
		}
#else
		pr_dbg("%s [%" PRIdMAX "] terminated on signal\n",
			name, (intmax_t)pid);
#endif
		/*
		 *  If the stressor got killed by OOM or SIGKILL
		 *  then somebody outside of our control nuked it
		 *  so don't necessarily flag that up as a direct
		 *  failure.
		 */
		if (stress_process_oomed(pid)) {
			pr_dbg("%s: [%" PRIdMAX "] killed by the OOM killer\n",
				name, (intmax_t)pid);
		} else if (wterm_signal == SIGKILL) {
			pr_dbg("%s: [%" PRIdMAX "] possibly killed by the OOM killer\n",
				name, (intmax_t)pid);
		} else if (wterm_signal != SIGALRM) {
			*success = false;
			/* force EXIT_SIGNALED */
			wexit_status = EXIT_SIGNALED;
		}
	}

	switch (wexit_status) {
	case EXIT_SUCCESS:
		item->status[STRESS_STRESSOR_STATUS_PASSED]++;
		break;
	case EXIT_NO_RESOURCE:
		item->status[STRESS_STRESSOR_STATUS_SKIPPED]++;
		pr_warn_skip("%s: [%" PRIdMAX "] aborted early, no system resources\n",
			name, (intmax_t)pid);
		*resource_success = false;
		do_abort = true;
		break;
	case EXIT_NOT_IMPLEMENTED:
		item->status[STRESS_STRESSOR_STATUS_SKIPPED]++;
		do_abort = false;
		break;
	case EXIT_SIGNALED:
		item->status[STRESS_STRESSOR_STATUS_FAILED]++;
		do_abort = true;
		*success = false;
#if defined(STRESS_REPORT_EXIT_SIGNALED)
		pr_dbg("%s: [%" PRIdMAX "] aborted via a termination signal\n",
			name, (intmax_t)pid);
#endif
		break;
	case EXIT_BY_SYS_EXIT:
		item->status[STRESS_STRESSOR_STATUS_FAILED]++;
		pr_dbg("%s: [%" PRIdMAX "] aborted via exit() which was not expected\n",
			name, (intmax_t)pid);
		do_abort = true;
		break;
	case EXIT_METRICS_UNTRUSTWORTHY:
		item->status[STRESS_STRESSOR_STATUS_BAD_METRICS]++;
		*metrics_success = false;
		break;
	case EXIT_FAILURE:
		item->status[STRESS_STRESSOR_STATUS_FAILED]++;
		/*
		 *  Stressors should really return EXIT_NOT_SUCCESS
		 *  as EXIT_FAILURE should indicate a core stress-ng
		 *  problem.
		 */
		wexit_status = EXIT_NOT_SUCCESS;
		goto wexit_status_default;
	default:
wexit_status_default:
		pr_err("%s: [%" PRIdMAX "] terminated with an error, exit status=%d (%s)\n",
			name, (intmax_t)pid, wexit_status,
			stress_exit_status_to_string(wexit_status));
		*success = false;
		do_abort = true;
		break;
	}
	if ((g_opt_flags & OPT_FLAGS_ABORT) && do_abort) {
		stress_continue_set_flag(false);
		stress_stressors_kill(SIGALRM, true);
	}

	stress_stressor_finished(&stats->s_pid.pid);
	pr_dbg("%s: [%" PRIdMAX "] terminated (%s)\n",
		name, (intmax_t)pid,
		stress_exit_status_to_string(wexit_status));
}

/*
 *  stress_child_wait()
 *	wait for a child, if one has successfully been
 *	waited for, mark as reaped
 */
static stress_stats_t *stress_child_wait(
	const int flag,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	int status;
	pid_t pid;

	pid = waitpid(-1, &status, flag);
	if (LIKELY(pid > 0)) {
		stress_stats_t *stats = stress_stats_pid_find(pid);

		if (stats) {
			stress_args_t *args = &stats->args;
			stats->s_pid.reaped = true;
			stats->s_pid.wait_status = status;

			stress_wait_status(stats, success, resource_success, metrics_success);
			(void)stress_fs_clean_dir(args->name, args->pid, args->instance, false);

			return stats;
		}
	}
	return NULL;
}


#if defined(HAVE_SCHED_GETAFFINITY) &&	\
    NEED_GLIBC(2,3,0)
/*
 *  stress_aggressive_wait()
 *	while waiting for stressors to complete add some aggressive
 *	CPU affinity changing to exercise the scheduler placement
 */
static void stress_aggressive_wait(
	const int32_t ticks_per_sec,
	stress_list_item_t *stressors_list,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	cpu_set_t proc_mask;
	const useconds_t usec_sleep =
		ticks_per_sec ? 1000000 / ((useconds_t)ticks_per_sec) : 1000000 / 1000;
	int32_t reap_count = stress_wait_reap_count(stressors_list);

	pr_dbg("changing stressor cpu affinity every %lu usecs\n", (unsigned long int)usec_sleep);

	for (;;) {
		stress_stats_t *stats;
		int32_t cpus;
		int32_t cpu_num;
		cpu_set_t mask;

		/*
		 *  If we can't get the mask, then don't do
		 *  any affinity twiddling
		 */
		if (UNLIKELY(sched_getaffinity(0, sizeof(proc_mask), &proc_mask) < 0))
			return;
		if (UNLIKELY(!CPU_COUNT(&proc_mask)))	/* Highly unlikely */
			return;

		(void)shim_usleep(usec_sleep);

		stats = stress_child_wait(WNOHANG, success, resource_success, metrics_success);
		if (stats)
			reap_count--;
		if (reap_count <= 0)
			return;

		if (!stats)
			continue;

		cpus = stress_cpus_configured_get();
		do {
			cpu_num = (int32_t)stress_mwc32modn(cpus);
		} while (!(CPU_ISSET(cpu_num, &proc_mask)));

		CPU_ZERO(&mask);
		CPU_SET(cpu_num, &mask);

		/* may fail if child has just died, just continue */
		(void)sched_setaffinity(stats->s_pid.pid, sizeof(mask), &mask);
		(void)shim_sched_yield();
	}
}
#endif

/*
 *  stress_stressors_wait()
 * 	wait for stressor child processes
 */
static void stress_stressors_wait(
	stress_pid_t *s_pids_head,
	const int32_t ticks_per_sec,
	stress_list_item_t *stressors_list,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	int32_t reap_count = 0;

	stress_sync_start_cont_list(s_pids_head);

#if defined(HAVE_SCHED_GETAFFINITY) &&	\
    NEED_GLIBC(2,3,0)
	/*
	 *  On systems that support changing CPU affinity
	 *  we keep on moving processes between processors
	 *  to impact on memory locality (e.g. NUMA) to
	 *  try to thrash the system when in aggressive mode
	 */
	if (g_opt_flags & (OPT_FLAGS_AGGRESSIVE | OPT_FLAGS_TASKSET_RANDOM))
		stress_aggressive_wait(ticks_per_sec, stressors_list, success, resource_success, metrics_success);
#else
	(void)ticks_per_sec;
#endif
	reap_count = stress_wait_reap_count(stressors_list);
	while (reap_count > 0) {
		const stress_stats_t *stats;

		stats = stress_child_wait(0, success, resource_success, metrics_success);
		if (stats)
			reap_count--;
	}

	if (g_opt_flags & OPT_FLAGS_IGNITE_CPU)
		stress_ignite_cpu_stop();
}

/*
 *  stress_terminate_handle()
 *	catch terminating signals
 */
static void MLOCKED_TEXT stress_terminate_handle(int signum)
{
	static char buf[128];
	const int fd = pr_fd();
	const int saved_errno = errno;

	stress_continue_set_flag(false);

	switch (signum) {
	case SIGILL:
	case SIGSEGV:
	case SIGFPE:
	case SIGBUS:
	case SIGABRT:
		/*
		 *  Critical failure, report and die ASAP
		 */
		(void)snprintf(buf, sizeof(buf), "%s: info:  [%" PRIdMAX "] stressor terminated with unexpected %s\n",
			g_prog_name, (intmax_t)getpid(), stress_signal_str(signum));
		VOID_RET(ssize_t, write(fd, buf, shim_strnlen(buf, sizeof(buf))));
		if (UNLIKELY(signum == SIGABRT))
			stress_stack_backtrace();
		stress_stressors_kill(SIGALRM, true);
		_exit(EXIT_SIGNALED);
	default:
		/*
		 *  Kill stressors
		 */
		stress_stressors_kill(SIGALRM, true);
		break;
	}

	errno = saved_errno;
}

/*
 *  stress_stressor_list_init()
 *	initialize stress_stressor_list
 */
static void COLD stress_stressor_list_init(void)
{
	stress_stressor_list.head = NULL;
	stress_stressor_list.tail = NULL;
	stress_stressor_list.n_items = 0;
	stress_stressor_list.n_instances = 0;
}

/*
 *  stress_stressor_list_free()
 *	free stressor info from stressor list
 */
static void COLD stress_stressor_list_free(void)
{
	stress_list_item_t *item = stress_stressor_list.head;

	while (item) {
		stress_list_item_t *next = item->next;

		free(item->stats);
		free(item);
		item = next;
	}
	stress_stressor_list_init();
}

/*
 *  stress_child_atexit(void)
 *	handle unexpected exit() call in child stressor
 */
static void NORETURN stress_child_atexit(void)
{
	_exit(EXIT_BY_SYS_EXIT);
}

/*
 *  stress_metrics_init()
 *	initialize metrics array 0..n-1 items
 */
void stress_metrics_init(stress_metrics_t *metrics, const size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		metrics[i].lock = NULL;
		metrics[i].duration = 0.0;
		metrics[i].count = 0.0;
		metrics[i].t_start = 0.0;
	}
}

/*
 *  stress_metrics_find()
 *	search for metrics name description of type mean_type, if it
 *	matches return the index into the metrics_desc array, otherwise
 *	assign a new one. Returns -1 for failure.
 */
static ssize_t stress_metrics_find(
	stress_list_item_t *item,
	const char *description,
	const int mean_type)
{
	size_t i;
	stress_metrics_info_t *mi = item->metrics_info;

	if (UNLIKELY(stress_lock_acquire_relax(g_shared->metrics.lock) < 0))
		return (ssize_t)-1;

	/* search for existing match.. */
	for (i = 0; i < mi->num_metrics_items; i++) {
		if ((mi->metrics_desc[i].mean_type == mean_type) &&
		    (shim_strcmp(mi->metrics_desc[i].description, description) == 0)) {
			(void)stress_lock_release(g_shared->metrics.lock);
			return (ssize_t)i;
		}
	}

	/* check for overflow */
	if (i >= mi->max_metrics_items) {
		(void)stress_lock_release(g_shared->metrics.lock);
		mi->overflow_metrics_items = true;
		return (ssize_t)-1;
	}

	/* fill in new description */
	(void)shim_strscpy(mi->metrics_desc[i].description, description, sizeof(mi->metrics_desc[i].description));
	mi->metrics_desc[i].mean_type = mean_type;
	mi->num_metrics_items++;
	(void)stress_lock_release(g_shared->metrics.lock);

	return (ssize_t)i;
}

/*
 *  stress_metrics_set()
 *	set metrics of a specific description and mean_type
 *	of a stressor a metrics value.
 */
void stress_metrics_set(
	stress_args_t *args,
	const char *description,
	const double value,
	const int mean_type)
{
	stress_stats_t *stats;
	stress_list_item_t *item;
	ssize_t idx;

	if (UNLIKELY(!args))
		return;
	stats = args->stats;
	if (UNLIKELY(!stats))
		return;
	item = stats->item;
	if (UNLIKELY(!item))
		return;

	idx = stress_metrics_find(item, description, mean_type);
	if (idx < 0)
		return;
	stats->metrics_values[idx] = value;
}

#if defined(HAVE_GETRUSAGE)
/*
 *  stress_rusage_get()
 *	accumulate rusgage stats
 */
static void stress_rusage_get(const int who, stress_stats_t *stats)
{
	struct rusage usage;

	if (LIKELY(shim_getrusage(who, &usage) == 0)) {
		stats->rusage_utime +=
			(double)usage.ru_utime.tv_sec +
			((double)usage.ru_utime.tv_usec) / STRESS_DBL_MICROSECOND;
		stats->rusage_stime +=
			(double)usage.ru_stime.tv_sec +
			((double)usage.ru_stime.tv_usec) / STRESS_DBL_MICROSECOND;
#if defined(HAVE_RUSAGE_RU_MAXRSS)
		if (stats->rusage_maxrss < usage.ru_maxrss)
			stats->rusage_maxrss = usage.ru_maxrss;
#else
		stats->rusage_maxrss = 0;	/* Not available */
#endif
	}
}
#endif

/*
 *  stress_rusage_stats_get()
 *	get rusage information
 */
static void stress_rusage_stats_get(
	const int32_t ticks_per_sec,
	stress_stats_t *stats)
{
#if defined(HAVE_GETRUSAGE)
	(void)ticks_per_sec;

	stats->rusage_utime = 0.0;
	stats->rusage_stime = 0.0;
	stress_rusage_get(RUSAGE_SELF, stats);
	stress_rusage_get(RUSAGE_CHILDREN, stats);
#else
	struct tms t;

	stats->rusage_utime = 0.0;
	stats->rusage_stime = 0.0;
	(void)shim_memset(&t, 0, sizeof(t));
	if ((ticks_per_sec > 0) && (times(&t) != (clock_t)-1)) {
		stats->rusage_utime =
			(double)(t.tms_utime + t.tms_cutime) / (double)ticks_per_sec;
		stats->rusage_stime =
			(double)(t.tms_stime + t.tms_cstime) / (double)ticks_per_sec;
	}
#endif
	stats->rusage_utime_total += stats->rusage_utime;
	stats->rusage_stime_total += stats->rusage_stime;
}

/*
 *  stress_log_time()
 *	log start/end of stressor run, name is stressor, whence is the time and
 *	tag is "start" or "finish".
 */
static void stress_log_time(
	const char *name,
	const double whence,
	const char *tag)
{
	time_t t = (time_t)whence;
	struct tm tm;
	double fractional;
	double integral;

	if (LIKELY(shim_localtime_r(&t, &tm) != NULL)) {
		fractional = modf(whence, &integral) * 100.0;
		/* format stressor tag HH:MM:SS.HS YYYY:MM:DD */
		pr_dbg("%s: %s %2.2d:%2.2d:%2.2d.%2.0f %4.4d:%2.2d:%2.2d\n",
			name, tag, tm.tm_hour, tm.tm_min, tm.tm_sec, fractional,
			tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
	} else {
		pr_dbg("%s: %s %.2f (Epoch time)\n", name, tag, whence);
	}
}

/*
 *  stress_child_run()
 *	invoke a stressor in a child process
 */
static int MLOCKED_TEXT stress_child_run(
	stress_checksum_t **checksum,
	stress_stats_t *const stats,
	const double fork_time_start,
	const int64_t backoff,
	const int32_t ticks_per_sec,
	const int32_t instance,
	const int32_t started_instances,
	const size_t page_size,
	const pid_t child_pid)
{
	const char *name = g_item_current->stressor->name;
	int rc = EXIT_SUCCESS;
	bool ok;
	double finish = 0.0;
	double run_duration;
	stress_args_t *args;

	sigalarmed = &stats->sigalarmed;

	stress_proc_state_set(name, STRESS_STATE_START);
	g_shared->instance_count.started++;

	if (UNLIKELY(stress_sched_settings_apply(false) < 0)) {
		rc = EXIT_FAILURE;
		stress_signals_block();
		goto child_exit;
	}
	(void)atexit(stress_child_atexit);
	if (UNLIKELY(stress_handler_set(name, true) < 0)) {
		rc = EXIT_FAILURE;
		stress_signals_block();
		goto child_exit;
	}
	stress_parent_died_alarm();
	stress_process_dumpable(false);
	stress_timer_slack_set(false);

	stress_ksm_merge();
	stress_drop_caches();

	stress_proc_state_set(name, STRESS_STATE_INIT);
	stress_reseed();
	stress_limit_max_set();
	(void)stress_io_priority_set(ionice_class, ionice_level);
	(void)umask(0077);

	pr_dbg("%s: [%" PRIdMAX "] started (instance %" PRId32 " on CPU %u)\n",
		name, (intmax_t)child_pid, instance, stress_cpu_get());

	if (g_opt_flags & OPT_FLAGS_INTERRUPTS)
		stress_interrupts_start(stats->interrupts);
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	if (g_opt_flags & OPT_FLAGS_PERF_STATS)
		(void)stress_perf_open(&stats->sp);
#endif
	(void)shim_usleep((useconds_t)(backoff * started_instances));
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	if (g_opt_flags & OPT_FLAGS_PERF_STATS)
		(void)stress_perf_enable(&stats->sp);
#endif
	stress_yield_sleep_ms();
	stats->start = stress_time_now();
	if (g_opt_timeout)
		(void)alarm((unsigned int)g_opt_timeout);
	args = &stats->args;
	if (stress_continue_flag() && !(g_opt_flags & OPT_FLAGS_DRY_RUN)) {
		const stressor_info_t *info = g_item_current->stressor->info;

		/* note: set args in same order as stress_args_t */
		args->bogo.max_ops = g_item_current->bogo_max_ops ?
			g_item_current->bogo_max_ops : NEVER_END_OPS;
		args->bogo.count.counter = 0;
		args->bogo.possibly_oom_killed = false;
		args->name = name;
		args->instance = (uint32_t)instance;
		args->instances = (uint32_t)g_item_current->instances;
		args->pid = child_pid;
		args->page_size = page_size;
		args->time_end = g_opt_timeout ? stress_time_now() + (double)g_opt_timeout : DBL_MAX;
		args->mapped = &g_shared->mapped;
		args->stats = stats;
		args->info = info;

		if (instance == 0)
			stress_setting_dbg(args->name);
		stress_set_oom_adjustment(args, false);

		(void)shim_memset(*checksum, 0, sizeof(**checksum));
		stats->start = stress_time_now();
#if defined(STRESS_RAPL)
		if (g_opt_flags & OPT_FLAGS_RAPL)
			(void)stress_rapl_power_stressor_get(g_shared->rapl_domains, NULL);
#endif
		if (g_opt_flags & OPT_FLAGS_STRESSOR_TIME)
			stress_log_time(name, stats->start, "start");

		(void)stress_resctrl_set(name, instance, child_pid);

		rc = info->stressor(args);
		stress_sync_state_store(&stats->s_pid, STRESS_SYNC_START_FLAG_FINISHED);
		stress_signals_block();
		(void)alarm(0);
		if (g_opt_flags & OPT_FLAGS_INTERRUPTS) {
			stress_interrupts_stop(stats->interrupts);
			stress_interrupts_check_failure(name, stats->interrupts, instance, &rc);
		}
#if defined(STRESS_RAPL)
		if (g_opt_flags & OPT_FLAGS_RAPL)
			(void)stress_rapl_power_stressor_get(g_shared->rapl_domains, &stats->rapl);
#endif
		pr_fail_check(&rc);
#if defined(SA_SIGINFO) &&	\
    defined(SI_USER)
		/*
		 *  Sanity check if process was killed by
		 *  an external SIGALRM source
		 */
		if (sigalrm_info.triggered && (sigalrm_info.code == SI_USER)) {
			time_t t = sigalrm_info.when.tv_sec;
			struct tm tm;

			if (LIKELY(shim_localtime_r(&t, &tm) != NULL)) {
				pr_dbg("%s: terminated by SIGALRM externally at %2.2d:%2.2d:%2.2d.%2.2ld by user %" PRIdMAX "\n",
					name,
					tm.tm_hour, tm.tm_min, tm.tm_sec,
					(long int)sigalrm_info.when.tv_usec / 10000,
					(intmax_t)sigalrm_info.uid);
			} else {
				pr_dbg("%s: terminated by SIGALRM externally by user %" PRIdMAX "\n",
					name, (intmax_t)sigalrm_info.uid);
			}
		}
#endif
		stats->completed = true;
		ok = (rc == EXIT_SUCCESS);
		args->bogo.count.run_ok = ok;
		(*checksum)->count.run_ok = ok;
		/* Ensure reserved padding is zero to not confuse checksum */
		(void)shim_memset((*checksum)->pad1, 0, sizeof((*checksum)->pad1));
		(void)shim_memset((*checksum)->pad2, 0, sizeof((*checksum)->pad2));

		stress_proc_state_set(name, STRESS_STATE_STOP);
		/*
		 *  Bogo ops counter should be OK for reading,
		 *  if not then flag up that the counter may
		 *  be untrustworthy
		 */
		if ((!args->bogo.count.counter_ready) && (!args->bogo.count.force_killed)) {
			pr_warn("%s: WARNING: bogo-ops counter in non-ready state, "
				"metrics are untrustworthy (process may have been "
				"terminated prematurely)\n",
				name);
			rc = EXIT_METRICS_UNTRUSTWORTHY;
		}
		(*checksum)->count.counter = args->bogo.count.counter;
		(*checksum)->hash = stress_hash_checksum(&((*checksum)->count));
		finish = stress_time_now();
		if (g_opt_flags & OPT_FLAGS_STRESSOR_TIME)
			stress_log_time(name, finish, "finish");
	}
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	if (g_opt_flags & OPT_FLAGS_PERF_STATS) {
		(void)stress_perf_disable(&stats->sp);
		(void)stress_perf_close(&stats->sp, instance);
	}
#endif
#if defined(STRESS_THERMAL_ZONES)
	if (g_opt_flags & OPT_FLAGS_THERMAL_ZONES)
		(void)stress_tz_temperatures_get(&g_shared->tz_info, &stats->tz);
#endif
	stats->duration = (finish > 0.0) ? finish - stats->start : 0.0;
	stats->counter_total += args->bogo.count.counter;
	stats->duration_total += stats->duration;

	stress_rusage_stats_get(ticks_per_sec, stats);
	pr_dbg("%s: [%" PRIdMAX "] exited (instance %" PRId32 " on CPU %u)\n",
		name, (intmax_t)child_pid, instance, stress_cpu_get());

	/* Allow for some slops of ~0.5 secs */
	run_duration = (finish - fork_time_start) + 0.5;

	/*
	 * Apparently succeeded but terminated early?
	 * Could be a bug, so report a warning
	 */
	if (args->bogo.count.run_ok &&
	    (g_shared && !g_shared->caught_sigint) &&
	    (run_duration < (double)g_opt_timeout) &&
	    (!(g_item_current->bogo_max_ops && args->bogo.count.counter >= g_item_current->bogo_max_ops))) {
		pr_warn("%s: WARNING: finished prematurely after just %s\n",
			name, stress_time_duration_to_str(run_duration, true, true));
	}
child_exit:
	/*
	 *  We used to free allocations on the heap, but
	 *  the child is going to _exit() soon so it's
	 *  faster to just free the heap objects on _exit()
	 */
	if ((rc != 0) && (g_opt_flags & OPT_FLAGS_ABORT)) {
		stress_continue_set_flag(false);
		(void)shim_kill(getppid(), SIGALRM);
	}
	stress_proc_state_set(name, STRESS_STATE_EXIT);
	g_shared->instance_count.exited++;
	g_shared->instance_count.started--;
	if (rc == EXIT_FAILURE)
		g_shared->instance_count.failed++;

	return rc;
}

/*
 *  stress_run()
 *	kick off and run stressors
 */
static void MLOCKED_TEXT stress_run(
	const int32_t ticks_per_sec,
	const uint32_t n_stressors,
	stress_list_item_t *stressors_list,
	double *duration,
	bool *success,
	bool *resource_success,
	bool *metrics_success,
	stress_checksum_t **checksum)
{
	double time_start;
	double time_finish;
	int32_t started_instances = 0;
	const size_t page_size = stress_memory_page_size_get();
	int64_t backoff = DEFAULT_BACKOFF;
	bool handler_set = false;
	stress_pid_t *s_pids_head = NULL;

	time_start = stress_time_now();

	(void)stress_setting_get("backoff", &backoff);

	if (opt_pause) {
		static bool first_run = true;

		if (first_run)
			first_run = false;
		else {
			pr_dbg("pausing for %" PRIu32 " second%s\n", opt_pause,
				opt_pause == 1 ? "" : "s");
			(void)sleep((unsigned int)opt_pause);
		}
	}
	pr_dbg("starting stressor%s\n", n_stressors > 1 ? "s" : "");

	/*
	 *  Work through the list of stressors to run
	 */
	for (g_item_current = stressors_list; g_item_current; g_item_current = g_item_current->next) {
		int32_t j;

		if (g_item_current->ignore_permute) {
			*checksum += g_item_current->instances;
			continue;
		}

		/*
		 *  Each stressor has 1 or more instances to run
		 */
		for (j = 0; j < g_item_current->instances; j++, (*checksum)++) {
			double fork_time_start;
			pid_t pid;
			pid_t child_pid;
			int rc;
			stress_stats_t *const stats = g_item_current->stats[j];

#if defined(STRESS_TERMINATE_PREMATURELY)
			if (g_opt_timeout && (stress_time_now() - time_start > (double)g_opt_timeout))
				goto abort;
#endif
			stress_sync_start_init(&stats->s_pid);
			stats->args.bogo.count.counter_ready = true;
			stats->args.bogo.count.counter = 0;
			stats->checksum = *checksum;
			stats->item = g_item_current;
			stats->s_pid.reaped = false;
			stats->s_pid.wait_status = 0;

			if (g_opt_flags & OPT_FLAGS_DRY_RUN) {
				stats->s_pid.reaped = true;
				stats->s_pid.pid = -1;
				continue;
			}
again:
			if (!stress_continue_flag())
				break;

			stress_memory_compact();

			fork_time_start = stress_time_now();
			pid = fork();
			switch (pid) {
			case -1:
				stats->s_pid.reaped = true;
				if (UNLIKELY(errno == EAGAIN)) {
					(void)shim_usleep(100000);
					goto again;
				}
				pr_err("cannot fork, errno=%d (%s)\n",
					errno, strerror(errno));
				stress_stressors_kill(SIGALRM, false);
				goto wait_for_stressors;
			case 0:
				/* Child */
				stress_proc_state_set(g_item_current->stressor->name, STRESS_STATE_INIT);
				child_pid = getpid();
				stats->s_pid.reaped = false;
				stats->s_pid.pid = child_pid;
				if (g_opt_flags & OPT_FLAGS_C_STATES)
					stress_cpuidle_read_cstates_begin(&stats->cstates);
				if (g_opt_flags & OPT_FLAGS_IOS)
					stress_fs_io_stats_begin(&stats->io_stats);

				stress_make_it_fail_set();

				rc = stress_child_run(checksum,
						stats, fork_time_start,
						backoff, ticks_per_sec,
						j, started_instances,
						page_size, child_pid);
				if (g_opt_flags & OPT_FLAGS_C_STATES)
					stress_cpuidle_read_cstates_end(&stats->cstates);
				if (g_opt_flags & OPT_FLAGS_IOS)
					stress_fs_io_stats_end(&stats->io_stats);
				_exit(rc);
			default:
				if (pid > -1) {
					stats->s_pid.pid = pid;
					stats->s_pid.reaped = false;
					stats->signalled = false;
					started_instances++;

					stress_sync_start_s_pid_list_add(&s_pids_head, &stats->s_pid);
					stress_stats_hash_table_add(stats);
				}

				/* Forced early abort during startup? */
				if (!stress_continue_flag()) {
					pr_dbg("abort signal during startup, cleaning up\n");
					stress_stressors_kill(SIGALRM, true);
					goto wait_for_stressors;
				}
				break;
			}
			/*
			 *  See if any spawned child processes have
			 *  already exited, reap and save their status
			 */
			(void)stress_child_wait(WNOHANG, success, resource_success, metrics_success);
		}
	}
	if (!handler_set) {
		(void)stress_handler_set("stress-ng", false);
		handler_set = true;
	}
#if defined(STRESS_TERMINATE_PREMATURELY)
abort:
#endif
	pr_dbg("%" PRId32 " stressor%s started\n", started_instances,
		 started_instances == 1 ? "" : "s");

wait_for_stressors:
	if (!handler_set)
		(void)stress_handler_set("stress-ng", false);
	if (g_opt_flags & OPT_FLAGS_IGNITE_CPU)
		stress_ignite_cpu_start();
#if STRESS_FORCE_TIMEOUT_ALL
	if (!(g_opt_flags & OPT_FLAGS_SYNC_START))
		stress_start_timeout();
#endif
	stress_stressors_wait(s_pids_head, ticks_per_sec, stressors_list, success, resource_success, metrics_success);
	time_finish = stress_time_now();

	*duration += time_finish - time_start;
}

/*
 *  stress_stressors_show()
 *	show names of stressors that are going to be run
 */
static int COLD stress_stressors_show(void)
{
	char *newstr;
	char *str = NULL;
	ssize_t len = 0;
	char buffer[64];
	bool previous = false;
	stress_list_item_t *item;

	for (item = stress_stressor_list.head; item; item = item->next) {
		int32_t n;

		n = item->instances;
		if (LIKELY(n > 0)) {
			const char *name = item->stressor->name;
			ssize_t buffer_len;

			buffer_len = snprintf(buffer, sizeof(buffer),
					"%s %" PRId32 " %s", previous ? "," : "", n, name);
			previous = true;
			if (LIKELY(buffer_len >= 0)) {
				newstr = (char *)realloc(str, (size_t)(len + buffer_len + 1));
				if (UNLIKELY(newstr == NULL)) {
					pr_err("cannot allocate %zu byte temporary buffer%s\n",
						(size_t)(len + buffer_len + 1),
						stress_memory_free_get());
					free(str);
					return -1;
				}
				str = newstr;
				(void)shim_strscpy(str + len, buffer, (size_t)(buffer_len + 1));
			}
			len += buffer_len;
		}
	}
	pr_inf("dispatching hogs:%s\n", str ? str : "");
	free(str);

	return 0;
}

/*
 *  stress_exit_status_type()
 *	report exit status of all instances of a given status type
 */
static void COLD stress_exit_status_type(const char *name, const size_t type)
{
	stress_list_item_t *item;

	char *str;
	size_t str_len = 1;
	uint32_t n = 0;

	str = (char *)malloc(1);
	if (UNLIKELY(str == NULL))
		return;
	*str = '\0';

	for (item = stress_stressor_list.head; item; item = item->next) {
		uint32_t count = item->status[type];

		if (count > 0) {
			char buf[80];
			char *new_str;
			size_t buf_len;

			(void)snprintf(buf, sizeof(buf), " %s (%" PRIu32")",
				item->stressor->name, count);
			buf_len = shim_strnlen(buf, sizeof(buf));
			new_str = (char *)realloc(str, str_len + buf_len);
			if (UNLIKELY(new_str == NULL)) {
				free(str);
				return;
			}
			str = new_str;
			str_len += buf_len;
			(void)shim_strlcat(str, buf, str_len);
			n += count;
		}
	}
	if (n) {
		pr_inf("%s: %" PRIu32 ":%s\n", name, n, str);
	} else  {
		pr_inf("%s: 0\n", name);
	}
	free(str);
}

/*
 *  stress_exit_status_summary()
 *	provide summary of exit status of all instances
 */
static void COLD stress_exit_status_summary(void)
{
	static const struct {
		const char *name;
		const int status;
	} summary[] = {
		{ "skipped", STRESS_STRESSOR_STATUS_SKIPPED },
		{ "passed", STRESS_STRESSOR_STATUS_PASSED },
		{ "failed", STRESS_STRESSOR_STATUS_FAILED },
		{ "metrics untrustworthy", STRESS_STRESSOR_STATUS_BAD_METRICS },
	};

	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(summary); i++)
		stress_exit_status_type(summary[i].name, summary[i].status);
}

/*
 *  stress_metrics_check()
 *	as per ELISA request, sanity check bogo ops and run flag
 *	to see if corruption occurred and print failure messages
 *	and set *success to false if hash and data is dubious.
 */
static void stress_metrics_check(bool *success)
{
	stress_list_item_t *item;
	bool ok = true;
	uint64_t counter_check = 0;
	uint32_t instances = 0;
	double min_run_time = DBL_MAX;

	for (item = stress_stressor_list.head; item; item = item->next) {
		int32_t j;

		instances += item->instances;

		for (j = 0; j < item->instances; j++) {
			const stress_stats_t *const stats = item->stats[j];
			const stress_checksum_t *checksum = stats->checksum;
			stress_checksum_t stats_checksum;
			const char *oom_message;

			if (!stats->completed)
				continue;

			counter_check |= stats->args.bogo.count.counter;
			if (stats->duration < min_run_time)
				min_run_time = stats->duration;

			if (UNLIKELY(checksum == NULL)) {
				pr_fail("%s instance %" PRId32 " unexpected null checksum data\n",
					item->stressor->name, j);
				ok = false;
				continue;
			}

			(void)shim_memset(&stats_checksum, 0, sizeof(stats_checksum));
			stats_checksum.count.counter = stats->args.bogo.count.counter;
			stats_checksum.count.run_ok = stats->args.bogo.count.run_ok;
			stats_checksum.hash = stress_hash_checksum(&stats_checksum.count);

			oom_message = stats->args.bogo.possibly_oom_killed ?
				" (possibly terminated by out-of-memory killer)" : "";

			if (stats->args.bogo.count.counter != checksum->count.counter) {
				pr_fail("%s instance %" PRId32 " corrupted bogo-ops counter, %" PRIu64 " vs %" PRIu64 "%s\n",
					item->stressor->name, j,
					stats->args.bogo.count.counter, checksum->count.counter,
					oom_message);
				oom_message = "";
				ok = false;
			}
			if (stats->args.bogo.count.run_ok != checksum->count.run_ok) {
				pr_fail("%s instance %" PRId32 " corrupted run flag, %d vs %d%s\n",
					item->stressor->name, j,
					stats->args.bogo.count.run_ok, checksum->count.run_ok,
					oom_message);
				oom_message = "";
				ok = false;
			}
			if (stats_checksum.hash != checksum->hash) {
				pr_fail("%s instance %" PRId32 " hash error in bogo-ops counter and run flag, %" PRIu32 " vs %" PRIu32 "%s\n",
					item->stressor->name, j,
					stats_checksum.hash, checksum->hash,
					oom_message);
				ok = false;
			}
		}
	}

	/*
	 *  No point sanity checking metrics if nothing happened
	 */
	if (UNLIKELY(instances == 0)) {
		pr_dbg("metrics-check: no stressors run\n");
		return;
	}

	/*
	 *  Dry run, nothing happened
	 */
	if (g_opt_flags & OPT_FLAGS_DRY_RUN)
		return;

	/*
	 *  Bogo ops counter should be not zero for the majority of
	 *  stressors after 30 seconds of run time
	 */
	if (UNLIKELY(!counter_check && (min_run_time > 30.0)))
		pr_warn("metrics-check: all bogo-op counters are zero, data may be incorrect\n");

	if (ok) {
		pr_dbg("metrics-check: all stressor metrics validated and sane\n");
	} else {
		pr_fail("metrics-check: stressor metrics corrupted, data is compromised\n");
		*success = false;
	}
}

/*
 *  stress_description_yamlify()
 *	convert description into a YAML compliant field tag
 */
static char *stress_description_yamlify(const char *description)
{
	static char yamlified[40];
	char *dst = yamlified;
	const char *src;
	const char *end = yamlified + sizeof(yamlified);

	*dst = '\0';

	for (src = description; *src; src++) {
		register const int ch = (int)*src;

		if (isalpha((unsigned char)ch)) {
			*(dst++) = (char)tolower((unsigned char)ch);
		} else if (isdigit((unsigned char)ch)) {
			*(dst++) = (char)ch;
		} else if (ch == ' ') {
			*(dst++) = '-';
		} else if (ch == '%') {
			const size_t n = sizeof(yamlified) - (dst - yamlified);

			dst += shim_strlcat(dst, "percent", n);
		}
		if (dst >= end - 1)
			break;
	}
	*dst = '\0';

	return yamlified;
}

/*
 *  stress_exercise_type_str()
 *  	return human readable string of type
 */
static const char *stress_exercise_type_str(const stress_exercise_type_t type)
{
	switch (type) {
	case STRESS_EX_TYPE_SYSCALL:
		return "syscall";
	case STRESS_EX_TYPE_LIBRARY:
		return "library";
	case STRESS_EX_TYPE_FEATURE:
		return "feature";
	case STRESS_EX_TYPE_END:
	default:
		break;
	}
	return "unknown";
}

/*
 *  stress_exercise_dump()
 *	output stressor exercised items
 */
static void COLD stress_exercise_dump(FILE *yaml)
{
	stress_list_item_t *item;
	size_t count = 0;

	for (item = stress_stressor_list.head; item; item = item->next) {
		if (item->status[STRESS_STRESSOR_STATUS_SKIPPED])
			continue;
		count++;
	}

	/* nothing exercised? */
	if (!count)
		return;

	pr_block_begin();
	pr_inf("exercised:\n");
	pr_yaml(yaml, "exercised:\n");
	for (item = stress_stressor_list.head; item; item = item->next) {
		stress_exercise_type_t type;
		const char *name = item->stressor->name;

		if (item->status[STRESS_STRESSOR_STATUS_SKIPPED])
			continue;

		pr_inf(" %s:\n", name);
		pr_yaml(yaml, "    - stressor: %s\n", name);
		for (type = STRESS_EX_TYPE_BEGIN; type < STRESS_EX_TYPE_END; type++) {
			const stress_exercises_t * const exercises = item->stressor->info->exercises;

			if (item->stressor->info->exercises) {
				size_t len = 1;
				size_t n;
				size_t i;
				char *str;
				char **array;

				/* string long enough for the YAML text */
				for (n = 0, i = 0; exercises[i].name; i++) {
					if (exercises[i].type == type) {
						len += shim_strlen(exercises[i].name) + 4;
						n++;
					}
				}

				if (n == 0) {
					pr_yaml(yaml, "      %s: []\n", stress_exercise_type_str(type));
					continue;
				}

				array = (char **)calloc(n, sizeof(*array));
				if (UNLIKELY(array == NULL))
					continue;

				for (n = 0, i = 0; exercises[i].name; i++) {
					if (exercises[i].type == type) {
						array[n] = shim_unconstify_ptr(exercises[i].name);
						n++;
					}
				}

				shim_qsort(array, n, sizeof(*array), stress_sort_cmp_str);

				str = (char *)calloc(len, sizeof(*str));
				if (UNLIKELY(str == NULL)) {
					free(array);
					continue;
				}
				for (i = 0; i < n; i++) {
					shim_strlcat(str, " ", len);
					shim_strlcat(str, array[i], len);
				}
				pr_inf("  %s:%s\n", stress_exercise_type_str(type), str);

				shim_strscpy(str, "[", len);
				for (i = 0; i < n; i++) {
					if (i > 0)
						shim_strlcat(str, ",", len);
					shim_strlcat(str, "'", len);
					shim_strlcat(str, array[i], len);
					shim_strlcat(str, "'", len);
				}
				shim_strlcat(str, "]", len);
				pr_yaml(yaml, "      %s: %s\n", stress_exercise_type_str(type), str);

				free(str);
				free(array);
			} else {
				pr_yaml(yaml, "      %s: []\n", stress_exercise_type_str(type));
			}
		}
		pr_yaml(yaml, "\n");
	}
	pr_block_end();
}

/*
 *  stress_metrics_dump()
 *	output metrics
 */
static void COLD stress_metrics_dump(FILE *yaml)
{
	stress_list_item_t *item;
	const char *description;
	bool misc_metrics = false;

	pr_block_begin();
	if (g_opt_flags & OPT_FLAGS_METRICS_BRIEF) {
		pr_metrics("%-13s %9.9s %9.9s %9.9s %9.9s %12s %14s\n",
			   "stressor", "bogo ops", "real time", "usr time",
			   "sys time", "bogo ops/s", "bogo ops/s");
		pr_metrics("%-13s %9.9s %9.9s %9.9s %9.9s %12s %14s\n",
			   "", "", "(secs) ", "(secs) ", "(secs) ", "(real time)",
			   "(usr+sys time)");
	} else {
		pr_metrics("%-13s %9.9s %9.9s %9.9s %9.9s %12s %14s %12.12s %13.13s\n",
			   "stressor", "bogo ops", "real time", "usr time",
			   "sys time", "bogo ops/s", "bogo ops/s", "CPU used per",
			   "RSS Max");
		pr_metrics("%-13s %9.9s %9.9s %9.9s %9.9s %12s %14s %12.12s %13.13s\n",
			   "", "", "(secs) ", "(secs) ", "(secs) ", "(real time)",
			   "(usr+sys time)","instance (%)", "(KB)");
	}
	pr_yaml(yaml, "metrics:\n");

	for (item = stress_stressor_list.head; item; item = item->next) {
		const stress_metrics_info_t *mi;
		uint64_t c_total = 0;
		double r_total = 0.0;
		double u_total = 0.0;
		double s_total = 0.0;
		long int maxrss = 0;
		int32_t  j;
		size_t i;
		const char *name;
		double u_time;
		double s_time;
		double t_time;
		double bogo_rate_r_time;
		double bogo_rate;
		double cpu_usage;
		bool run_ok = false;

		if (item->ignore_permute)
			continue;
		if (UNLIKELY(!item->stats))
			continue;

		name = item->stressor->name;

		for (j = 0; j < item->instances; j++)
			item->completed_instances = 0;

		for (j = 0; j < item->instances; j++) {
			const stress_stats_t *const stats = item->stats[j];

			if (LIKELY(stats->completed))
				item->completed_instances++;

			run_ok  |= stats->args.bogo.count.run_ok;
			c_total += stats->counter_total;
			u_total += stats->rusage_utime_total;
			s_total += stats->rusage_stime_total;
#if defined(HAVE_RUSAGE_RU_MAXRSS)
			if (maxrss < stats->rusage_maxrss)
				maxrss = stats->rusage_maxrss;
#endif
			r_total += stats->duration_total;
		}
		/* Real time in terms of average wall clock time of all procs */
		r_total = item->completed_instances ?
			r_total / (double)item->completed_instances : 0.0;

		if ((g_opt_flags & OPT_FLAGS_METRICS_BRIEF) &&
		    (c_total == 0) && (!run_ok))
			continue;

		u_time = u_total;
		s_time = s_total;
		t_time = u_time + s_time;

		/* Total usr + sys time of all procs */
		bogo_rate_r_time = (r_total > 0.0) ? (double)c_total / r_total : 0.0;
		{
			const double us_total = u_time + s_time;

			bogo_rate = (us_total > 0.0) ? (double)c_total / us_total : 0.0;
		}

		cpu_usage = (r_total > 0) ? 100.0 * t_time / r_total : 0.0;
		cpu_usage = item->completed_instances ? cpu_usage / item->completed_instances : 0.0;

		if (g_opt_flags & OPT_FLAGS_METRICS_BRIEF) {
			if (g_opt_flags & OPT_FLAGS_SN) {
				pr_metrics("%-13s %9" PRIu64 " %9.3e %9.3e %9.3e %12.5e %14.5e\n",
					name,		/* stress test name */
					c_total,	/* op count */
					r_total,	/* average real (wall) clock time */
					u_time, 	/* actual user time */
					s_time,		/* actual system time */
					bogo_rate_r_time, /* bogo ops on wall clock time */
					bogo_rate);	/* bogo ops per second */
			} else {
				pr_metrics("%-13s %9" PRIu64 " %9.2f %9.2f %9.2f %12.2f %14.2f\n",
					name,		/* stress test name */
					c_total,	/* op count */
					r_total,	/* average real (wall) clock time */
					u_time, 	/* actual user time */
					s_time,		/* actual system time */
					bogo_rate_r_time, /* bogo ops on wall clock time */
					bogo_rate);	/* bogo ops per second */
			}
		} else {
			/* extended metrics */
			if (g_opt_flags & OPT_FLAGS_SN) {
				pr_metrics("%-13s %9" PRIu64 " %9.3e %9.3e %9.3e %12.5e %14.5e %15.4e %13ld\n",
					name,		/* stress test name */
					c_total,	/* op count */
					r_total,	/* average real (wall) clock time */
					u_time, 	/* actual user time */
					s_time,		/* actual system time */
					bogo_rate_r_time, /* bogo ops on wall clock time */
					bogo_rate,	/* bogo ops per second */
					cpu_usage,	/* % cpu usage */
					maxrss);	/* maximum RSS in KB */
			} else {
				pr_metrics("%-13s %9" PRIu64 " %9.2f %9.2f %9.2f %12.2f %14.2f %12.2f %13ld\n",
					name,		/* stress test name */
					c_total,	/* op count */
					r_total,	/* average real (wall) clock time */
					u_time, 	/* actual user time */
					s_time,		/* actual system time */
					bogo_rate_r_time, /* bogo ops on wall clock time */
					bogo_rate,	/* bogo ops per second */
					cpu_usage,	/* % cpu usage */
					maxrss);	/* maximum RSS in KB */
			}
		}

		pr_yaml(yaml, "    - stressor: %s\n", name);
		if (g_opt_flags & OPT_FLAGS_SN) {
			pr_yaml(yaml, "      bogo-ops: %" PRIu64 "\n", c_total);
			pr_yaml(yaml, "      bogo-ops-per-second-usr-sys-time: %e\n", bogo_rate);
			pr_yaml(yaml, "      bogo-ops-per-second-real-time: %e\n", bogo_rate_r_time);
			pr_yaml(yaml, "      wall-clock-time: %e\n", r_total);
			pr_yaml(yaml, "      user-time: %e\n", u_time);
			pr_yaml(yaml, "      system-time: %e\n", s_time);
			pr_yaml(yaml, "      cpu-usage-per-instance: %e\n", cpu_usage);
			pr_yaml(yaml, "      max-rss: %ld\n", maxrss);
		} else {
			pr_yaml(yaml, "      bogo-ops: %" PRIu64 "\n", c_total);
			pr_yaml(yaml, "      bogo-ops-per-second-usr-sys-time: %f\n", bogo_rate);
			pr_yaml(yaml, "      bogo-ops-per-second-real-time: %f\n", bogo_rate_r_time);
			pr_yaml(yaml, "      wall-clock-time: %f\n", r_total);
			pr_yaml(yaml, "      user-time: %f\n", u_time);
			pr_yaml(yaml, "      system-time: %f\n", s_time);
			pr_yaml(yaml, "      cpu-usage-per-instance: %f\n", cpu_usage);
			pr_yaml(yaml, "      max-rss: %ld\n", maxrss);
		}

		mi = item->metrics_info;
		for (i = 0; i < mi->num_metrics_items; i++) {
			double metric;
			double total = 0.0;

			description = mi->metrics_desc[i].description;
			misc_metrics = true;
			for (j = 0; j < item->instances; j++) {
				total += item->stats[j]->metrics_values[i];
			}
			metric = item->completed_instances ? total / item->completed_instances : 0.0;
			if (g_opt_flags & OPT_FLAGS_SN) {
				pr_yaml(yaml, "      %s: %e\n", stress_description_yamlify(description), metric);
			} else {
				pr_yaml(yaml, "      %s: %f\n", stress_description_yamlify(description), metric);
			}
		}

		/*
		 *  and output per instance metrics
		 */
		pr_yaml(yaml, "      instances:\n");
		for (j = 0; j < item->instances; j++) {
			const stress_stats_t *const stats = item->stats[j];
			const double us_total = stats->rusage_utime_total + stats->rusage_stime_total;
			const double duration = stats->duration_total;
			const uint64_t counter = stats->counter_total;

			bogo_rate = (us_total > 0.0) ? (double)counter / us_total : 0.0;
			bogo_rate_r_time = (duration > 0.0) ? (double)counter / duration : 0.0;
			cpu_usage = (stats->duration_total > 0.0) ? 100.0 * us_total / stats->duration_total : 0.0;

			pr_yaml(yaml, "          - instance: %" PRId32 "\n", j);
			if (g_opt_flags & OPT_FLAGS_SN) {
				pr_yaml(yaml, "            bogo-ops: %" PRIu64 "\n", counter);
				pr_yaml(yaml, "            bogo-ops-per-second-usr-sys-time: %e\n", bogo_rate);
				pr_yaml(yaml, "            bogo-ops-per-second-real-time: %e\n", bogo_rate_r_time);
				pr_yaml(yaml, "            wall-clock-time: %e\n", duration);
			        pr_yaml(yaml, "            user-time: %e\n", stats->rusage_utime_total);
				pr_yaml(yaml, "            system-time: %e\n", stats->rusage_stime_total);
				pr_yaml(yaml, "            cpu-usage: %e\n", cpu_usage);
			} else {
				pr_yaml(yaml, "            bogo-ops: %" PRIu64 "\n", counter);
				pr_yaml(yaml, "            bogo-ops-per-second-usr-sys-time: %f\n", bogo_rate);
				pr_yaml(yaml, "            bogo-ops-per-second-real-time: %f\n", bogo_rate_r_time);
				pr_yaml(yaml, "            wall-clock-time: %f\n", duration);
			        pr_yaml(yaml, "            user-time: %f\n", stats->rusage_utime_total);
				pr_yaml(yaml, "            system-time: %f\n", stats->rusage_stime_total);
				pr_yaml(yaml, "            cpu-usage: %f\n", cpu_usage);
			}
#if defined(HAVE_RUSAGE_RU_MAXRSS)
			pr_yaml(yaml, "            max-rss: %ld\n", stats->rusage_maxrss);
#endif
			for (i = 0; i < mi->num_metrics_items; i++) {
				const double metric = item->stats[j]->metrics_values[i];

				description = mi->metrics_desc[i].description;
				if (g_opt_flags & OPT_FLAGS_SN) {
					pr_yaml(yaml, "            %s: %e\n", stress_description_yamlify(description), metric);
				} else {
					pr_yaml(yaml, "            %s: %f\n", stress_description_yamlify(description), metric);
				}
			}
		}

		pr_yaml(yaml, "\n");
	}

	if (misc_metrics && !(g_opt_flags & OPT_FLAGS_METRICS_BRIEF)) {
		pr_metrics("miscellaneous metrics:\n");
		for (item = stress_stressor_list.head; item; item = item->next) {
			const stress_metrics_info_t *mi;
			size_t i;
			int32_t j;
			const char *name;

			if (UNLIKELY(!item->stats))
				continue;

			name = item->stressor->name;
			mi = item->metrics_info;
			if (mi->overflow_metrics_items) {
				pr_metrics("note: only reporting first %zu metrics\n",
					mi->max_metrics_items);
			}

			for (i = 0; i < mi->num_metrics_items; i++) {
				int64_t exponent;
				double geometric_mean;
				double harmonic_mean;
				double mantissa;
				double n;
				double sum;
				double maximum = 0.0;
				double total = 0.0;
				const char *plural = (item->completed_instances > 1) ? "s" : "";

				description = mi->metrics_desc[i].description;
				switch (mi->metrics_desc[i].mean_type) {
				case STRESS_METRIC_GEOMETRIC_MEAN:
					exponent = 0;
					mantissa = 1.0;
					n = 0.0;

					for (j = 0; j < item->instances; j++) {
						const double value = item->stats[j]->metrics_values[i];

						if ((value > 0.0) || (value < 0.0)) {
							int e;
							const double f = frexp(value, &e);

							mantissa *= f;
							exponent += e;
							n += 1.0;
						}
					}
					if (n > 0.0) {
						const double inverse_n = 1.0 / n;

						geometric_mean = pow(mantissa, inverse_n) * pow(2.0, (double)exponent * inverse_n);
					} else {
						geometric_mean = 0.0;
					}
					if (g_opt_flags & OPT_FLAGS_SN) {
						pr_metrics("%-13s %13.2e %s (geometric mean of %" PRId32 " instance%s)\n",
							name, geometric_mean, description,
							item->completed_instances, plural);
					} else {
						pr_metrics("%-13s %13.2f %s (geometric mean of %" PRId32 " instance%s)\n",
							name, geometric_mean, description,
							item->completed_instances, plural);
					}
					break;
				case STRESS_METRIC_HARMONIC_MEAN:
					sum = 0.0;
					n = 0.0;

					for (j = 0; j < item->instances; j++) {
						const double value = item->stats[j]->metrics_values[i];

						if ((value > 0.0) || (value < 0.0)) {
							const double reciprocal = 1.0 / value;

							sum += reciprocal;
							n += 1.0;
						}
					}
					if (sum > 0.0) {
						harmonic_mean = n / sum;
					} else {
						harmonic_mean = 0.0;
					}
					if (g_opt_flags & OPT_FLAGS_SN) {
						pr_metrics("%-13s %13.2e %s (harmonic mean of %" PRId32 " instance%s)\n",
							name, harmonic_mean, description,
							item->completed_instances, plural);
					} else {
						pr_metrics("%-13s %13.2f %s (harmonic mean of %" PRId32 " instance%s)\n",
							name, harmonic_mean, description,
							item->completed_instances, plural);
					}
					break;
				case STRESS_METRIC_TOTAL:
					for (j = 0; j < item->instances; j++) {
						const double value = item->stats[j]->metrics_values[i];

						if (value > 0.0)
							total += value;
					}
					if (g_opt_flags & OPT_FLAGS_SN) {
						pr_metrics("%-13s %13.2e %s (total of %" PRId32 " instance%s)\n",
							name, total, description,
							item->completed_instances, plural);
					} else {
						pr_metrics("%-13s %13.2f %s (total of %" PRId32 " instance%s)\n",
							name, total, description,
							item->completed_instances, plural);
					}
					break;
				case STRESS_METRIC_MAXIMUM:
					for (j = 0; j < item->instances; j++) {
						const double value = item->stats[j]->metrics_values[i];

						if ((value > 0.0) && (value > maximum))
							maximum = value;
					}
					if (g_opt_flags & OPT_FLAGS_SN) {
						pr_metrics("%-13s %13.2e %s (maximum of %" PRId32 " instance%s)\n",
							name, maximum, description,
							item->completed_instances, plural);
					} else {
						pr_metrics("%-13s %13.2f %s (maximum of %" PRId32 " instance%s)\n",
							name, maximum, description,
							item->completed_instances, plural);
					}
					break;
				default:
					break;
				}
			}
		}
	}
	pr_block_end();
}

/*
 *  stress_ios_dump()
 *	output I/O stats
 */
static void COLD stress_ios_dump(FILE *yaml)
{
	stress_list_item_t *item;

	pr_block_begin();
	pr_yaml(yaml, "io-stats:\n");
	for (item = stress_stressor_list.head; item; item = item->next) {
		const char *name;
		int32_t i;
		double read_bytes = 0.0;
		double write_bytes = 0.0;
		double duration = 0.0;

		if (item->ignore_permute)
			continue;
		if (UNLIKELY(!item->stats))
			continue;

		for (i = 0; i < item->instances; i++) {
                        const stress_stats_t *const stats = item->stats[i];

			duration += stats->duration;
			read_bytes += (double)stats->io_stats.read_bytes;
			write_bytes += (double)stats->io_stats.write_bytes;
		}

		name = item->stressor->name;
		pr_inf("%s: \n", name);
		pr_yaml(yaml, "    - stressor: %s\n", name);

		read_bytes = duration > 0.0 ? (read_bytes / duration) / 1024.0 : 0.0;
		write_bytes = duration > 0.0 ? (write_bytes / duration) / 1024.0 : 0.0;
		if (g_opt_flags & OPT_FLAGS_SN) {
			pr_yaml(yaml, "      read-kilobytes-per-sec: %e\n", read_bytes);
			pr_yaml(yaml, "      write-kilobytes-per-sec: %e\n", write_bytes);
			pr_inf(" read:  %13.7e K/s\n", read_bytes);
			pr_inf(" write: %13.7e K/s\n", write_bytes);
		} else {
			pr_yaml(yaml, "      read-kilobytes-per-sec: %f\n", read_bytes);
			pr_yaml(yaml, "      write-kilobytes-per-sec: %f\n", write_bytes);
			pr_inf(" read:  %13.2f K/s\n", read_bytes);
			pr_inf(" write: %13.2f K/s\n", write_bytes);
		}
		pr_yaml(yaml, "\n");
	}
	pr_block_end();
}

/*
 *  stress_times_dump()
 *	output the run times
 */
static void COLD stress_times_dump(
	FILE *yaml,
	const int32_t ticks_per_sec,
	const double duration)
{
	stress_load_average_info_t load_average_info;
	struct tms buf;
	double total_cpu_time = stress_cpus_configured_get() * duration;
	double u_time;
	double s_time;
	double t_time;
	double u_pc;
	double s_pc;
	double t_pc;
	int rc;

	if (!(g_opt_flags & OPT_FLAGS_TIMES))
		return;

	if (UNLIKELY(times(&buf) == (clock_t)-1)) {
		pr_err("cannot get run time information, errno=%d (%s)\n",
			errno, strerror(errno));
		return;
	}
	rc = stress_load_average_get(&load_average_info);

	u_time = (double)buf.tms_cutime / (double)ticks_per_sec;
	s_time = (double)buf.tms_cstime / (double)ticks_per_sec;
	t_time = ((double)buf.tms_cutime + (double)buf.tms_cstime) / (double)ticks_per_sec;
	u_pc = (total_cpu_time > 0.0) ? 100.0 * u_time / total_cpu_time : 0.0;
	s_pc = (total_cpu_time > 0.0) ? 100.0 * s_time / total_cpu_time : 0.0;
	t_pc = (total_cpu_time > 0.0) ? 100.0 * t_time / total_cpu_time : 0.0;

	pr_inf("for a %.2fs run time:\n", duration);
	pr_inf("  %8.2fs available CPU time\n",
		total_cpu_time);
	pr_inf("  %8.2fs user time   (%6.2f%%)\n", u_time, u_pc);
	pr_inf("  %8.2fs system time (%6.2f%%)\n", s_time, s_pc);
	pr_inf("  %8.2fs total time  (%6.2f%%)\n", t_time, t_pc);
	if (!rc) {
		pr_inf("load average: %.2f %.2f %.2f\n",
			load_average_info.min1,
			load_average_info.min5,
			load_average_info.min15);
	}

	pr_yaml(yaml, "times:\n");
	pr_yaml(yaml, "      run-time: %f\n", duration);
	pr_yaml(yaml, "      available-cpu-time: %f\n", total_cpu_time);
	pr_yaml(yaml, "      user-time: %f\n", u_time);
	pr_yaml(yaml, "      system-time: %f\n", s_time);
	pr_yaml(yaml, "      total-time: %f\n", t_time);
	pr_yaml(yaml, "      user-time-percent: %f\n", u_pc);
	pr_yaml(yaml, "      system-time-percent: %f\n", s_pc);
	pr_yaml(yaml, "      total-time-percent: %f\n", t_pc);
	if (!rc) {
		pr_yaml(yaml, "      load-average-1-minute: %f\n", load_average_info.min1);
		pr_yaml(yaml, "      load-average-5-minute: %f\n", load_average_info.min5);
		pr_yaml(yaml, "      load-average-15-minute: %f\n", load_average_info.min15);
	}
}

/*
 *  stress_args_log()
 *	dump to syslog argv[]
 */
static void COLD stress_args_log(int argc, char **argv)
{
	size_t i;
	size_t len;
	size_t buflen;
	size_t *arglen;
	char *buf;
	const char *user = shim_getlogin();
	const uid_t uid = getuid();

	arglen = (size_t *)calloc((size_t)argc, sizeof(*arglen));
	if (UNLIKELY(arglen == NULL))
		return;

	for (buflen = 0, i = 0; i < (size_t)argc; i++) {
		arglen[i] = shim_strlen(argv[i]);
		buflen += arglen[i] + 1;
	}

	buf = (char *)calloc(buflen, sizeof(*buf));
	if (UNLIKELY(buf == NULL)) {
		free(arglen);
		return;
	}

	for (len = 0, i = 0; i < (size_t)argc; i++) {
		if (i) {
			(void)shim_strlcat(buf + len, " ", buflen - len);
			len++;
		}
		(void)shim_strlcat(buf + len, argv[i], buflen - len);
		len += arglen[i];
	}
	if (user) {
		shim_syslog(LOG_INFO, "invoked with '%s' by user %" PRIdMAX " '%s'\n", buf, (intmax_t)uid, user);
		pr_dbg("invoked with '%s' by user %" PRIdMAX " '%s'\n", buf, (intmax_t)uid, user);
	} else {
		shim_syslog(LOG_INFO, "invoked with '%s' by user %" PRIdMAX "\n", buf, (intmax_t)uid);
		pr_dbg("invoked with '%s' by user %" PRIdMAX "\n", buf, (intmax_t)uid);
	}
	free(buf);
	free(arglen);
}

/*
 *  stress_system_memory_info_log()
 *	dump system memory info
 */
void COLD stress_system_memory_info_log(void)
{
#if defined(HAVE_SYS_SYSINFO_H) && \
    defined(HAVE_SYSINFO) && \
    defined(HAVE_SYSLOG_H)
	struct sysinfo info;

	(void)shim_memset(&info, 0, sizeof(info));
	if (LIKELY(sysinfo(&info) == 0)) {
		shim_syslog(LOG_INFO, "memory (MB): total %.2f, "
			"free %.2f, "
			"shared %.2f, "
			"buffer %.2f, "
			"swap %.2f, "
			"free swap %.2f\n",
			(double)(info.totalram * info.mem_unit) / STRESS_MB,
			(double)(info.freeram * info.mem_unit) / STRESS_MB,
			(double)(info.sharedram * info.mem_unit) / STRESS_MB,
			(double)(info.bufferram * info.mem_unit) / STRESS_MB,
			(double)(info.totalswap * info.mem_unit) / STRESS_MB,
			(double)(info.freeswap * info.mem_unit) / STRESS_MB);
	}
#endif
}

/*
 *  stress_system_info_log()
 *	dump system info
 */
static inline void COLD stress_system_info_log(void)
{
#if defined(HAVE_UNAME) && 		\
    defined(HAVE_SYS_UTSNAME_H) &&	\
    defined(HAVE_SYSLOG_H)
	struct utsname buf;

	if (LIKELY(uname(&buf) >= 0)) {
		shim_syslog(LOG_INFO, "system: '%s' %s %s %s %s\n",
			buf.nodename,
			buf.sysname,
			buf.release,
			buf.version,
			buf.machine);
	}
#endif
}

/*
 *  stress_page_mmap()
 *	mmap an anonymous shared page
 */
static void * COLD stress_page_mmap(
	const int prot,
	const char *prot_str,
	const size_t page_size)
{
	void *ptr;

	ptr = stress_mmap_anon_shared(page_size, prot);
	if (UNLIKELY(ptr == MAP_FAILED)) {
		pr_err("cannot mmap %s %zu byte shared page%s, errno=%d (%s)\n",
			prot_str, page_size, stress_memory_free_get(),
			errno, strerror(errno));
	}
	return ptr;
}

/*
 *  stress_shared_mmap()
 *	mmap shared region, with an extra page at the end
 *	that is marked read-only to stop accidental smashing
 *	from a run-away stack expansion
 */
static inline void COLD stress_shared_mmap(void)
{
	const size_t page_size = stress_memory_page_size_get();
	size_t len = sizeof(stress_shared_t);
	size_t sz = (len + (page_size << 1)) & ~(page_size - 1);
#if defined(HAVE_MPROTECT) ||	\
    (defined(HAVE_MREMAP) && defined(MAP_FIXED))
	void *last_page;
#endif

	g_shared = (stress_shared_t *)stress_mmap_anon_shared(sz,  PROT_READ | PROT_WRITE);
	if (UNLIKELY(g_shared == MAP_FAILED)) {
		pr_err("mmap %zu byte shared memory region failed%s, errno=%d (%s)\n",
			sz, stress_memory_free_get(), errno, strerror(errno));
		stress_stressor_list_free();
		exit(EXIT_FAILURE);
	}
	stress_memory_anon_name_set(g_shared, sz, "g_shared");

	/* Paranoid */
	(void)shim_memset(g_shared, 0, sz);
	g_shared->length = sz;
	g_shared->instance_count.started = 0;
	g_shared->instance_count.exited = 0;
	g_shared->instance_count.reaped = 0;
	g_shared->instance_count.failed = 0;
	g_shared->instance_count.alarmed = 0;
	g_shared->time_started = stress_time_now();

	/*
	 * libc on some systems warn that vfork is deprecated,
	 * we know this, force warnings off where possible
	 */
STRESS_PRAGMA_PUSH
STRESS_PRAGMA_WARN_OFF
#if defined(HAVE_VFORK)
	g_shared->vfork = vfork;
#else
	g_shared->vfork = fork;
#endif
STRESS_PRAGMA_POP

#if defined(HAVE_MPROTECT) ||	\
    (defined(HAVE_MREMAP) && defined(MAP_FIXED))
	last_page = ((uint8_t *)g_shared) + sz - page_size;
#endif

#if defined(HAVE_MPROTECT)
	/* Make last page trigger a segfault if it is accessed */
	(void)mprotect(last_page, page_size, PROT_NONE);
	stress_memory_anon_name_set(last_page, page_size,  "g_shared_guard");
#elif defined(HAVE_MREMAP) &&	\
      defined(MAP_FIXED)
	{
		void *new_last_page;

		/* Try to remap last page with PROT_NONE */
		(void)munmap(last_page, page_size);
		new_last_page = mmap(last_page, page_size, PROT_NONE,
			MAP_SHARED | MAP_ANON | MAP_FIXED, -1, 0);
		/* Failed, retry read-only */
		if (UNLIKELY(new_last_page == MAP_FAILED))
			new_last_page = mmap(last_page, page_size, PROT_READ,
				MAP_SHARED | MAP_ANON | MAP_FIXED, -1, 0);
		/* Can't remap, bump length down a page */
		if (UNLIKELY(new_last_page == MAP_FAILED))
			g_shared->length -= page_size;
		if (LIKELY(new_last_page != MAP_FAILED))
			stress_memory_anon_name_set(last_page, page_size,  "g_shared_guard");
	}
#endif
	/*
	 *  mmap some pages for testing invalid arguments in
	 *  various stressors, get the allocations done early
	 *  to avoid later mmap failures on stressor child
	 *  processes
	 */
	g_shared->mapped.page_none = stress_page_mmap(PROT_NONE, "PROT_NONE", page_size);
	if (UNLIKELY(g_shared->mapped.page_none == MAP_FAILED))
		goto err_unmap_shared;
	stress_memory_anon_name_set(g_shared->mapped.page_none, page_size, "mapped-none");

	g_shared->mapped.page_ro = stress_page_mmap(PROT_READ, "PROT_READ", page_size);
	if (UNLIKELY(g_shared->mapped.page_ro == MAP_FAILED))
		goto err_unmap_page_none;
	stress_memory_anon_name_set(g_shared->mapped.page_ro, page_size, "mapped-ro");

	g_shared->mapped.page_wo = stress_page_mmap(PROT_WRITE, "PROT_WRITE", page_size);
	if (UNLIKELY(g_shared->mapped.page_wo == MAP_FAILED))
		goto err_unmap_page_ro;
	stress_memory_anon_name_set(g_shared->mapped.page_wo, page_size, "mapped-wo");

	return;

err_unmap_page_ro:
	(void)stress_munmap_anon_shared(g_shared->mapped.page_ro, page_size);
err_unmap_page_none:
	(void)stress_munmap_anon_shared(g_shared->mapped.page_none, page_size);
err_unmap_shared:
	(void)stress_munmap_anon_shared((void *)g_shared, g_shared->length);
	stress_stressor_list_free();
	exit(EXIT_FAILURE);
}

/*
 *  stress_shared_readonly()
 *	make global shared memory read-only
 */
void stress_shared_readonly(void)
{
#if defined(HAVE_MPROTECT)
	(void)mprotect((void *)g_shared->checksum.checksums, g_shared->checksum.size, PROT_READ);
	(void)mprotect((void *)g_shared->stat.stats, g_shared->stat.size, PROT_READ);
	(void)mprotect((void *)g_shared, g_shared->length, PROT_READ);
#endif
}

/*
 *  stress_shared_unmap()
 *	unmap shared region
 */
void COLD stress_shared_unmap(void)
{
	const size_t page_size = stress_memory_page_size_get();

	(void)stress_munmap_anon_shared(g_shared->mapped.page_wo, page_size);
	(void)stress_munmap_anon_shared(g_shared->mapped.page_ro, page_size);
	(void)stress_munmap_anon_shared(g_shared->mapped.page_none, page_size);
	if (g_shared->checksum.checksums)
		(void)stress_munmap_anon_shared((void *)g_shared->checksum.checksums, g_shared->checksum.size);
	if (g_shared->stat.stats)
		(void)stress_munmap_anon_shared((void *)g_shared->stat.stats, g_shared->stat.size);
	(void)stress_munmap_anon_shared((void *)g_shared, g_shared->length);
}

/*
 *  stress_shared_mmap_misc()
 *	miscellaneous allocations; mmap checksum and stats,
 *	this can only be called once all the number of
 *	stressor instances are known.
 */
static inline void COLD stress_shared_mmap_misc(void)
{
	const size_t n_instances = stress_stressor_list.n_instances;
	size_t sz;

	if (UNLIKELY(n_instances == 0)) {
		g_shared->checksum.checksums = NULL;
		g_shared->checksum.size = 0;
		g_shared->stat.stats = NULL;
		g_shared->stat.size = 0;
		return;
	}

	/*
	 *  copy of checksums and run data in a different shared
	 *  memory segment so that we can sanity check these for
	 *  any form of corruption
	 */
	sz = sizeof(stress_checksum_t) * n_instances;
	g_shared->checksum.checksums = (stress_checksum_t *)stress_mmap_anon_shared(sz, PROT_READ | PROT_WRITE);
	if (UNLIKELY(g_shared->checksum.checksums == MAP_FAILED)) {
		pr_err("mmap %zu byte checksums failed%s, errno=%d (%s)\n",
			sz, stress_memory_free_get(),
			errno, strerror(errno));
		g_shared->checksum.checksums = NULL;
		goto err;
	}
	stress_memory_anon_name_set(g_shared->checksum.checksums, sz, "checksum");
	(void)shim_memset(g_shared->checksum.checksums, 0, sz);
	g_shared->checksum.size = sz;

	/*
	 *  stats for all the stressor instances
	 */
	sz = sizeof(stress_stats_t) * n_instances;
	g_shared->stat.stats = (stress_stats_t *)stress_mmap_anon_shared(sz, PROT_READ | PROT_WRITE);
	if (UNLIKELY(g_shared->stat.stats == MAP_FAILED)) {
		pr_err("mmap %zu byte stats array failed%s, errno=%d (%s)\n",
			sz, stress_memory_free_get(),
			errno, strerror(errno));
		g_shared->stat.stats = NULL;
		goto err;
	}
	stress_memory_anon_name_set(g_shared->stat.stats, sz, "stats");
	(void)shim_memset(g_shared->stat.stats, 0, sz);
	g_shared->stat.size = sz;

	return;

err:
	stress_shared_unmap();
	stress_stressor_list_free();
	exit(EXIT_FAILURE);

}

/*
 *  stress_unimplementd_exclude()
 *	report why an unimplemented stressor will be skipped
 */
static void COLD stress_unimplementd_exclude(const stress_stressor_t *stressor)
{
	static const char msg[] = "stressor will be skipped, it is not implemented on "
				  "this system";
	const char *name = stressor->name;
	const stressor_info_t *info = stressor->info;

#if defined(HAVE_UNAME) &&	\
    defined(HAVE_SYS_UTSNAME_H)
	struct utsname buf;

	if (LIKELY(uname(&buf) >= 0)) {
		if (info->unimplemented_reason) {
			pr_inf_skip("%s %s: %s %s (%s)\n",
				name, msg, stress_uname_info_get(),
				stress_compiler_get(),
				info->unimplemented_reason);
		} else {
			pr_inf_skip("%s %s: %s %s\n",
				name, msg, stress_uname_info_get(),
				stress_compiler_get());
		}
	}
#else
	if (info->unimplemented_reason) {
		pr_inf_skip("%s %s: %s (%s)\n",
			name, msg, stress_compiler_get(),
			info->unimplemented_reason);
	} else {
		pr_inf_skip("%s %s: %s\n",
			name, msg, stress_compiler_get());
	}
#endif
}

/*
 *  stress_unsupported_exclude()
 *	tag stressor proc count to be excluded
 */
static inline void COLD stress_unsupported_exclude(bool *unsupported)
{
	stress_list_item_t *item;

	item = stress_stressor_list.head;
	while (item) {
		stress_list_item_t *next = item->next;
		const stress_stressor_t *stressor = item->stressor;

		if (stressor->info->supported &&
		    (stressor->info->supported(item->stressor->name) < 0)) {
			next = stress_stressor_list_item_remove(item);
			*unsupported = true;
		}
		item = next;
	}

	item = stress_stressor_list.head;
	while (item) {
		stress_list_item_t *next = item->next;
		const stress_stressor_t *stressor = item->stressor;

		if (stressor->info->stressor == stress_unimplemented) {
			stress_unimplementd_exclude(stressor); //->name, stressor->info);
			next = stress_stressor_list_item_remove(item);
			*unsupported = true;
		}
		item = next;
	}
}

/*
 *  stress_max_processes_limit_set()
 *	set maximum number of processes for specific stressors
 */
static void COLD stress_max_processes_limit_set(void)
{
#if defined(HAVE_GETRLIMIT) &&	\
    defined(RLIMIT_NPROC)
	stress_list_item_t *item;
	struct rlimit limit;

	if (UNLIKELY(getrlimit(RLIMIT_NPROC, &limit) < 0))
		return;

	for (item = stress_stressor_list.head; item; item = item->next) {
		const stressor_info_t *info;

		info = item->stressor->info;
		if (info && info->limit_set && item->instances) {
			const uint64_t max = (uint64_t)limit.rlim_cur / (uint64_t)item->instances;

			info->limit_set(max);
		}
	}
#endif
}

/*
 *  stress_stressor_list_item_add()
 *	add a stressor to the stressor list, terminate if out of memory.
 */
static stress_list_item_t *stress_stressor_list_item_add(
	const stress_stressor_t *stressor,
	const uint32_t instances)
{
	stress_list_item_t *item;

	item = (stress_list_item_t *)calloc(1, sizeof(*item));
	if (UNLIKELY(item == NULL)) {
		(void)fprintf(stderr, "allocate %zu byte stressor state info failed%s\n",
			sizeof(*item), stress_memory_free_get());
		exit(EXIT_FAILURE);
	}
	item->stressor = stressor;
	item->instances = instances;
	item->prev = NULL;
	item->next = NULL;

	/* Add to end of list */
	if (stress_stressor_list.tail)
		stress_stressor_list.tail->next = item;
	else
		stress_stressor_list.head = item;
	item->prev = stress_stressor_list.tail;
	stress_stressor_list.tail = item;
	stress_stressor_list.n_items++;
	stress_stressor_list.n_instances += instances;

	return item;
}

/*
 *  stress_stressors_init()
 *	initialize any stressors that will be used
 */
static void COLD stress_stressors_init(void)
{
	stress_list_item_t *item;

	for (item = stress_stressor_list.head; item; item = item->next) {
		const stressor_info_t *info;

		info = item->stressor->info;
		if (info && info->init)
			info->init(item->instances);
	}
}

/*
 *  stress_stressors_deinit()
 *	de-initialize any stressors that will be used
 */
static void COLD stress_stressors_deinit(void)
{
	stress_list_item_t *item;

	for (item = stress_stressor_list.head; item; item = item->next) {
		const stressor_info_t *info;

		info = item->stressor->info;
		if (info && info->deinit)
			info->deinit();
	}
}

/*
 *  stress_stressor_defaults_set()
 *	set up stressor default settings that can be overridden
 *	by user later on
 */
static inline void COLD stress_stressor_defaults_set(void)
{
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		if (stressors[i].info && stressors[i].info->default_set)
			stressors[i].info->default_set();
	}
}

/*
 *  stressor_stats_size()
 * 	calculate heap required for all stressor metrics and
 * 	metrics descriptions for all stressors. 8 bytes per
 * 	alloc is added for allocation alignment for 64 bit
 * 	systems.
 */
static inline size_t COLD stressor_stats_size(void)
{
	register size_t total = 0;
	register stress_list_item_t *item;

	for (item = stress_stressor_list.head; item; item = item->next) {
		size_t n;

		n = item->stressor->info->max_metrics_items;
		n = (n == 0) ? STRESS_METRICS_ITEMS_DEFAULT_SIZE : n;

		/* add in number of raw metrics for all instances and all metrics */
		total += 8 + (sizeof(double) * item->instances * n);
		/* add in number of metrics descriptions for all metrics */
		total += 8 + (sizeof(stress_metrics_desc_t) * n);
		/* add in per stressor info, 1 per instance */
		total += 8 + sizeof(stress_metrics_info_t);
	}
	return total;
}

/*
 *  stress_pathological_exclude()
 *	Disable pathological stressors if user has not explicitly
 *	request them to be used. Let's play safe.
 */
static inline void COLD stress_pathological_exclude(void)
{
	if (!(g_opt_flags & OPT_FLAGS_PATHOLOGICAL)) {
		stress_list_item_t *item = stress_stressor_list.head;

		while (item) {
			stress_list_item_t *next = item->next;

			if (item->stressor->info->classifier & CLASS_PATHOLOGICAL) {
				if (item->instances > 0) {
					const char *name = item->stressor->name;

					pr_inf("disabled '%s' as it "
						"may hang or reboot the machine "
						"(enable it with the "
						"--pathological option)\n", name);
				}
				next = stress_stressor_list_item_remove(item);
			}
			item = next;
		}
	}
}

/*
 *  stress_stats_buffers_setup()
 *	setup the stats data from the shared memory
 */
static inline int COLD stress_stats_buffers_setup(void)
{
	stress_list_item_t *item;
	stress_stats_t *stats = g_shared->stat.stats;

	for (item = stress_stressor_list.head; item; item = item->next) {
		size_t sz;
		int32_t i;
		stress_metrics_info_t *mi;
		size_t n;

		n = item->stressor->info->max_metrics_items;
		n = (n == 0) ? STRESS_METRICS_ITEMS_DEFAULT_SIZE : n;

		mi = (stress_metrics_info_t *)stress_shared_heap_malloc(sizeof(*mi));
		if (UNLIKELY(mi == NULL))
			return -1;
		sz = n * sizeof(*mi->metrics_desc);
		mi->metrics_desc = (stress_metrics_desc_t *)stress_shared_heap_malloc(sz);
		if (UNLIKELY(mi->metrics_desc == NULL))
			return -1;
		mi->num_metrics_items = 0;
		mi->max_metrics_items = n;
		mi->overflow_metrics_items = false;

		for (i = 0; i < item->instances; i++, stats++) {
			size_t j;

			item->stats[i] = stats;
			item->metrics_info = mi;
			sz = n * sizeof(*stats->metrics_values);
			stats->metrics_values = (double *)stress_shared_heap_malloc(sz);
			if (UNLIKELY(stats->metrics_values == NULL))
				return -1;
			for (j = 0; j < n; j++) {
				stats->metrics_values[j] = 0.0;
				mi->metrics_desc[j].description[0] = '\0';
				mi->metrics_desc[j].mean_type = 0;
			}
		}
	}
	return 0;
}

/*
 *  stress_with()
 *	parse --with option
 */
static bool COLD stress_with(const int32_t instances)
{
	char *opt_with = NULL;
	char *dup_with;
	char *str;
	char *token;
	char *saveptr = NULL;

	if (!stress_setting_get("with", &opt_with))
		return false;

	dup_with = stress_const_optdup(opt_with);
	if (!dup_with)
		exit(EXIT_FAILURE);

	g_opt_flags |= (OPT_FLAGS_WITH | OPT_FLAGS_SET);

	for (str = dup_with; (token = shim_strtok_r(str, ",", &saveptr)) != NULL; str = NULL) {
		const stress_list_item_t *item;
		const ssize_t i = stress_stressor_find(token);

		if (i < 0) {
			(void)fprintf(stderr, "unknown stressor: '%s', "
				"invalid --with option\n", token);
			free(dup_with);
			exit(EXIT_FAILURE);
		}
		item = stress_stressor_list_item_add(&stressors[i], instances);
		if (UNLIKELY(item == NULL)) {
			(void)fprintf(stderr, "allocate %zu byte stressor state info failed%s\n",
				sizeof(*item), stress_memory_free_get());
			free(dup_with);
			exit(EXIT_FAILURE);
		}
	}
	free(dup_with);
	return true;
}

/*
 *  stress_stressors_random_enable()
 *	enable random number of stressors
 */
static void COLD stress_stressors_random_enable(void)
{
	int32_t i = 0;
	int32_t opt_random = 0;

	/* Don't enable all if some stressors are set */
	if (g_opt_flags & OPT_FLAGS_SET) {
		(void)fprintf(stderr, "cannot specify random option with "
			"other stress processes selected\n");
		exit(EXIT_FAILURE);
	}

	(void)stress_setting_get("random", &opt_random);

	while (i < opt_random) {
		const size_t j = stress_mwcsizemodn(SIZEOF_ARRAY(stressors));
		const struct stress_stressor_t *stressor = &stressors[j];
		const stress_list_item_t *item;

		/* Don't select stressor if it's pathological */
		if (!(g_opt_flags & OPT_FLAGS_PATHOLOGICAL) &&
		    (stressor->info->classifier & CLASS_PATHOLOGICAL))
			continue;

		/* Don't select stressor if it's not implemented */
		if (stressor->info->stressor == stress_unimplemented)
			continue;

		/* Don't select stressor if it's not supported */
		pr_silent(true);
		if (stressor->info->supported && stressor->info->supported(stressor->name) < 0) {
			pr_silent(false);
			continue;
		}
		pr_silent(false);

		item = stress_stressor_list_item_add(&stressors[j], 1);
		if (UNLIKELY(item == NULL)) {
			(void)fprintf(stderr, "allocate %zu byte stressor state info failed%s\n",
				sizeof(*item), stress_memory_free_get());
			exit(EXIT_FAILURE);
		}
		i++;
	}
}

/*
 *  stress_stressors_enable()
 *	enable stressors
 */
static void COLD stress_stressors_enable(const int32_t instances)
{
	size_t i;

	/* --with option enabled? */
	if (stress_with(instances))
		return;

	/* Don't enable all if some stressors are set */
	if (g_opt_flags & OPT_FLAGS_SET)
		return;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		const stress_list_item_t *item = stress_stressor_list_item_add(&stressors[i], instances);

		if (UNLIKELY(item == NULL)) {
			(void)fprintf(stderr, "allocate %zu byte stressor state info failed%s\n",
				sizeof(*item), stress_memory_free_get());
			exit(EXIT_FAILURE);
		}
	}
}

/*
 *  stress_stressor_enable()
 *	enable a stressor
 */
static void COLD stress_stressor_enable(const stress_stressor_t *stressor)
{
	if (g_opt_flags & OPT_FLAGS_SEQUENTIAL)
		stress_stressor_list_item_add(stressor, opt_sequential);
	else if (g_opt_flags & OPT_FLAGS_ALL)
		stress_stressor_list_item_add(stressor, opt_parallel);
	else if (g_opt_flags & OPT_FLAGS_PERMUTE)
		stress_stressor_list_item_add(stressor, opt_permute);
}

/*
 *  stress_classes_enable()
 *	enable stressors based on class
 */
static void COLD stress_classes_enable(const uint32_t classifier)
{
	size_t i;

	if (!classifier)
		return;

	/* This indicates some stressors are set */
	g_opt_flags |= OPT_FLAGS_SET;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		if (stressors[i].info->classifier & classifier)
			stress_stressor_enable(&stressors[i]);
	}
}

/*
 *  stress_class_get()
 *	parse for allowed class types, return bit mask of types in
 *	opt_class. Return 0 for OK, -1 for terminate.
 */
static int stress_class_get(uint32_t *opt_class, int *ret)
{
	char *str;
	char *token;
	char *class_str = NULL;
	char *saveptr = NULL;

	*ret = EXIT_SUCCESS;
	*opt_class = 0;
	if (!stress_setting_get("class", &class_str))
		return 0;

	*opt_class = 0;
	for (str = class_str; (token = shim_strtok_r(str, ",", &saveptr)) != NULL; str = NULL) {
		uint32_t cl = stress_class_id_get(token);

		if (!cl) {
			size_t i;
			const size_t len = shim_strlen(token);

			if ((len > 1) && (token[len - 1] == '?')) {
				token[len - 1] = '\0';

				cl = stress_class_id_get(token);
				if (cl) {
					size_t j;

					(void)printf("class '%s' stressors:",
						token);
					for (j = 0; j < SIZEOF_ARRAY(stressors); j++) {
						if (stressors[j].info->classifier & cl)
							(void)printf(" %s", stressors[j].name);
					}
					(void)printf("\n");
					return -1;
				}
			}
			(void)fprintf(stderr, "unknown class: '%s', "
				"available classes:", token);
			for (i = 0; i < SIZEOF_ARRAY(stress_classes); i++)
				(void)fprintf(stderr, " %s", stress_classes[i].name);
			(void)fprintf(stderr, "\n\n");
			*ret = EXIT_FAILURE;
			return -1;
		}
		*opt_class |= cl;
	}
	stress_classes_enable(*opt_class);
	return 0;
}

/*
 *  stress_feature_tree_insert()
 *	insert node into tree
 */
static void OPTIMIZE3 stress_feature_tree_insert(
	stress_feature_tree_t **head,
	stress_feature_tree_t *node)
{
	while (*head) {
		const int cmp = shim_strcmp(node->name, (*head)->name);

		head = (cmp < 0) ? &(*head)->left : &(*head)->right;
	}
	*head = node;
}

/*
 *  stress_feature_tree_insert()
 *	find node name in tree
 */
static stress_feature_tree_t * OPTIMIZE3 stress_feature_tree_find(
	stress_feature_tree_t *head,
	const char *name)
{
	while (head) {
		const int cmp = shim_strcmp(name, head->name);

		if (UNLIKELY(cmp == 0))
			return head;
		head = (cmp < 0) ? head->left : head->right;
	}
	return NULL;
}

/*
 *  stress_feature_tree_str()
 *	in-order tree traverse gathering up name in str
 */
static void OPTIMIZE3 stress_feature_tree_str(
	const stress_feature_tree_t *node,
	char *str,
	const size_t len)
{
	if (!node)
		return;
	stress_feature_tree_str(node->left, str, len);
	shim_strlcat(str, " ", len);
	shim_strlcat(str, node->name, len);
	stress_feature_tree_str(node->right, str, len);
}

/*
 *  stress_feature_tree_free
 *	tree free
 */
static void OPTIMIZE3 stress_feature_tree_free(
	stress_feature_tree_t *node)
{
	if (node) {
		stress_feature_tree_free(node->left);
		stress_feature_tree_free(node->right);
		node->left = NULL;
		node->right = NULL;
	}
}

/*
 *  stress_exercises_features_unique()
 *	gather up and report unique feature names in
 *	alphabetical order
 */
static void COLD stress_exercises_features_unique(
	const char *opt,
	const char *feature,
	const stress_exercise_type_t type)
{
	size_t i;
	size_t len = 1;
	char *str = NULL;

	stress_feature_tree_t *root = NULL;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
		const stress_stressor_t *stressor = &stressors[i];
		const stress_exercises_t * const exercises = stressor->info->exercises;
		const char *name;
		size_t j;

		if (!exercises)
			continue;

		for (j = 0; (name = exercises[j].name) != NULL; j++) {
			if ((exercises[j].type == type) &&
			    (stress_feature_tree_find(root, name) == NULL)) {
				stress_feature_tree_t *node;

				node = (stress_feature_tree_t *)calloc(1, sizeof(*node));
				if (UNLIKELY(node == NULL))
					break;
				node->name = name;
				stress_feature_tree_insert(&root, node);
				len += shim_strlen(name) + 1;
			}
		}
	}

	str = (char *)calloc(len, sizeof(*str));
	if (UNLIKELY(str == NULL)) {
		(void)fprintf(stderr, "option %s feature '%s' not known\n", opt, feature);
		return;
	}

	stress_feature_tree_str(root, str, len);
	stress_feature_tree_free(root);

	(void)fprintf(stderr, "option %s feature '%s' not known, choices are:%s\n", opt, feature, str);
	free(str);
}

/*
 *  stress_exercises_detail_show()
 *	show per stressor exercising details
 */
static void COLD stress_exercises_detail_show(
	const stress_exercise_type_t type)
{
	size_t j;

	pr_inf("%s:\n", stress_exercise_type_str(type));
	for (j = 0; j < SIZEOF_ARRAY(stressors); j++) {
		const stress_stressor_t *stressor = &stressors[j];
		const stress_exercises_t * const exercises = stressor->info->exercises;

		if (stressor->info->exercises) {
			size_t len = 1;
			size_t n;
			size_t i;
			char *newstr;
			char **array;

			/* string long enough for the text */
			for (n = 0, i = 0; exercises[i].name; i++) {
				if (exercises[i].type == type) {
					len += shim_strlen(exercises[i].name) + 2;
					n++;
				}
			}

			if (n == 0)
				continue;

			array = (char **)calloc(n, sizeof(*array));
			if (UNLIKELY(array == NULL))
				continue;

			for (n = 0, i = 0; exercises[i].name; i++) {
				if (exercises[i].type == type) {
					array[n] = shim_unconstify_ptr(exercises[i].name);
					n++;
				}
			}

			shim_qsort(array, n, sizeof(*array), stress_sort_cmp_str);

			newstr = (char *)calloc(len, sizeof(*newstr));
			if (UNLIKELY(newstr == NULL)) {
				free(array);
				continue;
			}
			for (i = 0; i < n; i++) {
				shim_strlcat(newstr, " ", len);
				shim_strlcat(newstr, array[i], len);
			}
			pr_inf("  %s:%s\n", stressor->name, newstr);

			free(newstr);
			free(array);
		}
	}
}

/*
 *  stress_exercises_get()
 *	parse for exercises option that matches type
 *	and a name in the opt string list
 */
static int COLD stress_exercises_get(
	const char *opt,
	const stress_exercise_type_t type,
	int *ret)
{
	char *str = NULL;
	const char *token;
	char *opt_str;
	char *saveptr = NULL;

	*ret = EXIT_SUCCESS;
	if (!stress_setting_get(opt, &str))
		return 0;

	if (!shim_strcmp(str, "?")) {
		stress_exercises_detail_show(type);
		*ret = EXIT_SUCCESS;
		return -1;
	}

	opt_str = strdup(str);
	if (!opt_str) {
		(void)fprintf(stderr, "duplicate string for %s failed, out of memory\n", opt);
		*ret = EXIT_FAILURE;
		return -1;
	}

	for (str = opt_str; (token = shim_strtok_r(str, ",", &saveptr)) != NULL; str = NULL) {
		size_t i;
		bool mismatch = true;

		for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
			const stress_exercises_t * const exercises = stressors[i].info->exercises;
			size_t j;

			if (!exercises)
				continue;

			for (j = 0; exercises[j].name; j++) {
				if ((exercises[j].type == type) &&
				    !shim_strcmp(exercises[j].name, token)) {
					stress_list_item_t *item;
					bool enabled = false;

					for (item = stress_stressor_list.head; item; item = item->next) {
						if (item->stressor == &stressors[i]) {
							enabled = true;
							break;
						}
					}
					if (!enabled) {
						stress_stressor_enable(&stressors[i]);

						/* Indicate some stressors are set */
						g_opt_flags |= OPT_FLAGS_SET;
						/* Indicate --exercise-* is used */
						opt_exercise_used = true;
					}
					mismatch = false;
					break;
				}
			}
		}
		if (mismatch) {
			stress_exercises_features_unique(opt, token, type);
			*ret = EXIT_FAILURE;
			free(opt_str);
			return -1;
		}
	}
	free(opt_str);
	return 0;
}

/*
 *  stress_oom_avoid_bytes_check()
 *  	check if oom-avoid-bytes option is too large and adjust
 *  	down to 50% of free memory
 */
static void COLD stress_oom_avoid_bytes_check(void)
{
	stress_memory_info_t memory_info;
	size_t bytes;
	static const char *setting = "oom-avoid-bytes";

	if (!stress_setting_get(setting, &bytes))
		return;

	stress_memory_info_get(&memory_info);
	if ((memory_info.freemem > 0) && (bytes > memory_info.freemem / 2)) {
		char buf[32];

		bytes = memory_info.freemem / 2;
		pr_inf("option --oom-avoid-bytes too large, limiting to "
			"50%% (%s) of free memory\n",
			stress_uint64_to_str(buf, sizeof(buf), (uint64_t)bytes, 1, true));
	}
	stress_setting_global_set(setting, TYPE_ID_SIZE_T, &bytes);
	stress_setting_global_set_true("oom-avoid");
	g_opt_flags |= OPT_FLAGS_OOM_AVOID;
}

/*
 *  stress_stressor_option()
 *	get option and set global option flag
 */
static void stress_stressor_option(
	const char *opt,
	const uint64_t opt_flag,
	int32_t *value)
{
	int32_t v = 0;

	if (stress_setting_get(opt, &v))
		g_opt_flags |= opt_flag;
	if (value)
		*value = v;
}

/*
 *  stress_opts_parse
 *	parse argv[] and set stress-ng options accordingly
 */
int COLD stress_opts_parse(int argc, char **argv, const bool jobmode)
{
	optind = 0;

	for (;;) {
		int c;
		int option_index;
		int ret;
		size_t i;

		opterr = (!jobmode) ? opterr : 0;
next_opt:
		if ((c = getopt_long(argc, argv, "?AB:C:D:F:I:KL:MOP:R:S:T:VY:a:b:c:d:f:hi:j:kl:m:no:p:vqr:s:t:u:w:x:y:",
			stress_long_options, &option_index)) == -1) {
			break;
		}

		for (i = 0; i < SIZEOF_ARRAY(stressors); i++) {
			if (stressors[i].short_getopt == c) {
				stress_list_item_t *item;
				const char *name = stress_opt_name_find(c);
				uint32_t instances;

				instances = stress_get_int32_instance_percent(optarg);
				stress_check_max_stressors(name, instances);
				item = stress_stressor_list_item_add(&stressors[i], instances);

				g_item_current = item;
				g_opt_flags |= OPT_FLAGS_SET;
				goto next_opt;
			}
			if (stressors[i].op == (stress_op_t)c) {
				uint64_t bogo_max_ops;

				bogo_max_ops = stress_get_uint64(optarg);
				stress_check_range(stress_opt_name_find(c), bogo_max_ops, MIN_OPS, MAX_OPS);
				/* We don't need to set this, but it may be useful */
				stress_setting_global_set(stress_opt_name_find(c), TYPE_ID_UINT64, &bogo_max_ops);
				if (g_item_current)
					g_item_current->bogo_max_ops = bogo_max_ops;
				goto next_opt;
			}
			if (stressors[i].info->opts) {
				const stressor_info_t *info = stressors[i].info;
				size_t j;

				for (j = 0; info->opts[j].opt_name; j++) {
					if (info->opts[j].opt == c) {
						ret = stress_parse_opt(stressors[i].name, optarg, &info->opts[j]);
						if (ret < 0)
							return EXIT_FAILURE;
						goto next_opt;
					}
				}
			}
		}
		for (i = 0; main_opts[i].opt_name; i++) {
			if (c == main_opts[i].opt) {
				ret = stress_parse_opt("global", optarg, &main_opts[i]);
				if (ret < 0)
					return EXIT_FAILURE;
				goto next_opt;
			}
		}
		for (i = 0; i < SIZEOF_ARRAY(opt_flags); i++) {
			if (c == opt_flags[i].opt) {
				stress_setting_global_set_true(stress_opt_name_find(c));
				g_opt_flags |= opt_flags[i].opt_flag;
				g_pr_log_flags |= opt_flags[i].pr_log_flag;
				goto next_opt;
			}
		}

		/* only act on options that are special cases */
		switch (c) {
		case OPT_config:
			(void)printf("config:\n");
			for (i = 0; stress_config[i]; i++)
				(void)printf("%s\n", stress_config[i]);
			exit(EXIT_SUCCESS);
		case OPT_help:
			stress_usage();
			break;
		case OPT_query:
			if (!jobmode)
				(void)printf("try '%s --help' or 'man stress-ng' for more information.\n", g_prog_name);
			return EXIT_FAILURE;
		case OPT_stressors:
			stress_stressor_names_show();
			exit(EXIT_SUCCESS);
		case OPT_version:
			stress_version();
			exit(EXIT_SUCCESS);
		case OPT_verifiable:
			stress_verifiable();
			exit(EXIT_SUCCESS);
		default:
			if (!jobmode)
				(void)printf("unknown option (%d)\n",c);
			return EXIT_FAILURE;
		}
	}

	if (optind < argc) {
		bool unicode = false;

		(void)printf("error: unrecognised option:");
		while (optind < argc) {
			(void)printf(" %s", argv[optind]);
			if (((argv[optind][0] & 0xff) == 0xe2) &&
			    ((argv[optind][1] & 0xff) == 0x88)) {
				unicode = true;
			}
			optind++;
		}
		(void)printf("\n");
		if (unicode)
			(void)printf("note: a Unicode minus sign was used instead of an ASCII '-' for an option\n");
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

/*
 *  stress_stats_alloc()
 *	allocate array of stats based on n stats required
 */
static COLD void stress_stats_alloc(stress_stats_t ***stats, const int32_t n)
{
	if (UNLIKELY(n < 1)) {
		pr_err("allocation of %" PRId32 " elements is illegal\n", n);
		stress_stressor_list_free();
		exit(EXIT_FAILURE);
	}
	*stats = (stress_stats_t **)calloc((size_t)n, sizeof(stress_stats_t *));
	if (UNLIKELY(*stats == NULL)) {
		pr_err("allocate stats array of %" PRId32 " elements failed%s\n",
			n, stress_memory_free_get());
		stress_stressor_list_free();
		exit(EXIT_FAILURE);
	}
}

/*
 *  stress_default_timeout_set()
 *	set timeout to a default value if not already set
 */
static void COLD stress_default_timeout_set(const uint64_t timeout)
{
	const char *action;

	if (g_opt_timeout == TIMEOUT_NOT_SET) {
		g_opt_timeout = timeout;
		action = "defaulting";
	} else {
		action = "setting";
	}
	pr_inf("%s to a %s run per stressor\n",
		action, (g_opt_timeout == 0) ? "infinite" :
		stress_time_duration_to_str((double)g_opt_timeout, false, false));
}

/*
 *  stress_sequential_setup()
 *	setup for sequential --seq mode stressors
 */
static void COLD stress_sequential_setup(void)
{
	stress_list_item_t *item;

	stress_default_timeout_set(60);

	for (item = stress_stressor_list.head; item; item = item->next)
		stress_stats_alloc(&item->stats, item->instances);
}

/*
 *  stress_parallel_setup()
 *	setup for parallel mode stressors
 */
static void COLD stress_parallel_setup(void)
{
	stress_list_item_t *item;

	stress_default_timeout_set(DEFAULT_TIMEOUT);

	for (item = stress_stressor_list.head; item; item = item->next) {
		/*
		 * Share bogo ops between processes equally, rounding up
		 * if nonzero bogo_max_ops
		 */
		item->bogo_max_ops = item->instances ?
			(item->bogo_max_ops + (item->instances - 1)) / item->instances : 0;
		stress_stats_alloc(&item->stats, item->instances);
	}
}

/*
 *  stress_sequential_run()
 *	run stressors sequentially
 */
static inline void stress_sequential_run(
	const int32_t ticks_per_sec,
	double *duration,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	stress_list_item_t *item;
	stress_checksum_t *checksum = g_shared->checksum.checksums;
	size_t total_run = 0;
	size_t run = 0;
	const bool progress = !!(g_opt_flags & OPT_FLAGS_PROGRESS);
	const uint32_t n_stressors = stress_stressor_list.n_instances;

	if (progress) {
		for (item = stress_stressor_list.head; item; item = item->next)
			total_run++;
	}

	/*
	 *  Step through each stressor one by one
	 */
	for (item = stress_stressor_list.head; item && stress_continue_flag(); item = item->next) {
		stress_list_item_t *next;

		if (progress) {
			struct tm tm_finish;
			time_t t_finish;
			const char *name = item->stressor->name;
			char finish[64];

			t_finish = time(NULL);
			t_finish += g_opt_timeout * ((108 * (total_run - run)) / 100);
			t_finish += opt_pause * (total_run - run - 1);
			if (LIKELY(shim_localtime_r(&t_finish, &tm_finish) != NULL))
				(void)strftime(finish, sizeof(finish), "%T %F", &tm_finish);
			else
				*finish = '\0';

			run++;
			pr_inf("starting %s, %zu of %zu (%.2f%%)%s%s\n",
				name, run, total_run,
				(total_run > 0) ?  100.0 * (double)run / (double)total_run : 100.0,
				*finish ? ", finish at " : "", finish);
		}
		next = item->next;
		item->next = NULL;
		stress_run(ticks_per_sec, n_stressors, item, duration, success, resource_success,
			metrics_success, &checksum);
		item->next = next;
	}
	stress_metrics_check(success);
}

/*
 *  stress_parallel_run()
 *	run stressors in parallel
 */
static inline void stress_parallel_run(
	const int32_t ticks_per_sec,
	const uint32_t n_stressors,
	double *duration,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	stress_checksum_t *checksum = g_shared->checksum.checksums;

	/*
	 *  Run all stressors in parallel
	 */
	stress_run(ticks_per_sec, n_stressors, stress_stressor_list.head, duration, success, resource_success,
			metrics_success, &checksum);
	stress_metrics_check(success);
}

/*
 *  stress_permute_run()
 *	run stressors using permutations
 */
static inline void stress_permute_run(
	const int32_t ticks_per_sec,
	double *duration,
	bool *success,
	bool *resource_success,
	bool *metrics_success)
{
	stress_list_item_t *item;
	size_t i;
	size_t perms;
	size_t num_perms;
	size_t run = 0;
	const size_t max_perms = STRESS_MAX_PERMUTATIONS;
	char str[4096];
	uint32_t n_stressors = 0;

	for (perms = 0, item = stress_stressor_list.head; item; item = item->next) {
		item->ignore_permute = true;
		perms++;
	}

	if (perms > max_perms) {
		pr_inf("permute: limiting to first %zu stressors\n", max_perms);
		perms = max_perms;
	}

	num_perms = (1U << perms) - 1;

	for (i = 1; stress_continue_flag() && (i <= num_perms); i++) {
		size_t j;
		struct tm tm_finish;
		time_t t_finish;
		char finish[64];

		t_finish = time(NULL);
		t_finish += g_opt_timeout * ((108 * (num_perms - run)) / 100);
		if (LIKELY(shim_localtime_r(&t_finish, &tm_finish) != NULL))
			strftime(finish, sizeof(finish), "%T %F", &tm_finish);
		else
			*finish = '\0';

		*str = '\0';
		for (j = 0, item = stress_stressor_list.head; (j < max_perms) && item; item = item->next) {
			item->ignore_permute = ((i & (1U << j)) == 0);
			if (!item->ignore_permute) {
				n_stressors++;

				if (*str)
					shim_strlcat(str, ", ", sizeof(str));
				shim_strlcat(str, item->stressor->name, sizeof(str));
			}
			j++;
		}
		run++;
		pr_inf("starting %s, %zu of %zu (%.2f%%)%s%s\n",
			str, run, num_perms,
			100.0 * (double)run / (double)num_perms,
			*finish ? ", finish at " : "",
			finish);
		stress_parallel_run(ticks_per_sec, n_stressors, duration, success, resource_success, metrics_success);
	}
	for (item = stress_stressor_list.head; item; item = item->next) {
		item->ignore_permute = false;
	}
}

/*
 *  stress_executable_mlock()
 *	try to mlock image into memory so it
 *	won't get swapped out
 */
static inline void COLD stress_executable_mlock(void)
{
#if defined(MLOCKED_SECTION)
	extern void *__start_mlocked_text;
	extern void *__stop_mlocked_text;

	stress_mlock_region(&__start_mlocked_text, &__stop_mlocked_text);
#endif
}

/*
 *  stress_yaml_open()
 *	open YAML results file
 */
static inline FILE * COLD stress_yaml_open(const char *yaml_filename)
{
	FILE *yaml = NULL;

	if (yaml_filename) {
		yaml = fopen(yaml_filename, "w");
		if (!yaml)
			pr_err("cannot output YAML data to '%s'\n", yaml_filename);

		pr_yaml(yaml, "---\n");
		stress_yaml_buildinfo(yaml);
		stress_yaml_runinfo(yaml);
	}
	return yaml;
}

/*
 *  stress_yaml_close()
 *	close YAML results file
 */
static inline void COLD stress_yaml_close(FILE *yaml)
{
	if (yaml) {
		pr_yaml(yaml, "...\n");
		(void)fflush(yaml);
		(void)fclose(yaml);
	}
}

/*
 *  stress_global_lock_create()
 *	create global locks
 */
static int COLD stress_global_lock_create(void)
{
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	g_shared->perf.lock = stress_lock_create("perf");
	if (!g_shared->perf.lock) {
		pr_err("failed to create perf lock\n");
		return -1;
	}
#endif
	g_shared->pr_once.lock = stress_lock_create("warn-once");
	if (!g_shared->pr_once.lock) {
		pr_err("failed to create pr_once lock\n");
		return -1;
	}
	g_shared->net_port_map.lock = stress_lock_create("net-port");
	if (!g_shared->net_port_map.lock) {
		pr_err("failed to create net_port_map lock\n");
		return -1;
	}
	g_shared->metrics.lock = stress_lock_create("metrics");
	if (!g_shared->metrics.lock) {
		pr_err("failed to create metrics lock\n");
		return -1;
	}
	g_shared->drop_caches.lock = stress_lock_create("drop_caches");
	if (!g_shared->drop_caches.lock) {
		pr_err("failed to create drop caches lock\n");
		return -1;
	}
	return 0;
}

/*
 *  stress_global_lock_destroy()
 *	destroy global locks
 */
static void COLD stress_global_lock_destroy(void)
{
	if (g_shared->drop_caches.lock)
		stress_lock_destroy(g_shared->drop_caches.lock);
	if (g_shared->metrics.lock)
		stress_lock_destroy(g_shared->metrics.lock);
	if (g_shared->net_port_map.lock)
		stress_lock_destroy(g_shared->net_port_map.lock);
	if (g_shared->pr_once.lock)
		stress_lock_destroy(g_shared->pr_once.lock);
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	if (g_shared->perf.lock)
		stress_lock_destroy(g_shared->perf.lock);
#endif
}

/*
 *  stress_stressor_names_fixup()
 *	replace '_' with '-' in stressor name
 */
static inline void COLD stress_stressor_names_fixup(void)
{
	size_t i;

	for (i = 0; i < SIZEOF_ARRAY(stressors); i++)
		stress_munge_underscore(stressors[i].name, stressors[i].name, sizeof(stressors[i].name));
}

int main(int argc, char **argv, char **envp)
{
	size_t i;
	double duration = 0.0;			/* stressor run time in secs */
	FILE * volatile yaml = NULL;		/* YAML output file */
	char *yaml_filename = NULL;		/* YAML file name */
	char *log_filename;			/* log filename */
	char *job_filename = NULL;		/* job filename */
	int32_t ticks_per_sec;			/* clock ticks per second (jiffies) */
	uint32_t opt_class;			/* stressor class option */
	int32_t discarded;			/* thermalstat delay, discarded */
	const uint32_t cpus_online = (uint32_t)stress_cpus_online_get();
	const uint32_t cpus_configured = (uint32_t)stress_cpus_configured_get();
	int ret = EXIT_SUCCESS;			/* assume return exit is successful */
	bool unsupported = false;		/* true if stressors are unsupported */
	bool success = true;			/* assume successful run */
	bool resource_success = true;		/* assume we have enough resources */
	bool metrics_success = true;		/* assume metrics are sane */
	bool no_madvise = false;		/* don't disable madvise */
	bool quiet = false;			/* --quiet option */
	char *optstr;				/* option string */

	main_pid = getpid();

	/* Enable stress-ng stack smashing message */
	stress_stack_smash_check_flag_set(true);

	/* Fix up human readable stressor names */
	stress_stressor_names_fixup();

	/* Allow for process naming */
	stress_proc_name_init(argc, argv, envp);

	/* Error parsing/handling return point */
	if (setjmp(g_error_env) == 1) {
		ret = EXIT_FAILURE;
		goto exit_ret;
	}

	/* --exec stressor uses this to exec itself and then exit early */
	if ((argc == 2) && !shim_strcmp(argv[1], "--exec-exit")) {
		ret = EXIT_SUCCESS;
		goto exit_ret;
	}

	stress_stressor_list_init();

	(void)stress_memory_page_size_get();
	stress_stressor_defaults_set();

	if (UNLIKELY(stress_cpus_configured_get() < 0)) {
		pr_err("sysconf failed, number of cpus configured unknown, errno=%d: (%s)\n",
			errno, strerror(errno));
		ret = EXIT_FAILURE;
		goto exit_settings_free;
	}
	ticks_per_sec = stress_ticks_per_second_get();
	if (UNLIKELY(ticks_per_sec < 0)) {
		pr_err("sysconf failed, clock ticks per second unknown, errno=%d (%s)\n",
			errno, strerror(errno));
		ret = EXIT_FAILURE;
		goto exit_settings_free;
	}

	ret = stress_opts_parse(argc, argv, false);
	if (ret != EXIT_SUCCESS)
		goto exit_settings_free;


	if ((g_pr_log_flags & (PR_LOG_FLAGS_STDERR | PR_LOG_FLAGS_STDOUT)) ==
	    (PR_LOG_FLAGS_STDERR | PR_LOG_FLAGS_STDOUT)) {
		(void)pr_err("stderr and stdout cannot be used together\n");
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}
	/* Load in job file options */
	(void)stress_setting_get("job", &job_filename);
	if (stress_job_parse_file(argc, argv, job_filename) < 0) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	if (stress_fs_temp_path_check() < 0) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	if (stress_madvise_opts() < 0) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	stress_ksm_merge();

	stress_oom_avoid_bytes_check();

	if (stress_setting_get("seed", &opt_seed))
		g_opt_flags |= OPT_FLAGS_SEED;

	/* Set random seed */
	stress_reseed();

	stress_stressor_option("all", OPT_FLAGS_ALL, &opt_parallel);
	stress_stressor_option("permute", OPT_FLAGS_PERMUTE, &opt_permute);
	stress_stressor_option("random", OPT_FLAGS_RANDOM, NULL);
	stress_stressor_option("sequential", OPT_FLAGS_SEQUENTIAL, &opt_sequential);

	if (stress_exercises_get("exercise-syscall", STRESS_EX_TYPE_SYSCALL, &ret) < 0)
		goto exit_stressors_free;
	if (stress_exercises_get("exercise-library", STRESS_EX_TYPE_LIBRARY, &ret) < 0)
		goto exit_stressors_free;
	if (stress_exercises_get("exercise-feature", STRESS_EX_TYPE_FEATURE, &ret) < 0)
		goto exit_stressors_free;

	if (stress_class_get(&opt_class, &ret) < 0)
		goto exit_stressors_free;

	if (stress_setting_get("raplstat", &discarded))
		g_opt_flags |= OPT_FLAGS_RAPL_REQUIRED;
	if (stress_setting_get("thermalstat", &discarded))
		g_opt_flags |= OPT_FLAGS_TZ_INFO;

	if (stress_setting_get("ionice-class", &optstr))
		ionice_class = stress_io_priority_ionice_class_get(optstr);
	(void)stress_setting_get("ionice-level", &ionice_level);
	if (stress_io_priority_set(ionice_class, ionice_level) < 0) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}
	if (stress_setting_get("sched", &optstr) &&
	    (stress_sched_parse(optstr) < 0)) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}
	if (stress_setting_get("taskset", &optstr) &&
	    (stress_affinity_cpu_set(optstr) < 0)) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}
	if (stress_setting_get("resctrl", &optstr) &&
	    (stress_resctrl_parse(optstr) < 0)) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}
	(void)stress_setting_get("pause", &opt_pause);
	(void)stress_setting_get("timeout", &g_opt_timeout);
	(void)stress_setting_get("no-madvise", &no_madvise);
	if (no_madvise)
		g_opt_flags &= ~OPT_FLAGS_MMAP_MADVISE;
	(void)stress_setting_get("quiet", &quiet);
	if (quiet)
		g_pr_log_flags &= ~(PR_LOG_FLAGS_ALL);
	/* --mbind */
	if (stress_set_mbind() < 0) {
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	/* Sanity check minimize/maximize options */
	if ((g_opt_flags & OPT_FLAGS_MINMAX_MASK) == OPT_FLAGS_MINMAX_MASK) {
		(void)fprintf(stderr, "maximize and minimize cannot "
			"be used together\n");
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	/* Sanity check seq/all settings */
	if (stress_bitops_popcount64(g_opt_flags & (OPT_FLAGS_RANDOM | OPT_FLAGS_SEQUENTIAL | OPT_FLAGS_ALL | OPT_FLAGS_PERMUTE)) > 1) {
		(void)fprintf(stderr, "cannot invoke --random, --sequential, --all or --permute "
			"options together\n");
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}
	if (opt_class &&
	    !(g_opt_flags & (OPT_FLAGS_SEQUENTIAL | OPT_FLAGS_ALL | OPT_FLAGS_PERMUTE))) {
		(void)fprintf(stderr, "class option is only used with "
			"--sequential, --all or --permute options\n");
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	/* Sanity check mutually exclusive random seed flags */
	if ((g_opt_flags & (OPT_FLAGS_NO_RAND_SEED | OPT_FLAGS_SEED)) ==
	    (OPT_FLAGS_NO_RAND_SEED | OPT_FLAGS_SEED)) {
		(void)fprintf(stderr, "cannot invoke mutually exclusive "
			"--seed and --no-rand-seed options together\n");
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	/* Sanity check --with option */
	if ((g_opt_flags & OPT_FLAGS_WITH) &&
	    ((g_opt_flags & (OPT_FLAGS_SEQUENTIAL | OPT_FLAGS_ALL | OPT_FLAGS_PERMUTE)) == 0)) {
		(void)fprintf(stderr, "the --with option also requires the --seq, --all or --permute options\n");
		ret = EXIT_FAILURE;
		goto exit_stressors_free;
	}

	stress_shared_mmap();

	/* Allocate CPU C-states */
	stress_cpuidle_init();

	/* Setup logging */
	if (stress_setting_get("log-file", &log_filename))
		pr_openlog(log_filename);
	shim_openlog("stress-ng", 0, LOG_USER);

	/* Log stressor run/system/configuration info */
	stress_args_log(argc, argv);
	stress_system_info_log();
	stress_system_memory_info_log();
	stress_runinfo();
	stress_buildinfo();
	stress_cpuidle_log_info();
	pr_dbg("%" PRIu32 " processor%s online, %" PRIu32
		" processor%s configured\n",
		cpus_online, cpus_online == 1 ? "" : "s",
		cpus_configured, cpus_configured == 1 ? "" : "s");

	/* For random mode the stressors must be available */
	if (g_opt_flags & OPT_FLAGS_RANDOM)
		stress_stressors_random_enable();
	/* These options enable all the stressors */
	if (g_opt_flags & OPT_FLAGS_SEQUENTIAL)
		stress_stressors_enable(opt_sequential);
	if (g_opt_flags & OPT_FLAGS_ALL)
		stress_stressors_enable(opt_parallel);
	if (g_opt_flags & OPT_FLAGS_PERMUTE)
		stress_stressors_enable(opt_permute);

	/*
	 *  Allocate shared memory for checksums and stats,
	 *  these dependent on the number of stressor instances
	 *  so need to be allocated here and not earlier.
	 */
	stress_shared_mmap_misc();

	/* Discard stressors that we can't run */
	stress_unsupported_exclude(&unsupported);
	stress_pathological_exclude();

	/* Throw away excluded stressors */
	if (stress_exclude() < 0) {
		ret = EXIT_FAILURE;
		goto exit_shared_unmap;
	}

	/* Set timer slack */
	stress_timer_slack_set(true);

	stress_ftrace_start();
#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	if (g_opt_flags & OPT_FLAGS_PERF_STATS)
		stress_perf_init();
#endif

	/* Setup running environment */
	stress_process_dumpable(false);
	stress_set_oom_adjustment(NULL, false);

	(void)stress_setting_get("yaml", &yaml_filename);

	stress_executable_mlock();

	/* Enable signal handlers */
	for (i = 0; i < SIZEOF_ARRAY(stress_signal_map); i++) {
		if (UNLIKELY(stress_signal_handler("stress-ng",
				stress_signal_map[i].signum,
				stress_signal_map[i].handler, NULL) < 0)) {
			ret = EXIT_FAILURE;
			goto exit_shared_unmap;
		}
	}

	/* Setup stressor info */
	if (g_opt_flags & OPT_FLAGS_SEQUENTIAL) {
		stress_sequential_setup();
	} else if (g_opt_flags & OPT_FLAGS_PERMUTE) {
		stress_sequential_setup();
	} else {
		stress_parallel_setup();
	}
	/*
	 *  Seq/parallel modes may have added in
	 *  excluded stressors, so exclude check again
	 */
	stress_unsupported_exclude(&unsupported);
	stress_pathological_exclude();

	stress_max_processes_limit_set();

	/* Sanity check if we have any stressors to run */
	if (!stress_stressor_list.head) {
		pr_err("no stress workers invoked%s%s\n",
			unsupported ? " (one or more were unsupported)" : "",
			opt_exercise_used ?  ", --exercise options require --seq N, --all N or --permute N" : "");
		/*
		 *  If some stressors were given but marked as
		 *  unsupported then this is not an error.
		 */
		ret = unsupported ? EXIT_SUCCESS : EXIT_FAILURE;
		stress_setting_show();
		goto exit_shared_unmap;
	}

	if (UNLIKELY(stress_lock_mem_map() < 0)) {
		pr_err("failed to create lock memory\n");
		ret = EXIT_FAILURE;
		goto exit_shared_unmap;
	}

	if (UNLIKELY(stress_shared_heap_init(stressor_stats_size()) == NULL)) {
		pr_err("failed to create shared heap\n");
		ret = EXIT_FAILURE;
		goto exit_lock_mem_unmap;
	}

	/* Now initialize pr_* lock mechanism */
	if (UNLIKELY(stress_global_lock_create() < 0)) {
		ret = EXIT_FAILURE;
		goto exit_lock_destroy;
	}

	/* Assign stressors with shared stats memory */
	if (UNLIKELY(stress_stats_buffers_setup() < 0)) {
		pr_err("failed to create shared statistics arrays\n");
		ret = EXIT_FAILURE;
		goto exit_lock_destroy;
	}

	/* Allocate shared cache memory */
	g_shared->mem_cache.size = 0;
	(void)stress_setting_get("cache-size", &g_shared->mem_cache.size);
	/* round down to 64 byte boundary */
	g_shared->mem_cache.size &= ~(uint64_t)63;
	g_shared->mem_cache.level = DEFAULT_CACHE_LEVEL;
	(void)stress_setting_get("cache-level", &g_shared->mem_cache.level);
	g_shared->mem_cache.ways = 0;
	(void)stress_setting_get("cache-ways", &g_shared->mem_cache.ways);
	if (UNLIKELY(stress_shared_cache_alloc("shared cache allocate") < 0)) {
		ret = EXIT_FAILURE;
		goto exit_shared_unmap;
	}

	/* Show the stressors we're going to run */
	if (stress_stressors_show() < 0) {
		ret = EXIT_FAILURE;
		goto exit_shared_unmap;
	}

#if defined(STRESS_THERMAL_ZONES)
	/* Setup thermal zone data */
	if (g_opt_flags & OPT_FLAGS_TZ_INFO)
		stress_tz_init(&g_shared->tz_info);
#endif

#if defined(STRESS_RAPL)
	/* Get x86 RAPL domains */
	if (g_opt_flags & OPT_FLAGS_RAPL_REQUIRED)
		stress_rapl_domains_get(&g_shared->rapl_domains);
#endif

	stress_kernel_debug_clear_warn_once();
	stress_drop_caches();
	stress_stressors_init();

	/* Start thrasher process if required */
	if (g_opt_flags & OPT_FLAGS_THRASH)
		stress_thrash_start();

	/* Start --vmstat, --iostat, --thermalstat, --raplstat */
	stress_vmstat_start();

	/* Start S.M.A.R.T. stats */
	stress_smart_start();

	/* Start klog monitoring process */
	stress_klog_start();

	/* Sanity check clock source */
	stress_clocksource_check();

	/* Sanity check run time environment */
	stress_config_check();

	/* Initialized resource control */
	stress_resctrl_init();

	/* Allocate hash table for stats -> stressor mapping */
	if (UNLIKELY(stress_stats_hash_table_alloc() < 0)) {
		ret = EXIT_FAILURE;
		goto exit_resctrl;
	}

	stress_setting_dbg("global");

	/* And run stressors! */
	if (g_opt_flags & OPT_FLAGS_SEQUENTIAL) {
		stress_sequential_run(ticks_per_sec, &duration, &success,
			&resource_success, &metrics_success);
	} else if (g_opt_flags & OPT_FLAGS_PERMUTE) {
		stress_permute_run(ticks_per_sec, &duration, &success,
			&resource_success, &metrics_success);
	} else {
		stress_parallel_run(ticks_per_sec, stress_stressor_list.n_instances,
			&duration, &success, &resource_success, &metrics_success);
	}

	/* Free hash table */
	stress_stats_hash_table_free();

	/* Sanity check changes in clock source */
	stress_clocksource_check();

	/* Stop alarms */
	(void)alarm(0);

	/* Stop thrasher process */
	if (g_opt_flags & OPT_FLAGS_THRASH)
		stress_thrash_stop();

	yaml = stress_yaml_open(yaml_filename);

	/* Show what's been exercised */
	if (g_opt_flags & OPT_FLAGS_EXERCISED)
		stress_exercise_dump(yaml);

	/* Dump metrics */
	if (g_opt_flags & OPT_FLAGS_METRICS)
		stress_metrics_dump(yaml);

	if (g_opt_flags & OPT_FLAGS_IOS)
		stress_ios_dump(yaml);

	/* Dump problematic interrupt counter info */
	if (g_opt_flags & OPT_FLAGS_INTERRUPTS)
		stress_interrupts_dump(yaml, stress_stressor_list.head);

#if defined(STRESS_PERF_STATS) &&	\
    defined(HAVE_LINUX_PERF_EVENT_H)
	/* Dump perf statistics */
	if (g_opt_flags & OPT_FLAGS_PERF_STATS)
		stress_perf_stat_dump(yaml, stress_stressor_list.head, duration);
#endif

#if defined(STRESS_THERMAL_ZONES)
	/* Dump thermal zone measurements */
	if (g_opt_flags & OPT_FLAGS_THERMAL_ZONES)
		stress_tz_dump(yaml, stress_stressor_list.head);
	/* Free thermal zones */
	if (g_opt_flags & OPT_FLAGS_TZ_INFO)
		stress_tz_free(&g_shared->tz_info);
#endif
	/* Dump CPU idle info */
	if (g_opt_flags & OPT_FLAGS_C_STATES)
		stress_cpuidle_dump(yaml, stress_stressor_list.head);

#if defined(STRESS_RAPL)
	/* Dump RAPL power domain stats */
	if (g_opt_flags & OPT_FLAGS_RAPL)
		stress_rapl_dump(yaml, stress_stressor_list.head, g_shared->rapl_domains);
	/* Free RAPL domains */
	if (g_opt_flags & OPT_FLAGS_RAPL_REQUIRED)
		stress_rapl_domains_free(g_shared->rapl_domains);
#endif
	/* Dump run times */
	stress_times_dump(yaml, ticks_per_sec, duration);

	/* Log exit status */
	stress_exit_status_summary();

	pr_inf("%s run completed in %s\n",
		success ? "successful" : "unsuccessful",
		stress_time_duration_to_str(duration, true, false));

exit_resctrl:
	/* Clean up resctrl */
	stress_resctrl_deinit();

	/* Stop kernel log process */
	stress_klog_stop(&success);

	/* Stop and log S.M.A.R.T. stats deltas */
	stress_smart_stop();

	/* Stop --vmstat, --iostat, --thermalstat, --raplstat */
	stress_vmstat_stop();

	/* Stop and free ftrace */
	stress_ftrace_stop();
	stress_ftrace_free();

	/* Show various settings */
	stress_setting_show();

	/* Free up global locks */
	stress_global_lock_destroy();

	/* Free shared heap */
	stress_shared_heap_free();

	/* Call per-stressor deinit functions */
	stress_stressors_deinit();

	/* Free stressor resources */
	stress_stressor_list_free();

	/* Free CPU C-States */
	stress_cpuidle_free();

	/* Free shared cache */
	stress_shared_cache_free();

	/* Unmap shared memory */
	stress_shared_unmap();

	/* Free option settings */
	stress_setting_free();

	/* Free lock mappings */
	stress_lock_mem_unmap();

	/* Close logs */
	shim_closelog();
	pr_closelog();
	stress_yaml_close(yaml);

	/* Return exit status */
	if (!success)
		exit(EXIT_NOT_SUCCESS);
	if (!resource_success)
		exit(EXIT_NO_RESOURCE);
	if (!metrics_success)
		exit(EXIT_METRICS_UNTRUSTWORTHY);
	exit(ret);

	/* Error cleanup paths */
exit_lock_destroy:
	stress_global_lock_destroy();

exit_lock_mem_unmap:
	stress_lock_mem_unmap();

exit_shared_unmap:
	stress_shared_unmap();

	shim_closelog();
	pr_closelog();

exit_stressors_free:
	stress_stressor_list_free();

exit_settings_free:
	stress_setting_free();

exit_ret:
	exit(ret);
}
