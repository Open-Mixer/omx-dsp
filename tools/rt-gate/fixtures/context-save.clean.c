/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* An LV2 run sets a point to come back to, without the signal mask (sigsetjmp with a 0 written at the call), class
   `context-save`, and puts the floating-point control register back (fesetenv), class `ftz-register`: green. */
// abi: lv2
// expect: 0
#include <fenv.h>
#include <setjmp.h>
#include "lv2-mini.h"
struct plug { sigjmp_buf env[2]; float *out; };
static void connect_port(LV2_Handle h, uint32_t port, void *d) { (void)port; ((struct plug *)h)->out = d; }
static void run(LV2_Handle h, uint32_t n) { struct plug *p = h; (void)n;
  if (sigsetjmp(p->env[0], 0) != 0) return;
  if (sigsetjmp(((struct plug *)h)->env[1],
                0) == 0) fesetenv(FE_DFL_ENV);
}
FIXTURE_DESCRIPTOR(run, connect_port, 0)
