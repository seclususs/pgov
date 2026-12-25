// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#include "pgov/sched.h"
#include "pgov/compiler.h"
#include "pgov/log.h"
#include "pgov/node.h"
#include "pgov/parser.h"
#include "pgov/state.h"
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

static const char *const CAND_LAT[] = {
	"/proc/sys/kernel/sched_latency_ns",
	"/sys/kernel/debug/sched/latency_ns",
	NULL,
};

static const char *const CAND_GRAN[] = {
	"/proc/sys/kernel/sched_min_granularity_ns",
	"/sys/kernel/debug/sched/min_granularity_ns",
	NULL,
};

static const char *const CAND_WAKE[] = {
	"/proc/sys/kernel/sched_wakeup_granularity_ns",
	"/sys/kernel/debug/sched/wakeup_granularity_ns",
	NULL,
};

static const char *const CAND_MIG[] = {
	"/proc/sys/kernel/sched_migration_cost_ns",
	"/sys/kernel/debug/sched/migration_cost_ns",
	NULL,
};

static const char *const CAND_WALT[] = {
	"/proc/sys/kernel/sched_walt_init_task_load_pct",
	"/proc/sys/kernel/sched_init_task_load",
	NULL,
};

static const char *const CAND_UCL_MIN[] = {
	"/proc/sys/kernel/sched_uclamp_util_min",
	"/proc/sys/kernel/sched_util_clamp_min",
	NULL,
};

static const char *const CAND_UCL_MAX[] = {
	"/proc/sys/kernel/sched_uclamp_util_max",
	"/proc/sys/kernel/sched_util_clamp_max",
	NULL,
};

#define MAX_NODE 7

struct restore_entry {
	int fd;
	uint64_t base;
};

static struct restore_entry restore_table[MAX_NODE];
static size_t restore_count;

int sched_init(struct context *ctx)
{
	int count = 0;

	count += node_cache_init(&ctx->sched_lat, CAND_LAT);
	count += node_cache_init(&ctx->sched_gran, CAND_GRAN);
	count += node_cache_init(&ctx->sched_wake, CAND_WAKE);
	count += node_cache_init(&ctx->sched_mig, CAND_MIG);
	count += node_cache_init(&ctx->sched_walt, CAND_WALT);
	count += node_cache_init(&ctx->sched_uclmin, CAND_UCL_MIN);
	count += node_cache_init(&ctx->sched_uclmax, CAND_UCL_MAX);

	return count;
}

void sched_snapshot(const struct context *ctx)
{
	const struct node_cache *const nodes[MAX_NODE] = {
		&ctx->sched_lat,    &ctx->sched_gran, &ctx->sched_wake,
		&ctx->sched_mig,    &ctx->sched_walt, &ctx->sched_uclmin,
		&ctx->sched_uclmax,
	};

	size_t i;

	restore_count = 0;

	for (i = 0; i < MAX_NODE; i++) {
		if (!nodes[i]->active || !nodes[i]->has_base)
			continue;

		restore_table[restore_count].fd = nodes[i]->fd;
		restore_table[restore_count].base = nodes[i]->base;
		restore_count++;
	}
}

void sched_restore(void)
{
	char buf[32];
	uint32_t pending = 0;
	size_t i;
	size_t len;
	ssize_t res;

	for (i = 0; i < restore_count; i++) {
		len = parse_fmt_u64(restore_table[i].base, buf);
		res = pwrite(restore_table[i].fd, buf, len, 0);
		if (res < 0)
			pending |= (1U << i);
	}

	for (i = 0; i < restore_count && pending != 0; i++) {
		if ((pending & (1U << i)) == 0)
			continue;

		len = parse_fmt_u64(restore_table[i].base, buf);
		res = pwrite(restore_table[i].fd, buf, len, 0);
		UNUSED(res);
	}
}

static void restore_nodes(struct context *ctx)
{
	node_restore(&ctx->sched_lat);
	node_restore(&ctx->sched_gran);
	node_restore(&ctx->sched_wake);
	node_restore(&ctx->sched_mig);
	node_restore(&ctx->sched_walt);

	if (ctx->sched_uclmax.active && ctx->sched_uclmax.has_base &&
	    ctx->sched_uclmin.active && ctx->sched_uclmin.has_base &&
	    (ctx->sched_uclmin.last == UINT64_MAX ||
	     ctx->sched_uclmax.base >= ctx->sched_uclmin.last)) {
		node_restore(&ctx->sched_uclmax);
		node_restore(&ctx->sched_uclmin);
	} else {
		node_restore(&ctx->sched_uclmin);
		node_restore(&ctx->sched_uclmax);
	}

	restore_count = 0;
	LOGD("sched: restored tunables");
}

void sched_cleanup(struct context *ctx)
{
	restore_nodes(ctx);
	node_cache_cleanup(&ctx->sched_lat);
	node_cache_cleanup(&ctx->sched_gran);
	node_cache_cleanup(&ctx->sched_wake);
	node_cache_cleanup(&ctx->sched_mig);
	node_cache_cleanup(&ctx->sched_walt);
	node_cache_cleanup(&ctx->sched_uclmin);
	node_cache_cleanup(&ctx->sched_uclmax);
}

PURE bool sched_transient(const struct sched_state *state,
			  const struct sched_param *param)
{
	bool diff;
	bool rate;

	if (UNLIKELY(!state || !param))
		return false;

	rate = math_abs_q16(state->rate) > param->trans_rate;
	diff = math_abs_q16(state->psi_val - state->psi_ref) >
	       param->trans_diff;

	return (rate || diff) != 0;
}

void sched_update_integral(struct sched_state *RESTRICT state, q16_t bat_level,
			   q16_t dt_real, q16_t *RESTRICT integral,
			   q16_t *RESTRICT integral_dt)
{
	q16_t curve;
	q16_t delta;
	q16_t diff;
	q16_t level;
	q16_t norm;
	q16_t rate = 0;
	q16_t sq;
	q16_t target;
	q16_t tau;

	if (UNLIKELY(!state || !integral || !integral_dt))
		return;

	level = math_clamp(bat_level, 0, INT_TO_Q16(100));
	delta = INT_TO_Q16(100) - level;
	norm = math_div_q16(delta, INT_TO_Q16(100));
	sq = math_mul_q16(norm, norm);
	curve = math_mul_q16(sq, norm);
	target = math_mul_q16(FLOAT_TO_Q16(97.0F), curve);

	if (UNLIKELY(state->first_run)) {
		state->prev_integral = target;
		state->first_run = false;
		*integral = target;
		*integral_dt = 0;
		return;
	}

	if (LIKELY(dt_real > 0)) {
		diff = target - state->prev_integral;
		tau = INT_TO_Q16(5);
		rate = math_div_q16(diff, tau);

		if (LIKELY(dt_real < tau))
			target = state->prev_integral +
				 math_mul_q16(rate, dt_real);
	}

	state->prev_integral = target;
	*integral = target;
	*integral_dt = rate;
}

static inline q32_t calculate_loss(q16_t integral, q16_t psi_val, q16_t k_final)
{
	q32_t limit;
	q32_t loss;
	q32_t resp;

	loss = math_mul_q32(Q16_TO_Q32(integral), Q16_TO_Q32(psi_val));
	resp = math_mul_q32(Q16_TO_Q32(k_final), Q16_TO_Q32(INT_TO_Q16(100)));
	limit = math_mul_q32(resp, Q16_TO_Q32(FLOAT_TO_Q16(1.5F)));

	return (loss > limit) ? limit : loss;
}

static inline q16_t calculate_damping(q16_t k_final, q16_t velocity,
				      q16_t integral_dt, q16_t psi_val,
				      q16_t therm_scale,
				      const struct sched_efficiency *efficiency)
{
	q16_t c_base;
	q16_t c_crit;
	q16_t c_max;
	q32_t c_req;
	q16_t c_stab;
	q16_t c_therm;
	q16_t clamped;
	q32_t den;
	q32_t num;
	q32_t rate;
	q16_t root;
	q32_t v;
	q32_t v_sq;
	q32_t x;
	q32_t x_sq;

	c_crit = math_mul_q16(INT_TO_Q16(2), math_sqrt_q16(k_final));
	c_base = math_mul_q16(c_crit, efficiency->stab_ratio);
	v = Q16_TO_Q32(velocity);
	v_sq = math_mul_q32(v, v) + Q16_TO_Q32(FLOAT_TO_Q16(0.001F));

	rate = Q16_TO_Q32(math_mul_q16(Q16_HALF, math_abs_q16(integral_dt)));
	x = Q16_TO_Q32(psi_val);
	x_sq = math_mul_q32(x, x);
	num = math_mul_q32(rate, x_sq);

	den = v_sq >> Q16_SHIFT;
	c_req = (den > 0) ? num / den : 0;
	c_max = math_mul_q16(c_base, INT_TO_Q16(4));

	clamped = math_clamp_q32(c_req, 0, c_max);

	c_stab = math_mul_q16(clamped, FLOAT_TO_Q16(3.1F));

	root = math_sqrt_q16(therm_scale);
	c_therm = (root > 0) ? math_div_q16(c_base, root) : c_base;

	return (c_therm > c_stab) ? c_therm : c_stab;
}

static inline q16_t scale_q16(q16_t base, q16_t factor, q16_t scale)
{
	return math_mul_q16(math_mul_q16(base, factor), scale);
}

void sched_update_efficiency(struct sched_efficiency *efficiency,
			     q16_t bat_level, q16_t therm_scale, q16_t avg10,
			     q16_t avg300, const struct load_profile *profile)
{
	q16_t a10;
	q16_t a300;
	q16_t factor;
	q16_t health;
	q16_t level;
	q16_t mid;
	q16_t sustain;

	if (UNLIKELY(!efficiency || !profile))
		return;

	level = math_clamp(bat_level, INT_TO_Q16(1), INT_TO_Q16(100));
	factor = math_div_q16(level, INT_TO_Q16(100));
	health = math_mul_q16(factor, therm_scale);

	efficiency->resp_gain =
		scale_q16(FLOAT_TO_Q16(31.0F), health, profile->resp_scale);

	efficiency->surge_gain =
		scale_q16(FLOAT_TO_Q16(0.095F), health, profile->surge_scale);

	efficiency->trend_amp =
		scale_q16(FLOAT_TO_Q16(0.115F), health, profile->trend_scale);

	efficiency->lookahead = scale_q16(FLOAT_TO_Q16(0.17F), therm_scale,
					  profile->lookahead_scale);

	efficiency->decay = scale_q16(FLOAT_TO_Q16(0.019F), therm_scale,
				      profile->decay_scale);

	a10 = math_clamp(avg10, 0, INT_TO_Q16(100));
	a300 = math_clamp(avg300, 0, INT_TO_Q16(100));
	sustain = math_mul_q16(a10, FLOAT_TO_Q16(0.35F)) +
		  math_mul_q16(a300, FLOAT_TO_Q16(0.65F));

	mid = FLOAT_TO_Q16(6.8F) + math_mul_q16(FLOAT_TO_Q16(0.5F), sustain) +
	      profile->mid_bias;

	efficiency->sigmoid_mid =
		math_clamp(mid, FLOAT_TO_Q16(2.0F), FLOAT_TO_Q16(80.0F));

	efficiency->uclamp_mid = efficiency->sigmoid_mid + FLOAT_TO_Q16(2.7F);

	efficiency->nis_thresh = profile->nis_thresh;
	efficiency->stab_ratio = profile->stab_ratio;
	efficiency->gain_alpha = profile->gain_alpha;
}

static inline bool idle_demand(const struct sched_state *state,
			       const struct sched_demand *demand)
{
	return (demand->target_psi < INT_TO_Q16(1) &&
		math_abs_q16(demand->velocity) < FLOAT_TO_Q16(0.01F) &&
		state->psi_val < INT_TO_Q16(1) &&
		math_abs_q16(state->rate) < FLOAT_TO_Q16(0.01F)) != 0;
}

static inline void integrate_demand(struct sched_state *state, q32_t f_net,
				    q16_t c, q16_t dt)
{
	q16_t den;

	if (f_net > Q16_TO_Q32(INT_TO_Q16(32000)))
		f_net = Q16_TO_Q32(INT_TO_Q16(32000));
	else if (f_net < Q16_TO_Q32(INT_TO_Q16(-32000)))
		f_net = Q16_TO_Q32(INT_TO_Q16(-32000));

	den = Q16_ONE + math_mul_q16(c, dt);
	state->rate = math_div_q16(
		state->rate + math_mul_q16(Q32_TO_Q16(f_net), dt), den);

	state->psi_val += math_mul_q16(state->rate, dt);

	if (UNLIKELY(state->psi_val < 0)) {
		state->psi_val = 0;
		state->rate = 0;
	} else if (UNLIKELY(state->psi_val > INT_TO_Q16(500))) {
		state->psi_val = INT_TO_Q16(500);
		state->rate = 0;
	}
}

q16_t sched_load_demand(struct sched_state *state,
			const struct sched_demand *demand,
			const struct sched_param *param)
{
	q16_t c;
	q16_t disp;
	const struct sched_efficiency *eff;
	q32_t f_loss;
	q32_t f_spring;
	q16_t fall;
	q16_t k_dyn;
	q16_t k_final;
	q16_t pred;
	q16_t th;
	q16_t trend;
	q16_t v;

	if (UNLIKELY(!state || !demand || !param))
		return 0;

	eff = &state->efficiency;

	if (UNLIKELY(idle_demand(state, demand))) {
		state->psi_val = 0;
		state->rate = 0;
		return 0;
	}

	if (UNLIKELY(demand->struct_break &&
		     demand->target_psi > state->psi_val)) {
		state->psi_val = demand->target_psi;
		state->rate = 0;
	}

	v = demand->velocity;
	if (math_abs_q16(v) > param->surge_thresh)
		state->rate += math_mul_q16(v, eff->surge_gain);

	pred = demand->target_psi + math_mul_q16(v, eff->lookahead);
	trend = math_mul_q16(eff->gain_alpha, demand->trend_factor);
	k_dyn = math_mul_q16(eff->resp_gain, Q16_ONE + trend);
	th = math_clamp(demand->therm_scale, FLOAT_TO_Q16(0.1F), Q16_ONE);

	k_final = math_mul_q16(k_dyn, math_mul_q16(th, th));
	disp = pred - state->psi_val;

	if (disp < 0) {
		fall = math_clamp(demand->fall_scale, FLOAT_TO_Q16(0.1F),
				  Q16_ONE);

		k_final = math_mul_q16(k_final, fall);
	}

	f_spring = math_mul_q32(Q16_TO_Q32(k_final), Q16_TO_Q32(disp));

	f_loss = calculate_loss(demand->integral, state->psi_val, k_final);
	c = calculate_damping(k_final, v, demand->integral_dt, state->psi_val,
			      th, eff);

	integrate_demand(state, f_spring - f_loss, c, demand->dt_safe);
	return state->psi_val;
}

CONST q16_t sched_trend_gain(q16_t velocity)
{
	if (velocity > 0)
		return math_algebraic_sigmoid(velocity);

	return 0;
}

PURE q16_t sched_effective_pressure(q16_t demand, q16_t trend_factor,
				    const struct sched_efficiency *efficiency)
{
	q16_t scale;

	if (UNLIKELY(!efficiency))
		return demand;

	scale = Q16_ONE + math_mul_q16(trend_factor, efficiency->trend_amp);

	return math_mul_q16(demand, scale);
}

static inline q16_t damp_scale(q16_t base, q16_t stall, q16_t weight)
{
	q16_t s;

	s = math_clamp(stall, 0, Q16_ONE);
	if (s <= 0)
		return base;

	return math_mul_q16(base, Q16_ONE - math_mul_q16(weight, s));
}

PURE q16_t sched_thermal_latency(q16_t therm_scale, q16_t stall_pen,
				 const struct load_profile *profile,
				 const struct sched_limit *limit)
{
	q16_t bias;
	q16_t lat_scale;
	q16_t range;
	q16_t ratio;

	if (UNLIKELY(!limit))
		return 0;

	lat_scale = damp_scale(therm_scale, stall_pen, FLOAT_TO_Q16(0.35F));
	ratio = math_clamp(Q16_ONE - lat_scale, 0, Q16_ONE);

	if (profile) {
		bias = math_clamp(profile->lat_bias, 0, Q16_ONE);
		if (bias > ratio)
			ratio = bias;
	}

	range = limit->max_lat - limit->min_lat;

	return limit->min_lat + math_mul_q16(range, ratio);
}

PURE q16_t sched_latency(q16_t pressure, q16_t demand, q16_t therm_lat,
			 const struct sched_param *param,
			 const struct sched_efficiency *efficiency,
			 const struct sched_limit *limit)
{
	q16_t final;
	q16_t inv;
	q16_t load;
	q16_t nom;
	q16_t norm;
	q16_t range;
	q16_t sig;
	q16_t target;

	if (UNLIKELY(!param || !efficiency || !limit))
		return 0;

	sig = math_sigmoid(pressure, param->sigmoid_k, efficiency->sigmoid_mid);
	inv = Q16_ONE - sig;
	range = limit->max_lat - limit->min_lat;
	nom = limit->min_lat + math_mul_q16(range, inv);
	norm = math_clamp(math_div_q16(demand, INT_TO_Q16(100)), 0, Q16_ONE);

	load = limit->max_lat - math_mul_q16(norm, range);
	target = (nom < load) ? nom : load;
	final = (target > therm_lat) ? target : therm_lat;

	return math_clamp(final, limit->min_lat, limit->max_lat);
}

PURE q16_t sched_granularity(q16_t latency, const struct sched_param *param,
			     const struct sched_limit *limit)
{
	q16_t scaled;
	q16_t target;

	if (UNLIKELY(!param || !limit))
		return latency;

	scaled = math_mul_q16(latency, param->lat_gran_rat);
	target = math_clamp(scaled, limit->min_gran, limit->max_gran);

	return (target < latency) ? target : latency;
}

PURE q16_t sched_wakeup(q16_t pressure,
			const struct sched_efficiency *efficiency,
			const struct sched_limit *limit)
{
	q16_t decay;
	q16_t range;
	q16_t target;

	if (UNLIKELY(!efficiency || !limit))
		return 0;

	decay = math_decay(pressure, efficiency->decay);
	range = limit->max_wake - limit->min_wake;
	target = limit->min_wake + math_mul_q16(range, decay);

	return math_clamp(target, limit->min_wake, limit->max_wake);
}

PURE q16_t sched_migration(q16_t velocity, q16_t pressure, q16_t stall_pen,
			   const struct load_profile *profile,
			   const struct sched_limit *limit)
{
	q16_t base;
	q16_t bias;
	q16_t curve;
	q16_t inv;
	q16_t norm;
	q16_t range;
	q16_t ratio;
	q16_t stall;
	q16_t target;
	q16_t v;
	q16_t weight;

	if (UNLIKELY(!limit))
		return 0;

	norm = math_clamp(math_div_q16(pressure, INT_TO_Q16(100)), 0, Q16_ONE);
	inv = Q16_ONE - norm;
	curve = math_mul_q16(inv, inv);
	range = limit->max_mig - limit->min_mig;
	base = limit->min_mig + math_mul_q16(range, curve);

	v = math_abs_q16(velocity);
	ratio = math_clamp(math_div_q16(v, INT_TO_Q16(25)), 0, Q16_ONE);
	target = math_mul_q16(base, Q16_ONE - math_mul_q16(ratio, Q16_HALF));

	stall = math_clamp(stall_pen, 0, Q16_ONE);
	weight = math_mul_q16(stall, FLOAT_TO_Q16(0.50F));
	bias = profile ? math_clamp(profile->mig_bias, 0, Q16_ONE) : 0;

	if (bias > weight)
		weight = bias;

	if (weight > 0)
		target = math_lerp(target, limit->max_mig, weight);

	return math_clamp(target, limit->min_mig, limit->max_mig);
}

PURE q16_t sched_walt(q16_t pressure, const struct load_profile *profile,
		      const struct sched_limit *limit)
{
	q16_t curve;
	q16_t norm;
	q16_t range;
	q16_t scale;
	q16_t target;

	if (UNLIKELY(!limit))
		return 0;

	norm = math_clamp(math_div_q16(pressure, INT_TO_Q16(100)), 0, Q16_ONE);
	curve = math_mul_q16(norm, norm);
	range = limit->max_walt - limit->min_walt;
	if (profile) {
		scale = math_clamp(profile->walt_scale, 0, Q16_ONE);
		range = math_mul_q16(range, scale);
	}

	target = limit->min_walt + math_mul_q16(range, curve);

	return math_clamp(target, limit->min_walt, limit->max_walt);
}

PURE q16_t sched_uclamp_min(q16_t pressure, q16_t therm_scale, q16_t stall_pen,
			    const struct sched_param *param,
			    const struct sched_efficiency *efficiency,
			    const struct load_profile *profile,
			    const struct sched_limit *limit)
{
	q16_t range;
	q16_t rem;
	q16_t scale;
	q16_t scaled;
	q16_t sig;
	q16_t sig0;
	q16_t target;
	q16_t ucl_scale;

	if (UNLIKELY(!param || !efficiency || !limit))
		return 0;

	if (pressure <= 0)
		return limit->min_ucl;

	ucl_scale = damp_scale(therm_scale, stall_pen, FLOAT_TO_Q16(0.60F));
	if (profile) {
		scale = math_clamp(profile->ucl_scale, 0, Q16_ONE);
		ucl_scale = math_mul_q16(ucl_scale, scale);
	}

	sig0 = math_sigmoid(0, param->uclamp_k, efficiency->uclamp_mid);
	sig = math_sigmoid(pressure, param->uclamp_k, efficiency->uclamp_mid);
	if (sig <= sig0)
		return limit->min_ucl;

	rem = Q16_ONE - sig0;
	if (UNLIKELY(rem <= 0))
		return limit->min_ucl;

	sig = math_clamp(math_div_q16(sig - sig0, rem), 0, Q16_ONE);
	range = limit->max_ucl - limit->min_ucl;
	target = limit->min_ucl + math_mul_q16(range, sig);
	scaled = math_mul_q16(target, ucl_scale);

	return math_clamp(scaled, limit->min_ucl, limit->max_ucl);
}

PURE q16_t sched_uclamp_max(q16_t therm_scale, q16_t bat_level,
			    const struct sched_limit *limit)
{
	q16_t ceiling;
	q16_t clamped;
	q16_t factor;
	q16_t health = Q16_ONE;
	q16_t level;
	q16_t norm;
	q16_t range;
	q16_t target;

	if (UNLIKELY(!limit))
		return INT_TO_Q16(SCHED_UCLAMP_CEIL);

	level = math_clamp(bat_level, 0, INT_TO_Q16(100));

	if (therm_scale < FLOAT_TO_Q16(0.80F)) {
		clamped = math_clamp(therm_scale, FLOAT_TO_Q16(0.10F),
				     FLOAT_TO_Q16(0.80F));

		norm = math_div_q16(clamped - FLOAT_TO_Q16(0.10F),
				    FLOAT_TO_Q16(0.70F));

		health = math_mul_q16(health, norm);
	}

	if (level < INT_TO_Q16(15)) {
		factor = math_div_q16(level, INT_TO_Q16(15));
		health = math_mul_q16(health, factor);
	}

	if (health >= Q16_ONE)
		return INT_TO_Q16(SCHED_UCLAMP_CEIL);

	ceiling = INT_TO_Q16(SCHED_UCLAMP_CEIL);
	range = ceiling - limit->ucl_max;
	target = limit->ucl_max + math_mul_q16(range, health);

	return math_clamp(target, limit->ucl_max, ceiling);
}
