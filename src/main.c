// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#include "pgov/compiler.h"
#include "pgov/daemon.h"

PGOV_AUTHOR("seclususs");
PGOV_LICENSE("GPL-3.0-only");

int main(void)
{
	return (daemon_init() == 0) ? 0 : 1;
}
