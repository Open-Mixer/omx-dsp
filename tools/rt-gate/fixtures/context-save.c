/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* sigsetjmp in an LV2 run: red unless its mask argument is a 0 written at the call (context-save.clean.c). A mask of 1,
   one held in a field or in a name, a call a macro makes, a 0 in brackets, and a 0 that stands in a comment while the
   mask is 1: each red. */
// abi: lv2
// expect: 1
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:22:13 via run[audio]
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:23:13 via run[audio]
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:24:13 via run[audio]
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:25:13 via run[audio]
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:26:13 via run[audio]
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:27:13 via run[audio]
// expect-red: RT-EXTERNAL __sigsetjmp at fixtures/context-save.c:28:13 via run[audio]
#include <setjmp.h>
#include "lv2-mini.h"
#define NO_MASK 0
#define SAVE(env) sigsetjmp(env, 0)
struct plug { sigjmp_buf env; int mask, came; float *out; };
static void connect_port(LV2_Handle h, uint32_t port, void *d) { (void)port; ((struct plug *)h)->out = d; }
static void run(LV2_Handle h, uint32_t n) { struct plug *p = h; (void)n;
  p->came = sigsetjmp(p->env, 1);
  p->came = sigsetjmp(p->env, p->mask);
  p->came = sigsetjmp(p->env, NO_MASK);
  p->came = SAVE(p->env);
  p->came = sigsetjmp(p->env, (0));
  p->came = sigsetjmp(p->env /* , 0) */, 1);
  p->came = sigsetjmp(p->env,
    1);
}
FIXTURE_DESCRIPTOR(run, connect_port, 0)
