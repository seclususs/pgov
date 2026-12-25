// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#ifndef PGOV_TIME_H
#define PGOV_TIME_H

#include "pgov/compiler.h"
#include "pgov/math.h"
#include <stdint.h>
#include <time.h>

static ALWAYS_INLINE q16_t time_dt_sec(const struct timespec *prev,
				       const struct timespec *now)
{
	int64_t nsec;
	int64_t sec;
	q16_t nsec_q16;

	if (UNLIKELY(!prev || !now))
		return 0;

	sec = (int64_t)(now->tv_sec - prev->tv_sec);
	nsec = (int64_t)(now->tv_nsec - prev->tv_nsec);

	if (UNLIKELY(sec > 32000))
		sec = 32000;

	if (UNLIKELY(sec < -32000))
		sec = -32000;

	nsec_q16 = (q16_t)((nsec * Q16_ONE) / 1000000000LL);
	return (q16_t)(sec * Q16_ONE) + nsec_q16;
}

static ALWAYS_INLINE uint64_t time_mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000ULL) +
	       ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static ALWAYS_INLINE CONST int64_t time_q16_ms(q16_t dt)
{
	return (((q32_t)dt) * 1000) >> Q16_SHIFT;
}

#endif // PGOV_TIME_H
