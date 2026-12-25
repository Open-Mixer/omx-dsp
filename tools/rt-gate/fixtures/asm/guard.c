/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* guard.c — a call into a function handed over at run time, through omx_abi_call6 (abi_guard.S) under both of its names,
   after setting a point to come back to, and a helper woken. selftest.sh judges it with the assembler unit beside it and
   without, then as a shipped graph under joined.c. -DSAVES_MASK: the point is set with the signal mask, which is red. */
#define _GNU_SOURCE
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "asm/guard.h"
void guard_call(struct guard *g) {
#ifdef SAVES_MASK
  if (sigsetjmp(g->env, 1) != 0) return;
#else
  if (sigsetjmp(g->env, 0) != 0) return;
#endif
  omx_abi_call6(&g->changed, g->fn, g->ctx);
  omx_abi_call6d(&g->changed, g->fn, g->ctx);
  syscall(SYS_futex, &g->word, FUTEX_WAKE_PRIVATE, 1);
}
