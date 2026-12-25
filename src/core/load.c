// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#include "pgov/load.h"
#include "pgov/param.h"

#define DT_MAX_SEC 5
#define HOLD_MAX_SEC 60
#define WARMUP_TICKS 2
#define CONST_STALL (1U << 0)
#define CONST_THERM (1U << 1)
#define CONST_FREQ (1U << 2)

static inline q16_t add_clamp(q16_t cur, q16_t dt, q16_t cap)
{
	q32_t sum;

	sum = (q32_t)cur + (q32_t)dt;
	return math_clamp_q32(sum, 0, cap);
}

static inline bool check_constrained(struct load_state *state,
				     const struct load_input *input,
				     const struct load_param *param)
{
	q16_t exit_freq;
	q16_t exit_stall;
	q16_t exit_therm;
	uint8_t mask = state->const_mask;

	exit_stall = math_mul_q16(param->const_stall, Q16_HALF);
	exit_therm = param->const_therm + FLOAT_TO_Q16(0.13F);
	exit_freq = param->const_freq + FLOAT_TO_Q16(0.07F);

	if (input->stall_pen >= param->const_stall)
		mask |= CONST_STALL;
	else if (input->stall_pen <= exit_stall)
		mask &= (uint8_t)~CONST_STALL;

	if (input->therm_scale <= param->const_therm)
		mask |= CONST_THERM;
	else if (input->therm_scale >= exit_therm)
		mask &= (uint8_t)~CONST_THERM;

	if (input->freq_cap <= param->const_freq)
		mask |= CONST_FREQ;
	else if (input->freq_cap >= exit_freq)
		mask &= (uint8_t)~CONST_FREQ;

	state->const_mask = mask;
	return mask != 0;
}

static inline bool check_burst(enum load_pattern cur,
			       const struct load_input *input,
			       const struct load_param *param)
{
	q16_t a10;
	q16_t a60;
	q16_t ratio_lim;
	q16_t stall;
	bool ratio;
	bool shock;
	bool surge;

	a10 = math_clamp(input->avg10, 0, INT_TO_Q16(100));
	a60 = math_clamp(input->avg60, 0, INT_TO_Q16(100));
	stall = math_clamp(input->stall_rate, 0, INT_TO_Q16(500));

	if (cur == LOAD_SUSTAINED && a60 >= param->sustain_a60)
		return false;

	shock = (input->nis > param->burst_nis && input->velocity > Q16_ONE &&
		 stall > a60 + INT_TO_Q16(4)) != 0;

	surge = (input->velocity > param->burst_vel &&
		 stall > param->burst_psi) != 0;

	ratio_lim = math_mul_q16(a60, param->burst_rat) + INT_TO_Q16(3);
	ratio = (a10 > param->burst_psi && a10 > ratio_lim) != 0;

	return (shock || surge || ratio) != 0;
}

static inline bool check_sustained(enum load_pattern cur,
				   const struct load_input *input,
				   const struct load_param *param)
{
	q16_t a10;
	q16_t a60;
	q16_t exit_a10;
	q16_t exit_a60;

	a10 = math_clamp(input->avg10, 0, INT_TO_Q16(100));
	a60 = math_clamp(input->avg60, 0, INT_TO_Q16(100));

	if (cur == LOAD_SUSTAINED) {
		exit_a10 =
			math_mul_q16(param->sustain_a10, FLOAT_TO_Q16(0.625F));
		exit_a60 =
			math_mul_q16(param->sustain_a60, FLOAT_TO_Q16(0.667F));

		return (a10 >= exit_a10 && a60 >= exit_a60) != 0;
	}

	return (a10 >= param->sustain_a10 && a60 >= param->sustain_a60) != 0;
}

static inline bool check_idle(const struct load_input *input,
			      const struct load_param *param)
{
	return (input->stall_rate < param->idle_psi &&
		input->avg10 < param->idle_a10 &&
		math_abs_q16(input->velocity) < param->idle_vel) != 0;
}

static inline enum load_pattern classify(struct load_state *state,
					 const struct load_input *input,
					 const struct load_param *param)
{
	enum load_pattern cur = state->pattern;

	if (check_constrained(state, input, param))
		return LOAD_CONSTRAINED;

	if (check_burst(cur, input, param))
		return LOAD_BURST;

	if (check_sustained(cur, input, param))
		return LOAD_SUSTAINED;

	if (check_idle(input, param))
		return LOAD_IDLE;

	if (cur == LOAD_CONSTRAINED)
		return LOAD_IDLE;

	if (cur == LOAD_BURST && input->stall_rate < param->burst_psi &&
	    input->velocity <= param->idle_vel)
		return LOAD_IDLE;

	if (cur == LOAD_SUSTAINED && input->stall_rate < param->idle_psi &&
	    input->velocity <= param->idle_vel)
		return LOAD_IDLE;

	return cur;
}

static inline enum load_style select_style(enum load_pattern pattern)
{
	switch (pattern) {
	case LOAD_IDLE:
		return STYLE_QUIET;

	case LOAD_BURST:
		return STYLE_RESPONSIVE;

	case LOAD_SUSTAINED:
		return STYLE_THROUGHPUT;

	case LOAD_CONSTRAINED:
		return STYLE_PROTECTIVE;
	}

	return STYLE_QUIET;
}

static inline bool dwell_ready(const struct load_state *state,
			       enum load_pattern next,
			       const struct load_param *param)
{
	if (next == LOAD_CONSTRAINED)
		return true;

	if (state->pattern == LOAD_CONSTRAINED)
		return (state->hold_sec >= param->dwell_const &&
			state->cand_sec >= FLOAT_TO_Q16(1.5F)) != 0;

	if (next == LOAD_BURST)
		return true;

	if (state->pattern == LOAD_BURST &&
	    state->hold_sec < param->dwell_burst)
		return false;

	if (next == LOAD_SUSTAINED)
		return state->cand_sec >= param->dwell_sustain;

	if (next == LOAD_IDLE)
		return state->cand_sec >= param->dwell_idle;

	return false;
}

void load_init(struct load_state *state)
{
	if (UNLIKELY(!state))
		return;

	load_reset(state);
}

void load_reset(struct load_state *state)
{
	if (UNLIKELY(!state))
		return;

	state->pattern = LOAD_IDLE;
	state->cand = LOAD_IDLE;
	state->style = STYLE_QUIET;
	state->hold_sec = 0;
	state->cand_sec = 0;
	state->warmup = 0;
	state->const_mask = 0;
}

void load_seed(struct load_state *state)
{
	if (UNLIKELY(!state))
		return;

	state->pattern = LOAD_BURST;
	state->cand = LOAD_BURST;
	state->style = STYLE_RESPONSIVE;
	state->hold_sec = 0;
	state->cand_sec = 0;
	state->warmup = WARMUP_TICKS;
	state->const_mask = 0;
}

bool load_update(struct load_state *RESTRICT state,
		 const struct load_input *RESTRICT input,
		 const struct load_param *RESTRICT param)
{
	enum load_pattern next;
	enum load_style prev_style;
	q16_t dt;

	if (UNLIKELY(!state || !input || !param))
		return false;

	dt = math_clamp(input->dt_real, 0, INT_TO_Q16(DT_MAX_SEC));
	state->hold_sec =
		add_clamp(state->hold_sec, dt, INT_TO_Q16(HOLD_MAX_SEC));

	next = classify(state, input, param);

	if (UNLIKELY(state->warmup > 0)) {
		state->warmup--;
		if (next != LOAD_CONSTRAINED)
			return false;

		state->warmup = 0;
	}

	if (next == state->pattern) {
		state->cand = next;
		state->cand_sec = 0;
		return false;
	}

	if (next != state->cand) {
		state->cand = next;
		state->cand_sec = dt;
	} else {
		state->cand_sec = add_clamp(state->cand_sec, dt,
					    INT_TO_Q16(HOLD_MAX_SEC));
	}

	if (!dwell_ready(state, next, param))
		return false;

	prev_style = state->style;
	state->pattern = next;
	state->cand = next;
	state->style = select_style(next);
	state->hold_sec = 0;
	state->cand_sec = 0;

	return state->style != prev_style;
}

PURE const struct load_profile *load_get_profile(enum load_style style)
{
	if (UNLIKELY((unsigned int)style >= (unsigned int)STYLE_COUNT))
		return &profile_load[STYLE_QUIET];

	return &profile_load[style];
}
