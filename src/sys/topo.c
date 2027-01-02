// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#define _GNU_SOURCE
#include "pgov/topo.h"
#include "pgov/compiler.h"
#include "pgov/log.h"
#include "pgov/node.h"
#include "pgov/parser.h"
#include <errno.h>
#include <sched.h>
#include <stdbool.h>
#include <unistd.h>

#define CPU_CAPACITY "/sys/devices/system/cpu/cpu%d/cpu_capacity"
#define CPU_MAX_FREQ "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq"

struct cache {
	int32_t cores;
	int32_t max_freq;
	int32_t cap_total;
	int32_t cap_min;
	int32_t cap_max;
	bool probed;
};

static struct cache topo;

static void format_path(char *RESTRICT buf, size_t len,
			const char *RESTRICT fmt, int32_t cpu)
{
	size_t i = 0;
	size_t pos = 0;

	if (UNLIKELY(!buf || !fmt || len == 0))
		return;

	while (fmt[i] != '\0') {
		if (fmt[i] == '%' && fmt[i + 1] == 'd') {
			if (pos + 11 >= len)
				break;

			pos += parse_fmt_u32((uint32_t)cpu, buf + pos);
			i += 2;
			continue;
		}

		if (pos + 1 >= len)
			break;

		buf[pos++] = fmt[i++];
	}

	buf[pos] = '\0';
}

static bool read_cpu_i32(const char *path, int32_t *out_val)
{
	char buf[32];
	ssize_t res;
	bool valid;

	res = node_read_str(path, buf, sizeof(buf));
	if (res <= 0)
		return false;

	*out_val = parse_i32((const uint8_t *)buf, (size_t)res, &valid);
	return (valid && *out_val > 0) != 0;
}

static bool build_cpuset(long cores, const char *fmt, cpu_set_t *cpuset)
{
	char buf[128];
	int32_t min_val = INT32_MAX;
	int32_t val;
	bool found = false;
	int i;

	if (UNLIKELY(!cpuset || !fmt || cores <= 0))
		return false;

	CPU_ZERO(cpuset);

	if (cores > CPU_SETSIZE)
		cores = CPU_SETSIZE;

	for (i = 0; i < cores; i++) {
		format_path(buf, sizeof(buf), fmt, i);
		if (!read_cpu_i32(buf, &val))
			continue;

		found = true;

		if (val > min_val)
			continue;

		if (val < min_val) {
			min_val = val;
			CPU_ZERO(cpuset);
		}

		CPU_SET(i, cpuset);
	}

	return found;
}

static void probe_topo(void)
{
	char buf[128];
	long cores;
	int32_t min_cap = INT32_MAX;
	int32_t max_cap = 0;
	int32_t max_freq = 0;
	int32_t sum_cap = 0;
	int32_t val;
	int i;

	if (LIKELY(topo.probed))
		return;

	topo.probed = true;

	cores = sysconf(_SC_NPROCESSORS_CONF);
	if (cores <= 0)
		return;

	topo.cores = (int32_t)cores;

	for (i = 0; i < cores; i++) {
		format_path(buf, sizeof(buf), CPU_CAPACITY, i);
		if (!read_cpu_i32(buf, &val))
			continue;

		sum_cap += val;
		if (val < min_cap)
			min_cap = val;

		if (val > max_cap)
			max_cap = val;
	}

	if (sum_cap > 0) {
		topo.cap_total = sum_cap;
		topo.cap_min = min_cap;
		topo.cap_max = max_cap;
	}

	for (i = 0; i < cores; i++) {
		format_path(buf, sizeof(buf), CPU_MAX_FREQ, i);
		if (read_cpu_i32(buf, &val) && val > max_freq)
			max_freq = val;
	}

	topo.max_freq = max_freq;
}

int topo_set_little_core(void)
{
	cpu_set_t cpuset;
	long cores;
	int i;

	cores = sysconf(_SC_NPROCESSORS_CONF);
	if (cores <= 0)
		return -EINVAL;

	if (build_cpuset(cores, CPU_CAPACITY, &cpuset) &&
	    sched_setaffinity(0, sizeof(cpuset), &cpuset) == 0)
		return 0;

	if (build_cpuset(cores, CPU_MAX_FREQ, &cpuset) &&
	    sched_setaffinity(0, sizeof(cpuset), &cpuset) == 0)
		return 0;

	LOGW("topology: detection failed, binding to all cores");

	if (cores > CPU_SETSIZE)
		cores = CPU_SETSIZE;

	CPU_ZERO(&cpuset);
	for (i = 0; i < cores; i++)
		CPU_SET(i, &cpuset);

	if (sched_setaffinity(0, sizeof(cpuset), &cpuset) < 0)
		return -errno;

	return 0;
}

int32_t topo_get_core_count(void)
{
	probe_topo();
	return topo.cores;
}

int32_t topo_get_maxfrq_khz(void)
{
	probe_topo();
	return topo.max_freq;
}

int topo_get_cpu_capacity(int32_t *RESTRICT total,
			  int32_t *RESTRICT min_capacity,
			  int32_t *RESTRICT max_capacity)
{
	probe_topo();
	if (topo.cores <= 0)
		return -EINVAL;

	if (topo.cap_total == 0)
		return -ENODATA;

	if (total)
		*total = topo.cap_total;

	if (min_capacity)
		*min_capacity = topo.cap_min;

	if (max_capacity)
		*max_capacity = topo.cap_max;

	return 0;
}
