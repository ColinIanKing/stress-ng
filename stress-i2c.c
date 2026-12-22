/*
 * Copyright (C) 2026      Colin Ian King.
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
#include "core-filesystem.h"
#include "core-sort.h"

#include <sys/ioctl.h>
#if defined(HAVE_LINUX_I2C_DEV_H)
#include <linux/i2c-dev.h>
#endif
#if defined(HAVE_LINUX_I2C_H)
#include <linux/i2c.h>
#endif

#define TARGETS_SIZE		0x70		/* 0x08 .. 0x77 */
#define TARGETS_BITMAP_SIZE	(TARGETS_SIZE / sizeof(uint8_t))

static const stress_help_t help[] = {
	{ NULL,	"i2c N",	"start N workers exercising i2c devices" },
	{ NULL, "i2c-focused",	"focus only on targets that are probled successfully" },
	{ NULL,	"i2c-ops N",	"stop after N i2c bogo operations" },
	{ NULL,	NULL,		 NULL }
};

static const stress_opt_t opts[] = {
	{ OPT_i2c_focused, "i2c-focused", TYPE_ID_BOOL, 0, 1, NULL },
	END_OPT,
};

#if defined(HAVE_LINUX_I2C_DEV_H) &&	\
    defined(HAVE_LINUX_I2C_H) &&	\
    defined(I2C_SMBUS) &&		\
    defined(I2C_SLAVE) &&		\
    defined(I2C_FUNCS) &&		\
    defined(I2C_SMBUS_READ) &&		\
    defined(I2C_SMBUS_WRITE) &&		\
    defined(I2C_SMBUS_BYTE) &&		\
    defined(I2C_SMBUS_QUICK)

typedef struct {
	uint8_t	target;
	uint8_t probed:1;
	uint8_t probed_found:1;
} stress_i2c_target_t;

typedef struct {
	char *dev_name;			/* device name */
	char *dev_path;			/* device full path */
	char *sys_class_name;		/* sysfs class path name */
	uint64_t target_total;		/* total target probe attempts */
	double duration;		/* total target probe duration, secs */
	stress_i2c_target_t targets[TARGETS_SIZE];
	uint8_t probed:1;		/* 1 = probed */
	uint8_t cannot_access:1;	/* 1 = EACCES on device open */
	uint8_t cannot_open:1;		/* 1 = device open failed */
	uint8_t cannot_probe:1;		/* 1 = cannot probe targe */
} stress_i2c_dev_t;

/*
 *  stress_i2c_devs_get()
 *  	find all i2c devices, return number found
 */
static inline ALWAYS_INLINE size_t stress_i2c_devs_get(stress_i2c_dev_t **devs)
{
	DIR *dir;
	const struct dirent *de;
	size_t n = 0;
	size_t n_devs = 0;

	dir = opendir("/dev");
	if (!dir)
		return 0;

	while ((de = readdir(dir)) != NULL) {
		if (strncmp(de->d_name, "i2c-", 4) == 0) {
			int num;

			errno = 0;
			if ((sscanf(de->d_name + 4, "%d", &num) == 1) && (errno == 0))
				n++;
		}
	}

	if (UNLIKELY(n < 1)) {
		(void)closedir(dir);
		return 0;
	}

	*devs = calloc(n, sizeof(stress_i2c_dev_t));
	if (!*devs) {
		(void)closedir(dir);
		return 0;
	}

	rewinddir(dir);

	while (((de = readdir(dir)) != NULL) && (n_devs < n)) {
		if (strncmp(de->d_name, "i2c-", 4) == 0) {
			int num;
			stress_i2c_dev_t *dev = &(*devs)[n_devs];

			errno = 0;
			if ((sscanf(de->d_name + 4, "%d", &num) == 1) && (errno == 0))  {
				char path[PATH_MAX];
				size_t i;

				dev->dev_name = strdup(de->d_name);
				if (!dev->dev_name)
					break;

				(void)snprintf(path, sizeof(path), "/dev/%s", de->d_name);
				dev->dev_path = strdup(path);
				if (!dev->dev_path) {
					free(dev->dev_name);
					break;
				}

				(void)snprintf(path, sizeof(path), "/sys/class/i2c-dev/%s/name", de->d_name);
				dev->sys_class_name = strdup(path);
				if (!dev->sys_class_name) {
					free(dev->dev_path);
					free(dev->dev_name);
					break;
				}
				dev->target_total= 0ULL;
				dev->probed = 0;
				dev->cannot_open = 0;
				dev->cannot_probe = 0;
				(void)shim_memset(&dev->targets, 0, sizeof(dev->targets));
				/* targets from 0x0x8 to 0x77 inclusive */
				for (i = 0; i < SIZEOF_ARRAY(dev->targets); i++)  {
					dev->targets[i].target = i + 0x08;
					dev->targets[i].probed = 0;
					dev->targets[i].probed_found = 0;
				}
				n_devs++;
			}
		}
	}
	(void)closedir(dir);

	/* highely unlikely */
	if (UNLIKELY(n_devs < 1)) {
		free(*devs);
		return 0;
	}
	return n_devs;
}

/*
 *  stress_i2c_devs_shuffle()
 *  	shuffle i2c devices to mix up ordering
 */
static inline ALWAYS_INLINE STRESS_SHUFFLE(stress_i2c_devs_shuffle, stress_i2c_dev_t)

/*
 *  stress_i2c_targetss_shuffle()
 *  	shuffle i2c devices to mix up ordering
 */
static inline ALWAYS_INLINE STRESS_SHUFFLE(stress_i2c_targets_shuffle, stress_i2c_target_t)

/*
 *  stress_i2c_devs_free()
 *	free i2c device information
 */
static inline void ALWAYS_INLINE stress_i2c_devs_free(stress_i2c_dev_t **devs, const size_t n_devs)
{
	size_t i;

	for (i = 0; i < n_devs; i++) {
		stress_i2c_dev_t *dev = &(*devs)[i];

		free(dev->sys_class_name);
		free(dev->dev_path);
		free(dev->dev_name);
	}
	free(*devs);
	*devs = NULL;
}

/*
 *  stress_i2c_smbus_ioctl()
 *	issue an i2c smbus command
 */
static inline int ALWAYS_INLINE stress_i2c_smbus_ioctl(
	const int fd,
	const char read_write,
	const uint8_t command,
	union i2c_smbus_data *data,
	const int data_size)
{
        struct i2c_smbus_ioctl_data args;

        args.read_write = read_write;
        args.command = command;
        args.data = data;
        args.size = data_size;

        return ioctl(fd, I2C_SMBUS, &args);
}

/*
 *  stress_i2c_target_read()
 *	issue an i2c SMB read command
 */
static inline ALWAYS_INLINE int stress_i2c_target_read(
	const int fd,
	const uint8_t target)
{
	union i2c_smbus_data data;
	int ret;

	errno = 0;
	if (ioctl(fd, I2C_SLAVE, (int)target) < 0)
		return -1;
	ret = stress_i2c_smbus_ioctl(fd, I2C_SMBUS_READ, 0, &data, I2C_SMBUS_BYTE);
	if (ret < 0)
		return -1;
	return 0;
}

/*
 *  stress_i2c_target_quick()
 *	issue an i2c SMB quick write command
 */
static inline ALWAYS_INLINE int stress_i2c_target_quick(
	const int fd,
	const uint8_t target)
{
	int ret;

	errno = 0;
	if (ioctl(fd, I2C_SLAVE, target) < 0)
		return -1;
	ret = stress_i2c_smbus_ioctl(fd, I2C_SMBUS_WRITE, 0, NULL, I2C_SMBUS_QUICK);
	if (ret < 0)
		return -1;
	return 0;
}

/*
 *  stress_i2c_dev_target_probe()
 *	probe i2c device for target devices
 */
static inline ALWAYS_INLINE void stress_i2c_dev_target_probe(
	stress_args_t *args,
	stress_i2c_dev_t *dev,
	const unsigned long funcs,
	const int fd,
	const bool i2c_focused)
{
	size_t i;

	for (i = 0; i < TARGETS_SIZE; i++) {
		double t;
		const uint8_t target = dev->targets[i].target;
		int ret;

		if (!stress_continue(args))
			break;

		/*
		 *  focused mode, only probe targets that have been successfully
		 *  probed in the past
		 */
		if (i2c_focused && dev->targets[i].probed && !dev->targets[i].probed_found)
			continue;

		t = stress_time_now();
		if ((target >= 0x30 && target <= 0x37) ||
                    (target >= 0x50 && target <= 0x5F)) {
			if (funcs & I2C_FUNC_SMBUS_READ_BYTE) {
				ret = stress_i2c_target_read(fd, target);
				if (ret == 0)
					dev->targets[i].probed_found = 1;
				stress_bogo_inc(args);
			}
		} else {
			if (funcs & I2C_FUNC_SMBUS_QUICK) {
				ret = stress_i2c_target_quick(fd, target);
				if (ret == 0)
					dev->targets[i].probed_found = 1;
				stress_bogo_inc(args);
			}
		}
		dev->targets[i].probed = 1;
		dev->duration += stress_time_now() - t;
		dev->target_total++;
	}
}

/*
 *  stress_i2c_dev_exercise()
 *	exercise an i2c device
 */
static inline ALWAYS_INLINE int stress_i2c_dev_exercise(
	stress_args_t *args,
	stress_i2c_dev_t *dev,
	const bool i2c_focused)
{
	char buf[128];
	int fd;
	int ret;
	unsigned long funcs;

	/* read /sys/class/i2c-dev/$DEV/name */
	VOID_RET(ssize_t, stress_fs_file_read(dev->sys_class_name, buf, sizeof(buf)));

	fd = open(dev->dev_path, O_RDONLY);
	if (fd < 0) {
		if (errno == EACCES)
			dev->cannot_access = 1;
		else
			dev->cannot_open = 1;
		return -1;
	}

	ret = ioctl(fd, I2C_FUNCS, &funcs);
	if (ret < 0) {
		(void)close(fd);
		dev->cannot_probe = 1;
		return 0;
	}

	if ((funcs & (I2C_FUNC_SMBUS_QUICK | I2C_FUNC_SMBUS_READ_BYTE)) == 0) {
		(void)close(fd);
		dev->cannot_probe = 1;
		return 0;
	}

	/* randomly shuffle target device numbers */
	stress_i2c_targets_shuffle(dev->targets, SIZEOF_ARRAY(dev->targets));
	stress_i2c_dev_target_probe(args, dev, funcs, fd, i2c_focused);

	dev->probed = 1;
	(void)close(fd);

	return 0;
}

/*
 *  stress_i2c
 *	stress Linux i2c devices
 */
static int stress_i2c(stress_args_t *args)
{
	int rc = EXIT_SUCCESS;
	stress_i2c_dev_t *devs = NULL;
	size_t n_devs;
	size_t i;
	uint64_t total = 0ULL;
	size_t n_devs_probed = 0;
	double duration = 0.0;
	double initial_duration = -1.0;
	double t_start;
	double metric;
	bool i2c_focused = false;

	(void)stress_setting_get("i2c-focused", &i2c_focused);

	n_devs = stress_i2c_devs_get(&devs);
	if (n_devs < 1) {
		pr_inf_skip("%s: unable to discover i2c devices, skipping stressor\n",
			args->name);
		return EXIT_NO_RESOURCE;
	}

	stress_proc_state_set(args->name, STRESS_STATE_SYNC_WAIT);
	stress_sync_start_wait(args);
	stress_proc_state_set(args->name, STRESS_STATE_RUN);

	t_start = stress_time_now();
	do {
		size_t cannot_access = 0;
		size_t cannot_open = 0;
		size_t cannot_probe = 0;

		/* randomly shuffle device order */
		stress_i2c_devs_shuffle(devs, n_devs);

		/* work through devices */
		for (i = 0; stress_continue(args) && (i < n_devs); i++) {
			stress_i2c_dev_t *dev = &devs[i];

			stress_i2c_dev_exercise(args, dev, i2c_focused);
			cannot_open += dev->cannot_open;
			cannot_probe += dev->cannot_probe;
			cannot_access += dev->cannot_access;
		}
		if (cannot_access == n_devs) {
			pr_inf_skip("%s: cannot open any i2c devices (possibly no root permission), skipping stressor\n", args->name);
			rc = EXIT_NO_RESOURCE;
			break;
		}
		if (cannot_open == n_devs) {
			pr_inf_skip("%s: cannot open any i2c devices, skipping stressor\n", args->name);
			rc = EXIT_NO_RESOURCE;
			break;
		}
		if (cannot_probe == n_devs) {
			pr_inf_skip("%s: cannot probe any i2c device targets (possibly no root permission), skipping stressor\n", args->name);
			rc = EXIT_NO_RESOURCE;
			break;
		}

		/* find time to complete initial probe of all i2c devices */
		if (stress_continue(args) && (initial_duration < 0.0))
			initial_duration = stress_time_now() - t_start;
	} while (stress_continue(args));

	stress_proc_state_set(args->name, STRESS_STATE_DEINIT);

	for (i = 0; i < n_devs; i++) {
		const stress_i2c_dev_t *dev = &devs[i];

		total += dev->target_total;
		duration += dev->duration;
		n_devs_probed += dev->probed;
	}

	stress_i2c_devs_free(&devs, n_devs);

	stress_metrics_set(args, "i2c devices probed", (double)n_devs_probed, STRESS_METRIC_MAXIMUM);
	if (initial_duration > 0.0) {
		char buf[80];

		(void)snprintf(buf, sizeof(buf), "secs for probe of %zu i2 devices (%zu targets)",
				n_devs, n_devs * TARGETS_SIZE);
		stress_metrics_set(args, buf, initial_duration, STRESS_METRIC_MAXIMUM);
	}
	metric = (duration > 0.0) ? (double)total / duration : 0.0;
	stress_metrics_set(args, "i2c device targets probed per sec", metric, STRESS_METRIC_HARMONIC_MEAN);


	return rc;
}

static const stress_exercises_t exercises[] = {
	STRESS_EX_SYSCALL("close"),
	STRESS_EX_SYSCALL("ioctl"),
	STRESS_EX_SYSCALL("open"),

	STRESS_EX_END,
};

const stressor_info_t stress_i2c_info = {
	.stressor = stress_i2c,
	.classifier = CLASS_OS,
	.verify = VERIFY_NONE,
	.help = help,
	.opts = opts,
	.exercises = exercises,
};

#else

const stressor_info_t stress_i2c_info = {
	.stressor = stress_unimplemented,
	.classifier = CLASS_OS,
	.verify = VERIFY_NONE,
	.help = help,
	.opts = opts,
	.unimplemented_reason = "built without linux/i2c.h or linux/i2c-dev.h",
};

#endif
