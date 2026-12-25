// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#ifndef PGOV_LOAD_H
#define PGOV_LOAD_H

#include "pgov/compiler.h"
#include "pgov/math.h"
#include <stdbool.h>
#include <stdint.h>

enum load_pattern {
	LOAD_IDLE = 0,
	LOAD_BURST,
	LOAD_SUSTAINED,
	LOAD_CONSTRAINED,
};

enum load_style {
	STYLE_QUIET = 0,
	STYLE_RESPONSIVE,
	STYLE_THROUGHPUT,
	STYLE_PROTECTIVE,
	STYLE_COUNT,
};

struct load_param {
	q16_t burst_nis;
	q16_t burst_vel;
	q16_t burst_psi;
	q16_t burst_rat;
	q16_t sustain_a10;
	q16_t sustain_a60;
	q16_t idle_psi;
	q16_t idle_a10;
	q16_t idle_vel;
	q16_t const_stall;
	q16_t const_therm;
	q16_t const_freq;
	q16_t dwell_burst;
	q16_t dwell_sustain;
	q16_t dwell_idle;
	q16_t dwell_const;
};

struct load_profile {
	q16_t resp_scale;
	q16_t surge_scale;
	q16_t trend_scale;
	q16_t lookahead_scale;
	q16_t decay_scale;
	q16_t fall_scale;
	q16_t mid_bias;
	q16_t stab_ratio;
	q16_t gain_alpha;
	q16_t nis_thresh;
	q16_t lat_bias;
	q16_t mig_bias;
	q16_t ucl_scale;
	q16_t walt_scale;
	uint32_t poll_min;
	uint32_t poll_step;
	bool poll_relax;
	bool poll_fast;
	bool struct_break;
};

struct load_input {
	q16_t stall_rate;
	q16_t velocity;
	q16_t nis;
	q16_t avg10;
	q16_t avg60;
	q16_t therm_scale;
	q16_t freq_cap;
	q16_t stall_pen;
	q16_t dt_real;
};

struct load_state {
	enum load_pattern pattern;
	enum load_pattern cand;
	enum load_style style;
	q16_t hold_sec;
	q16_t cand_sec;
	uint8_t warmup;
	uint8_t const_mask;
};

void load_init(struct load_state *state);

void load_reset(struct load_state *state);

/* Seed burst pattern and responsive style for initial warmup ticks */
void load_seed(struct load_state *state);

/*
 * Classify current workload pattern with hysteresis and asymmetric dwell time,
 * then select the corresponding response style
 *
 * Returns true when state->style changed
 */
bool load_update(struct load_state *RESTRICT state,
		 const struct load_input *RESTRICT input,
		 const struct load_param *RESTRICT param);

/* Return profile for style, or STYLE_QUIET if out of range */
PURE const struct load_profile *load_get_profile(enum load_style style);

#endif // PGOV_LOAD_H
