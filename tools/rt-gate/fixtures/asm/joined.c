/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* joined.c — an LV2 run that calls guard_call (guard.c). */
#include "asm/guard.h"
#include "lv2-mini.h"
static void connect_port(LV2_Handle h, uint32_t port, void *d) { (void)port; ((struct guard *)h)->out = d; }
static void run(LV2_Handle h, uint32_t n) { (void)n; guard_call(h); }
FIXTURE_DESCRIPTOR(run, connect_port, 0)
