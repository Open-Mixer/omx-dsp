/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* guard.h — what guard.c and joined.c share. */
#ifndef OMX_RT_GATE_FIXTURE_GUARD_H
#define OMX_RT_GATE_FIXTURE_GUARD_H
#include <setjmp.h>
#include <stdint.h>
struct guard { uint64_t changed; void (*fn)(void *); void *ctx; sigjmp_buf env; uint32_t word; float *out; };
uint64_t omx_abi_call6(uint64_t *report, void (*fn)(void *), void *a0);
uint64_t omx_abi_call6d(uint64_t *report, void (*fn)(void *), void *a0);
void guard_call(struct guard *g);
#endif
