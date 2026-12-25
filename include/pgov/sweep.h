// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 seclususs

#ifndef PGOV_SWEEP_H
#define PGOV_SWEEP_H

#ifdef NDK_BUILD

#include "pgov/state.h"

/*
 * Traverse and delete stale cache files from application directories
 * when the display is suspended and the sweep interval has elapsed
 */
void sweep_run(struct context *ctx);

#endif // NDK_BUILD

#endif // PGOV_SWEEP_H
