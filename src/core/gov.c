// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#include "pgov/gov.h"
#include "pgov/compiler.h"
#include "pgov/epoll.h"
#include "pgov/load.h"
#include "pgov/log.h"
#include "pgov/math.h"
#include "pgov/node.h"
#include "pgov/param.h"
#include "pgov/poll.h"
#include "pgov/psi.h"
#include "pgov/sched.h"
#include "pgov/sensor.h"
#include "pgov/sweep.h"
#include "pgov/thermal.h"
#include "pgov/time.h"

#define QUANT_NS 65536ULL
#define CHECK_LAT 100
#define CHECK_GRAN 100
#define CHECK_WAKE 150
#define CHECK_MIG 50000
#define CHECK_WALT 5
#define CHECK_UCL 32
#define BAT_CHECK_SEC 5
#define THERM_CHECK_SEC 1
#define STALL_CHECK_SEC 1
#define DISP_CHECK_SEC 1
#define TEMP_FAIL_MAX 10
#define PSI_FAIL_MAX 6
#define WAKE_SEED FLOAT_TO_Q16(6.0F)

#ifdef NDK_BUILD
#define SWEEP_IVL_SEC 600
#endif

static const struct node_check check_lat = {
	NODE_CHECK_RELATIVE,
	CHECK_LAT,
};

static const struct node_check check_gran = {
	NODE_CHECK_RELATIVE,
	CHECK_GRAN,
};

static const struct node_check check_wake = {
	NODE_CHECK_RELATIVE,
	CHECK_WAKE,
};

static const struct node_check check_mig = {
	NODE_CHECK_ABSOLUTE,
	CHECK_MIG,
};

static const struct node_check check_walt = {
	NODE_CHECK_ABSOLUTE,
	CHECK_WALT,
};

static const struct node_check check_ucl = {
	NODE_CHECK_ABSOLUTE,
	CHECK_UCL,
};

static inline void relax_quantized(struct node_cache *node, q16_t val,
				   q16_t fallback)
{
	uint64_t out;

	if (!node->active)
		return;

	out = math_quantize_u64(val, fallback, QUANT_NS);
	if (node->last != out)
		node_update(node, out, true, NULL);
}

static inline void relax_sanitized(struct node_cache *node, q16_t val)
{
	uint64_t out;

	if (!node->active)
		return;

	out = math_sanitize_u64(val, (uint64_t)Q16_TO_INT(val));
	if (node->last != out)
		node_update(node, out, true, NULL);
}

static inline void relax_tunables(struct context *ctx)
{
	if (ctx->sched_uclmin.active && ctx->sched_uclmin.last != 0)
		node_update(&ctx->sched_uclmin, 0, true, NULL);

	relax_sanitized(&ctx->sched_uclmax, limit_sched.susp_ucl);

	relax_quantized(&ctx->sched_lat, limit_sched.max_lat,
			limit_sched.max_lat);
	relax_quantized(&ctx->sched_gran, limit_sched.max_gran,
			limit_sched.max_gran);
	relax_quantized(&ctx->sched_wake, limit_sched.max_wake,
			limit_sched.max_wake);
	relax_quantized(&ctx->sched_mig, limit_sched.max_mig,
			limit_sched.min_mig);

	relax_sanitized(&ctx->sched_walt, limit_sched.min_walt);
}

static inline void wake_display(struct context *ctx)
{
	if (ctx->tfd >= 0 && epoll_add_trigger(ctx) < 0) {
		psi_close(ctx->tfd);
		ctx->tfd = -1;
	}

	if (!ctx->dormant) {
		ctx->sched_state.psi_val = WAKE_SEED;
		ctx->sched_state.rate = 0;
		load_seed(&ctx->load_state);
	}
}

static inline void display_state(struct context *ctx,
				 const struct timespec *now, bool on)
{
	enum display_state prev = ctx->display_state;

	if (on && UNLIKELY(prev != DISP_ON)) {
		ctx->sched_state.first_run = true;
		kalman_reset(&ctx->psi_state.filter);
		ctx->psi_state.initial = true;
		ctx->display_state = DISP_ON;
		ctx->remap_pending = true;

		if (prev == DISP_SUSPEND) {
			wake_display(ctx);
			LOGI("gov: resumed");
		}

		return;
	}

	if (!on && (prev == DISP_ON || prev == DISP_UNKNOWN)) {
		ctx->display_state = DISP_GRACE;
		ctx->last_off = *now;
		return;
	}

	if (!on && prev == DISP_GRACE) {
		if (time_dt_sec(&ctx->last_off, now) > INT_TO_Q16(10)) {
			ctx->display_state = DISP_SUSPEND;
			epoll_rm_trigger(ctx);
			LOGI("gov: suspended");
		}
	}
}

static inline void display_suspend(struct context *ctx,
				   const struct timespec *now)
{
#ifdef NDK_BUILD
	struct timespec boot_now;
	q16_t elapsed;
#endif // NDK_BUILD

	relax_tunables(ctx);

	ctx->next_wake = 5000;
	ctx->last_tick = *now;

#ifdef NDK_BUILD
	clock_gettime(CLOCK_BOOTTIME, &boot_now);
	elapsed = time_dt_sec(&ctx->last_sweep, &boot_now);
	if (elapsed > INT_TO_Q16(SWEEP_IVL_SEC)) {
		sweep_run(ctx);
		clock_gettime(CLOCK_BOOTTIME, &ctx->last_sweep);
	}
#endif // NDK_BUILD
}

static inline bool update_display(struct context *ctx,
				  const struct timespec *now)
{
	struct timespec boot_now;
	int32_t brightness = 0;
	bool on;
	int ret;

	if (LIKELY(ctx->display_state == DISP_ON) &&
	    time_dt_sec(&ctx->last_disp, now) < INT_TO_Q16(DISP_CHECK_SEC))
		return false;

	ctx->last_disp = *now;

	ret = sensor_read_backlight(&ctx->backlight, &brightness);
	on = ((ret < 0) ? true : (brightness > 0)) != 0;

	clock_gettime(CLOCK_BOOTTIME, &boot_now);
	display_state(ctx, &boot_now, on);

	if (ctx->display_state == DISP_SUSPEND) {
		display_suspend(ctx, now);
		return true;
	}

	return false;
}

static void register_trigger(struct context *ctx)
{
	int fd;

	fd = psi_open(PSI_CPU, PSI_THRESHOLD, PSI_WINDOW);
	if (fd < 0)
		return;

	ctx->tfd = fd;
	if (epoll_add_trigger(ctx) < 0) {
		psi_close(fd);
		ctx->tfd = -1;
	}
}

static inline bool read_psi(struct context *ctx, const struct timespec *now,
			    struct psi_sample *sample)
{
	uint32_t delay;
	int ret;

	ret = psi_read_sample(&ctx->psi_state, sample, now);
	if (LIKELY(ret == 0)) {
		if (UNLIKELY(ctx->psi_fails != 0)) {
			ctx->psi_fails = 0;
			LOGI("gov: psi read recovered");
		}

		return true;
	}

	if (ctx->psi_fails < PSI_FAIL_MAX)
		ctx->psi_fails++;

	delay = 1000U << (ctx->psi_fails - 1);
	ctx->next_wake = (int)(delay > 30000U ? 30000U : delay);

	epoll_rm_trigger(ctx);

	if (ctx->tfd >= 0) {
		psi_close(ctx->tfd);
		ctx->tfd = -1;
	}

	psi_recover(&ctx->psi_state, PSI_CPU);
	load_reset(&ctx->load_state);
	register_trigger(ctx);

	return false;
}

static inline void poll_battery(struct context *ctx, const struct timespec *now)
{
	q16_t elapsed;
	bool prev;

	elapsed = time_dt_sec(&ctx->last_bat, now);
	if (elapsed < INT_TO_Q16(BAT_CHECK_SEC))
		return;

	prev = ctx->charging;
	sensor_read_battery_capacity(&ctx->battery, &ctx->level_bat);
	sensor_read_battery_temp(&ctx->bat_temp, &ctx->temp_bat);
	sensor_read_battery_stat(&ctx->battery, &ctx->charging);
	ctx->last_bat = *now;

	if (ctx->charging != prev)
		ctx->remap_pending = true;

	if (UNLIKELY(ctx->tfd < 0))
		register_trigger(ctx);
}

static inline q16_t calc_stall(q16_t mem_some, q16_t mem_full, q16_t io_some,
			       q16_t io_full)
{
	q16_t excess;
	q32_t io_p;
	q32_t mem_p;
	q32_t peak;

	mem_p = (q32_t)mem_some + ((q32_t)mem_full * 2);
	io_p = (q32_t)io_some + ((q32_t)io_full * 2);
	peak = (mem_p > io_p) ? mem_p : io_p;

	if (peak <= (q32_t)INT_TO_Q16(10))
		return 0;

	peak -= (q32_t)INT_TO_Q16(10);
	excess = math_clamp_q32(peak, 0, INT_TO_Q16(50));
	return math_clamp(math_div_q16(excess, INT_TO_Q16(50)), 0, Q16_ONE);
}

static inline void poll_stall(struct context *ctx, const struct timespec *now)
{
	q16_t elapsed;
	q16_t io_full = 0;
	q16_t io_some = 0;
	q16_t mem_full = 0;
	q16_t mem_some = 0;
	q16_t pen;

	elapsed = time_dt_sec(&ctx->last_stall, now);
	if (elapsed < INT_TO_Q16(STALL_CHECK_SEC))
		return;

	psi_read_stall(&ctx->psi_mem, &mem_some, &mem_full);
	psi_read_stall(&ctx->psi_io, &io_some, &io_full);
	pen = calc_stall(mem_some, mem_full, io_some, io_full);

	if (pen != ctx->stall_pen) {
		ctx->stall_pen = pen;
		ctx->remap_pending = true;
	}

	ctx->last_stall = *now;
}

static inline void poll_thermal(struct context *ctx, const struct timespec *now)
{
	struct timespec boot_now;
	q16_t cpu_temp = 0;
	q16_t elapsed;
	q16_t freq_cap = Q16_ONE;
	q16_t scale;
	bool hold = false;

	elapsed = time_dt_sec(&ctx->last_therm, now);
	if (elapsed < INT_TO_Q16(THERM_CHECK_SEC))
		return;

	if (LIKELY(ctx->cpu_temp.fd >= 0)) {
		if (sensor_read_cpu_temp(&ctx->cpu_temp, &cpu_temp) == 0) {
			ctx->temp_fails = 0;
		} else if (ctx->temp_fails < TEMP_FAIL_MAX) {
			ctx->temp_fails++;
			hold = true;
		}
	}

	scale = ctx->therm_scale;
	if (LIKELY(!hold)) {
		clock_gettime(CLOCK_BOOTTIME, &boot_now);
		scale = thermal_update(&ctx->therm_state, cpu_temp,
				       ctx->temp_bat, &param_thermal,
				       &boot_now);
	}

	sensor_read_freq_cap(&ctx->freq, &freq_cap);
	if (freq_cap != ctx->freq_cap) {
		ctx->freq_cap = freq_cap;
		ctx->remap_pending = true;
	}

	if (scale != ctx->therm_scale) {
		ctx->therm_scale = scale;
		ctx->remap_pending = true;
	}

	ctx->last_therm = *now;
}

static inline void calc_demand(struct context *ctx, const struct timespec *now,
			       const struct psi_sample *sample,
			       q16_t *RESTRICT therm_scale,
			       q16_t *RESTRICT demand, q16_t *RESTRICT pressure)
{
	struct load_input load_in;
	const struct load_profile *profile;
	struct sched_demand input;
	struct sched_efficiency *efficiency;
	q16_t dt_real;
	q16_t dt_safe;
	q16_t eff_bat;
	q16_t eff_therm;
	q16_t integral;
	q16_t integral_dt;
	q16_t trend_factor;
	bool struct_break;

	poll_battery(ctx, now);
	poll_thermal(ctx, now);
	poll_stall(ctx, now);

	dt_real = time_dt_sec(&ctx->last_tick, now);
	dt_safe = math_clamp(dt_real, 1, FLOAT_TO_Q16(0.1F));
	ctx->last_tick = *now;

	load_in.stall_rate = sample->some.stall_rate;
	load_in.velocity = sample->some.velocity;
	load_in.nis = sample->some.nis;
	load_in.avg10 = sample->some.avg10;
	load_in.avg60 = sample->some.avg60;
	load_in.therm_scale = ctx->therm_scale;
	load_in.freq_cap = ctx->freq_cap;
	load_in.stall_pen = ctx->stall_pen;
	load_in.dt_real = dt_real;

	if (load_update(&ctx->load_state, &load_in, &param_load))
		ctx->remap_pending = true;

	profile = load_get_profile(ctx->load_state.style);
	eff_therm = ctx->therm_scale;
	if (ctx->freq_cap < eff_therm)
		eff_therm = ctx->freq_cap;

	*therm_scale = eff_therm;
	eff_bat = ctx->charging ? INT_TO_Q16(100) : ctx->level_bat;

	efficiency = &ctx->sched_state.efficiency;
	sched_update_efficiency(efficiency, eff_bat, eff_therm,
				sample->some.avg10, sample->some.avg300,
				profile);

	sched_update_integral(&ctx->sched_state, eff_bat, dt_real, &integral,
			      &integral_dt);

	trend_factor = sched_trend_gain(sample->some.velocity);
	struct_break = (profile->struct_break &&
			sample->some.nis > efficiency->nis_thresh) != 0;

	input.target_psi = sample->some.stall_rate;
	input.velocity = sample->some.velocity;
	input.dt_safe = dt_safe;
	input.therm_scale = eff_therm;
	input.trend_factor = trend_factor;
	input.integral = integral;
	input.integral_dt = integral_dt;
	input.fall_scale = profile->fall_scale;
	input.struct_break = struct_break;

	*demand = sched_load_demand(&ctx->sched_state, &input, &param_sched);
	*pressure = sched_effective_pressure(*demand, trend_factor, efficiency);
}

static inline bool should_apply(struct context *ctx,
				const struct psi_sample *sample, q16_t pressure)
{
	const struct load_profile *profile;
	int32_t next_wake;
	int32_t trans_wake;
	bool moving;

	profile = load_get_profile(ctx->load_state.style);
	next_wake = (int32_t)poll_calc_next(&ctx->poll_state, pressure,
					    sample->some.velocity, profile);
	ctx->next_wake = next_wake;

	moving = sched_transient(&ctx->sched_state, &param_sched);
	if (!moving && !ctx->remap_pending)
		return false;

	if (moving && profile->poll_fast) {
		trans_wake = Q16_TO_INT(param_sched.trans_poll);
		if (next_wake > trans_wake)
			ctx->next_wake = trans_wake;
	}

	ctx->sched_state.psi_ref = ctx->sched_state.psi_val;
	ctx->remap_pending = false;
	return true;
}

static inline uint64_t cur_node(const struct node_cache *node,
				uint64_t fallback)
{
	if (node->last != UINT64_MAX)
		return node->last;

	return node->has_base ? node->base : fallback;
}

static inline void update_uclamp(struct context *ctx, uint64_t out_min,
				 uint64_t out_max)
{
	struct node_cache *nmin = &ctx->sched_uclmin;
	struct node_cache *nmax = &ctx->sched_uclmax;
	uint64_t cur_max;
	bool force_max;
	bool min;
	bool max;

	min = (out_min == 0 && cur_node(nmin, 0) != 0) != 0;
	max = (out_max == SCHED_UCLAMP_CEIL &&
	       cur_node(nmax, SCHED_UCLAMP_CEIL) != SCHED_UCLAMP_CEIL) != 0;

	if (!nmin->active || !nmax->active) {
		node_update(nmin, out_min, min, &check_ucl);
		node_update(nmax, out_max, max, &check_ucl);
		return;
	}

	if (out_max >= cur_node(nmin, 0)) {
		cur_max = cur_node(nmax, SCHED_UCLAMP_CEIL);
		force_max = (max || (nmax->last != UINT64_MAX &&
				     out_min > cur_max)) != 0;

		node_update(nmax, out_max, force_max, &check_ucl);
		if (out_min <= cur_node(nmax, SCHED_UCLAMP_CEIL))
			node_update(nmin, out_min, min, &check_ucl);

		return;
	}

	node_update(nmin, out_min, true, &check_ucl);
	if (cur_node(nmin, 0) <= out_max)
		node_update(nmax, out_max, max, &check_ucl);
}

struct targets {
	uint64_t lat;
	uint64_t gran;
	uint64_t wake;
	uint64_t mig;
	uint64_t walt;
	uint64_t uclmin;
	uint64_t uclmax;
};

static inline void compute_mapping(const struct context *ctx,
				   const struct psi_sample *sample,
				   q16_t therm_scale, q16_t demand,
				   q16_t pressure, struct targets *out)
{
	const uint64_t quant = QUANT_NS;
	const struct sched_efficiency *efficiency =
		&ctx->sched_state.efficiency;
	const struct load_profile *profile =
		load_get_profile(ctx->load_state.style);

	q16_t eff_bat;
	q16_t gran = 0;
	q16_t lat = 0;
	q16_t mig = 0;
	q16_t stall = ctx->stall_pen;
	q16_t therm_lat = 0;
	q16_t ucl_therm = 0;
	q16_t uclmax = 0;
	q16_t uclmin = 0;
	q16_t wake = 0;
	q16_t walt = 0;

	out->gran = 0;
	out->lat = 0;
	out->mig = 0;
	out->uclmax = SCHED_UCLAMP_CEIL;
	out->uclmin = 0;
	out->wake = 0;
	out->walt = 0;

	if (ctx->sched_lat.active || ctx->sched_gran.active) {
		therm_lat = sched_thermal_latency(therm_scale, stall, profile,
						  &limit_sched);

		lat = sched_latency(pressure, demand, therm_lat, &param_sched,
				    efficiency, &limit_sched);
	}

	if (ctx->sched_lat.active)
		out->lat = math_quantize_u64(lat, limit_sched.max_lat, quant);

	if (ctx->sched_gran.active) {
		gran = sched_granularity(lat, &param_sched, &limit_sched);
		out->gran =
			math_quantize_u64(gran, limit_sched.max_gran, quant);
	}

	if (ctx->sched_wake.active) {
		wake = sched_wakeup(pressure, efficiency, &limit_sched);
		out->wake =
			math_quantize_u64(wake, limit_sched.max_wake, quant);
	}

	if (ctx->sched_mig.active) {
		mig = sched_migration(sample->some.velocity, pressure, stall,
				      profile, &limit_sched);

		out->mig = math_quantize_u64(mig, limit_sched.min_mig, quant);
	}

	if (ctx->sched_walt.active) {
		walt = sched_walt(pressure, profile, &limit_sched);

		out->walt = math_sanitize_u64(
			walt, (uint64_t)Q16_TO_INT(limit_sched.min_walt));
	}

	if (ctx->sched_uclmax.active) {
		ucl_therm = (ctx->cpu_temp.fd >= 0 &&
			     ctx->temp_fails < TEMP_FAIL_MAX) ?
				    ctx->therm_scale :
				    therm_scale;

		eff_bat = ctx->charging ? INT_TO_Q16(100) : ctx->level_bat;
		uclmax = sched_uclamp_max(ucl_therm, eff_bat, &limit_sched);

		out->uclmax =
			math_sanitize_u64(uclmax, (uint64_t)SCHED_UCLAMP_CEIL);
	}

	if (ctx->sched_uclmin.active) {
		uclmin = sched_uclamp_min(pressure, therm_scale, stall,
					  &param_sched, efficiency, profile,
					  &limit_sched);

		out->uclmin = math_sanitize_u64(
			uclmin, (uint64_t)Q16_TO_INT(limit_sched.min_ucl));

		if (ctx->sched_uclmax.active && out->uclmin > out->uclmax)
			out->uclmin = out->uclmax;
	}
}

static inline void write_mapping(struct context *ctx, const struct targets *out)
{
	node_update(&ctx->sched_lat, out->lat, false, &check_lat);
	node_update(&ctx->sched_gran, out->gran, false, &check_gran);
	node_update(&ctx->sched_wake, out->wake, false, &check_wake);
	node_update(&ctx->sched_mig, out->mig, false, &check_mig);
	node_update(&ctx->sched_walt, out->walt, false, &check_walt);

	update_uclamp(ctx, out->uclmin, out->uclmax);
}

static inline void apply_mapping(struct context *ctx,
				 const struct psi_sample *sample,
				 q16_t therm_scale, q16_t demand,
				 q16_t pressure)
{
	struct targets targets;

	compute_mapping(ctx, sample, therm_scale, demand, pressure, &targets);
	write_mapping(ctx, &targets);
}

static inline void active_tick(struct context *ctx, const struct timespec *now)
{
	struct psi_sample sample;
	q16_t demand;
	q16_t pressure;
	q16_t therm_scale;

	if (update_display(ctx, now))
		return;

	if (!read_psi(ctx, now, &sample))
		return;

	calc_demand(ctx, now, &sample, &therm_scale, &demand, &pressure);
	if (should_apply(ctx, &sample, pressure))
		apply_mapping(ctx, &sample, therm_scale, demand, pressure);
}

static void dormant_tick(struct context *ctx)
{
#ifdef NDK_BUILD
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	if (!update_display(ctx, &now))
		ctx->next_wake = POLL_MAX_MS;
#else
	ctx->next_wake = -1;
#endif // NDK_BUILD
}

void gov_run(struct context *ctx)
{
	struct timespec end;
	struct timespec now;
	q16_t dt;
	int ms;

	if (UNLIKELY(!ctx))
		return;

	if (UNLIKELY(ctx->dormant)) {
		dormant_tick(ctx);
		return;
	}

	clock_gettime(CLOCK_MONOTONIC, &now);
	active_tick(ctx, &now);
	clock_gettime(CLOCK_MONOTONIC, &end);

	dt = time_dt_sec(&now, &end);
	ms = (int)time_q16_ms(dt);
	if (ctx->next_wake > ms)
		ctx->next_wake -= ms;
	else
		ctx->next_wake = 1;
}
