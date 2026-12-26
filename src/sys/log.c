// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#include "pgov/log.h"
#include "pgov/compiler.h"
#include "pgov/time.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BURST_LIMIT 128U
#define REFILL_MS 10000ULL
#define CREDIT_MAX ((uint64_t)BURST_LIMIT * REFILL_MS)
#define MAX_BYTES (256 * 1024)
#define STDERR_FMT "[%s] [%s] [%s] %s\n"

static bool rate_limit(uint32_t *out_dropped)
{
	static uint64_t credit_ms = CREDIT_MAX;
	static uint64_t last_ms;
	static uint32_t dropped;
	uint64_t now_ms;

	now_ms = time_mono_ms();

	if (last_ms != 0) {
		credit_ms += now_ms - last_ms;
		if (credit_ms > CREDIT_MAX)
			credit_ms = CREDIT_MAX;
	}
	last_ms = now_ms;

	if (credit_ms < REFILL_MS) {
		dropped++;
		return true;
	}
	credit_ms -= REFILL_MS;

	*out_dropped = dropped;
	dropped = 0;
	return false;
}

static void write_stderr(const char *tag, const char *level, const char *msg)
{
	char out[300];
	char ts[24] = { 0 };
	struct stat st;
	struct tm tm;
	time_t now;
	size_t len;
	size_t max;
	ssize_t res;
	int ret;
	int trunc;

	now = time(NULL);
	if (localtime_r(&now, &tm))
		(void)strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);

	ret = snprintf(out, sizeof(out), STDERR_FMT, ts, tag, level, msg);
	if (ret > 0) {
		max = sizeof(out) - 1;
		len = (size_t)ret < max ? (size_t)ret : max;

		if (fstat(STDERR_FILENO, &st) == 0 && S_ISREG(st.st_mode) &&
		    st.st_size >= (off_t)MAX_BYTES) {
			trunc = ftruncate(STDERR_FILENO, 0);
			UNUSED(trunc);
		}

		res = write(STDERR_FILENO, out, len);
		UNUSED(res);
	}
}

void log_err(const char *tag, const char *fmt, ...)
{
	char msg[256];
	va_list args;
	size_t len;
	uint32_t dropped = 0;
	int ret;

	if (UNLIKELY(!tag || !fmt))
		return;

	if (rate_limit(&dropped))
		return;

	va_start(args, fmt);
	ret = vsnprintf(msg, sizeof(msg), fmt, args);
	va_end(args);

	if (ret < 0)
		return;

	if (dropped != 0) {
		len = (size_t)ret;
		if (len >= sizeof(msg))
			len = sizeof(msg) - 1;

		(void)snprintf(msg + len, sizeof(msg) - len,
			       " (+%u suppressed)", dropped);
	}

	__android_log_write(ANDROID_LOG_ERROR, tag, msg);

	write_stderr(tag, "E", msg);
}

void log_msg(int prio, const char *tag, const char *fmt, ...)
{
	const char *level;
	char msg[256];
	va_list args;
	int ret;

	if (UNLIKELY(!tag || !fmt))
		return;

	va_start(args, fmt);
	ret = vsnprintf(msg, sizeof(msg), fmt, args);
	va_end(args);

	if (ret < 0)
		return;

	__android_log_write(prio, tag, msg);

	level = (prio == ANDROID_LOG_WARN) ? "W" : "I";
	write_stderr(tag, level, msg);
}
