// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#define _GNU_SOURCE
#include "pgov/daemon.h"
#include "pgov/epoll.h"
#include "pgov/gov.h"
#include "pgov/load.h"
#include "pgov/lockfile.h"
#include "pgov/log.h"
#include "pgov/memory.h"
#include "pgov/opt.h"
#include "pgov/poll.h"
#include "pgov/prop.h"
#include "pgov/psi.h"
#include "pgov/sched.h"
#include "pgov/sensor.h"
#include "pgov/signal.h"
#include "pgov/state.h"
#include "pgov/task.h"
#include "pgov/thermal.h"
#include "pgov/tune.h"
#include <errno.h> // IWYU pragma: keep
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define RT_PRIORITY 50
#define STACK_SIZE (512UL * 1024UL)
#define TIMER_SLACK_NS (50UL * 1000UL * 1000UL)
#define IOPRIO_CLASS 2
#define IOPRIO_DATA 0

#ifdef NDK_BUILD
#define PATH_LOCK "/data/local/tmp/pgovd.lock"
#define PATH_LOG "/data/adb/modules/pgovd/pgovd.log"
#else
#define PATH_LOCK "/data/vendor/pgovd/pgovd.lock"
#define PATH_LOG "/data/vendor/pgovd/pgovd.log"
#endif

static struct context dctx;

static const char *const CAND_BAT_TEMP[] = {
	"/sys/class/power_supply/battery/temp",
	"/sys/class/power_supply/bms/temp",
	NULL,
};

static const char *const CAND_BAT_CAP[] = {
	"/sys/class/power_supply/battery/capacity",
	"/sys/class/power_supply/bms/capacity",
	NULL,
};

static const char *const CAND_BAT_STAT[] = {
	"/sys/class/power_supply/battery/status",
	"/sys/class/power_supply/bms/status",
	NULL,
};

static void init_log(struct context *ctx)
{
	int fd;

	if (ctx->lfd == STDERR_FILENO) {
		fd = fcntl(ctx->lfd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
		if (fd < 0)
			return;

		close(ctx->lfd);
		ctx->lfd = fd;
	}

	fd = open(PATH_LOG, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
	if (fd >= 0 && fd != STDERR_FILENO) {
		dup2(fd, STDERR_FILENO);
		close(fd);
	}
}

static void init_env(struct context *ctx)
{
	init_log(ctx);
	signal_catch_crash(sched_restore);
	task_protect_oom();
	memory_lock();
	task_set_max_fd();
	task_set_stack_limit(STACK_SIZE);
	task_set_core_affinity();
	task_set_rt_priority(RT_PRIORITY);
	task_set_timer_slack(TIMER_SLACK_NS);
	task_set_uclamp(TASK_UCLAMP_MAX);
	task_set_io_priority(IOPRIO_CLASS, IOPRIO_DATA);
}

static inline void init_defaults(struct context *ctx)
{
	size_t i;

	memset(ctx, 0, sizeof(*ctx));

	ctx->next_wake = POLL_MIN_MS;
	ctx->display_state = DISP_UNKNOWN;
	ctx->therm_scale = Q16_ONE;
	ctx->freq_cap = Q16_ONE;
	load_init(&ctx->load_state);
	ctx->sched_state.first_run = true;
	ctx->efd = -1;
	ctx->sfd = -1;
	ctx->tfd = -1;
	ctx->lfd = -1;
	ctx->psi_state.fd = -1;
	ctx->psi_mem.fd = -1;
	ctx->psi_io.fd = -1;
	ctx->cpu_temp.fd = -1;
	ctx->bat_temp.fd = -1;
	ctx->battery.fd = -1;
	ctx->battery.stat_fd = -1;

	for (i = 0; i < SENSOR_POLICY_MAX; i++)
		ctx->freq.fd[i] = -1;

	for (i = 0; i < SENSOR_BACKLIGHT_MAX; i++)
		ctx->backlight.fd[i] = -1;

	ctx->sched_lat.fd = -1;
	ctx->sched_gran.fd = -1;
	ctx->sched_wake.fd = -1;
	ctx->sched_mig.fd = -1;
	ctx->sched_walt.fd = -1;
	ctx->sched_uclmin.fd = -1;
	ctx->sched_uclmax.fd = -1;
	ctx->remap_pending = true;
}

static int init_sensors(struct context *ctx)
{
	char backlight_paths[SENSOR_BACKLIGHT_MAX][SENSOR_PATH_LEN];
	int count;
	int i;

	ctx->sfd = signal_init();
	if (ctx->sfd < 0)
		return ctx->sfd;

	if (!ctx->dormant) {
		sensor_init_cpu_temp(&ctx->cpu_temp, NULL);
		sensor_init_battery_temp(&ctx->bat_temp, CAND_BAT_TEMP);
		sensor_init_battery(&ctx->battery, CAND_BAT_CAP);
		sensor_init_battery_stat(&ctx->battery, CAND_BAT_STAT);
		sensor_init_freq(&ctx->freq);

		ctx->tfd = psi_open(PSI_CPU, PSI_THRESHOLD, PSI_WINDOW);
		if (ctx->tfd < 0)
			return ctx->tfd;

		psi_init_stall(&ctx->psi_mem, PSI_MEM);
		psi_init_stall(&ctx->psi_io, PSI_IO);
		psi_init(&ctx->psi_state, PSI_CPU);
		thermal_init(&ctx->therm_state);
		poll_init(&ctx->poll_state);
	}

#ifndef NDK_BUILD
	if (ctx->dormant)
		return 0;
#endif // NDK_BUILD

	count = sensor_scan_backlight(backlight_paths, SENSOR_BACKLIGHT_MAX);
	for (i = 0; i < count; i++)
		sensor_init_backlight(&ctx->backlight, backlight_paths[i]);

	return 0;
}

static void cleanup_context(struct context *ctx)
{
	sched_cleanup(ctx);

#ifdef NDK_BUILD
	opt_exit();
#endif // NDK_BUILD

	if (ctx->tfd >= 0)
		psi_close(ctx->tfd);

	if (ctx->sfd >= 0)
		signal_close(ctx->sfd);

	lockfile_close(ctx->lfd);
	psi_cleanup(&ctx->psi_state);
	psi_cleanup_stall(&ctx->psi_mem);
	psi_cleanup_stall(&ctx->psi_io);
	sensor_close_temp(&ctx->cpu_temp);
	sensor_close_temp(&ctx->bat_temp);
	sensor_close_battery(&ctx->battery);
	sensor_close_freq(&ctx->freq);
	sensor_close_backlight(&ctx->backlight);
}

int daemon_init(void)
{
	int ret = 0;

	init_defaults(&dctx);

	dctx.lfd = lockfile_init(PATH_LOCK);
	if (dctx.lfd < 0)
		return dctx.lfd;

	init_env(&dctx);
	LOGI("daemon: initiating");

	if (!prop_wait_boot()) {
		ret = -ETIMEDOUT;
		goto cleanup;
	}

	if (sched_init(&dctx) == 0)
		dctx.dormant = true;

	sched_snapshot(&dctx);

	if (!dctx.dormant) {
		if (!psi_available()) {
			ret = -ENODEV;
			goto cleanup;
		}

		tune_limits();
		tune_params();
	}

	ret = init_sensors(&dctx);
	if (ret != 0)
		goto cleanup;

#ifdef NDK_BUILD
	opt_init();
#endif // NDK_BUILD

	if (!dctx.dormant) {
		clock_gettime(CLOCK_MONOTONIC, &dctx.last_bat);
		clock_gettime(CLOCK_MONOTONIC, &dctx.last_therm);
		clock_gettime(CLOCK_MONOTONIC, &dctx.last_stall);
		clock_gettime(CLOCK_MONOTONIC, &dctx.last_tick);

		sensor_read_battery_capacity(&dctx.battery, &dctx.level_bat);
		sensor_read_battery_temp(&dctx.bat_temp, &dctx.temp_bat);
		sensor_read_battery_stat(&dctx.battery, &dctx.charging);
	}

#ifdef NDK_BUILD
	clock_gettime(CLOCK_BOOTTIME, &dctx.last_sweep);
#endif // NDK_BUILD

	dctx.on_trigger = gov_run;
	dctx.on_timeout = gov_run;
	LOGI("daemon: running mode=%s", dctx.dormant ? "dormant" : "active");
	ret = epoll_run(&dctx);

	LOGI("daemon: shutdown status=%d", ret);

cleanup:
	if (ret != 0)
		LOGE("daemon: aborted status=%d", ret);

	cleanup_context(&dctx);
	return ret;
}
