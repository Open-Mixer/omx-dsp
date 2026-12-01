// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
//
// The gate's hold/hysteresis chain (omx_dyn_gate_chain) takes no log10f and no powf in its steady
// states: open above the knee, closed on the floor. Those are shortcuts and must not change what the
// chain computes, so this oracle runs the chain beside the per-sample loop it had before them (copied
// below, verbatim) and holds the two bit for bit: every output float and the whole state (the
// cascade, the hold counter, the open flag, the credit) after every block.
//   A  a sweep of the gain computer (threshold, ratio from 1 to 100, hard and soft knees with the
//      knee range at both ends and centred, range from 0 to -150 dB, make-up), the gate's hold and
//      hysteresis, peak and RMS detection and fast and slow poles, each over a programme that crosses
//      every edge: silence, a slow ramp from -160 to +6 dB and back, steps at the threshold, the knee
//      edges and the floor point, and noise at levels around each;
//   B  the sweep reaches both steady states and the per-sample path between them, so a shortcut
//      that never fired, or fired everywhere, cannot pass.
// SABOTAGE (each run by hand against a copy of include/): the open level 0.5 dB down into the knee
// (7144 of 12963 checks red), the open output one ulp off (12960 red), the floor level 1.5 dB up (3509
// red), the floor point taken at the curve's floor + 1 dB instead of - 1 dB (2581 red).
#include <omxdsp/omx_dyn.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_checks = 0, g_failed = 0;

static void ok(int cond, const char *what, double measured, double limit) {
  g_checks++;
  if (!cond && g_failed++ < 20) printf("FAIL %s — measured %.9g, limit %.9g\n", what, measured, limit);
}

/* The chain as it stood before the steady states, verbatim but for its name. */
static void ref_gate_chain(struct omx_dyn_state *st, const struct omx_dyn *p, const struct omx_env_params *ep, float ac,
                           float rc, float *buf, uint32_t count, uint32_t hold, float credit_pole) {
  struct omx_gaincomp_params open_gc = p->gc;
  open_gc.thresh_db = p->gc.thresh_db - p->hyst_db;
  for (uint32_t k = 0; k < count; k++) {
    const struct omx_env before = st->env;
    float vdb = omx_lin_to_db(omx_env_step(&st->env, ep, buf[k], ac, rc));
    if (st->gate_open) {
      if (vdb >= open_gc.thresh_db) st->hold_left = hold;
      else if (st->hold_left > 0u) {
        st->hold_left--;
        st->env = before;
        vdb = omx_lin_to_db(omx_env_level(&before, ep));
      } else st->gate_open = 0;
    } else if (vdb >= p->gc.thresh_db) {
      st->gate_open = 1;
      st->hold_left = hold;
    }
    const float closed_db = omx_gaincomp_db_shifted(&p->gc, p->knee_shift_db, vdb);
    if (st->gate_open) st->hyst_credit_db = omx_gaincomp_db_shifted(&open_gc, p->knee_shift_db, vdb) - closed_db;
    else st->hyst_credit_db = omx_flush(st->hyst_credit_db * credit_pole);
    float g_db = closed_db + st->hyst_credit_db;
    g_db = g_db > 0.0f ? 0.0f : g_db;
    buf[k] = omx_db_to_lin(g_db) * p->gc.makeup_lin;
  }
}

static uint32_t g_seed = 0x2545f491u;
static float rnd(void) { /* uniform in [-1, 1) */
  g_seed = g_seed * 1664525u + 1013904223u;
  return (float)(g_seed >> 8) / 8388608.0f - 1.0f;
}

enum { N = 8192, BLOCK = 64 }; /* 256 + 2048 + 5 edges x 7 steps x 128 = 6784, then bursts */
static float g_prog[N];

/* The programme in dB of amplitude: anchors are the edges of this parameter set. */
static void programme(const struct omx_dyn *p) {
  const float half = 0.5f * p->gc.knee_db;
  const float edges[] = {p->gc.thresh_db, p->gc.thresh_db - p->hyst_db, p->gc.thresh_db + p->knee_shift_db + half,
                         p->gc.thresh_db + p->knee_shift_db - half,
                         p->gc.ratio > 1.0f ? p->gc.thresh_db + p->gc.range_db / (p->gc.ratio - 1.0f) : -90.0f};
  uint32_t i = 0;
  for (; i < 256; i++) g_prog[i] = -400.0f; /* silence */
  for (uint32_t k = 0; k < 1024; k++, i++) g_prog[i] = -160.0f + 166.0f * (float)k / 1023.0f;
  for (uint32_t k = 0; k < 1024; k++, i++) g_prog[i] = 6.0f - 166.0f * (float)k / 1023.0f;
  for (size_t e = 0; e < sizeof edges / sizeof *edges; e++)
    for (int s = -3; s <= 3; s++) { /* a step held at the edge and either side of it, then noise around it */
      for (uint32_t k = 0; k < 64; k++, i++) g_prog[i] = edges[e] + 0.5f * (float)s;
      for (uint32_t k = 0; k < 64; k++, i++) g_prog[i] = edges[e] + 0.5f * (float)s + 3.0f * rnd();
    }
  for (; i < N; i++) g_prog[i] = (i / 128u) % 2u ? -400.0f : 0.0f; /* gated bursts */
}

static int same_state(const struct omx_dyn_state *a, const struct omx_dyn_state *b) {
  return !memcmp(&a->env, &b->env, sizeof a->env) && a->hold_left == b->hold_left && a->gate_open == b->gate_open &&
         !memcmp(&a->hyst_credit_db, &b->hyst_credit_db, sizeof a->hyst_credit_db);
}

static long g_unity = 0, g_floor = 0, g_between = 0;

static void one(const struct omx_dyn *p, int detect, float attack_pole, float release_pole, uint32_t hold) {
  const struct omx_env_params ep = {attack_pole, release_pole, detect};
  float ac, rc;
  omx_env_stage_poles(&ep, 1u, &ac, &rc);
  const float credit_pole = release_pole;
  struct omx_dyn_state a, b;
  memset(&a, 0, sizeof a);
  a.factor = 1u;
  b = a;
  programme(p);
  const float floor_out = omx_db_to_lin(p->gc.range_db) * p->gc.makeup_lin;
  int bad = 0;
  for (uint32_t at = 0; at < N && !bad; at += BLOCK) {
    float x[BLOCK], y[BLOCK];
    for (uint32_t k = 0; k < BLOCK; k++) {
      const float amp = g_prog[at + k] < -300.0f ? 0.0f : powf(10.0f, g_prog[at + k] / 20.0f) * (1.0f + 0.05f * rnd());
      x[k] = detect == OMX_DETECT_RMS ? amp * amp : amp;
    }
    memcpy(y, x, sizeof x);
    omx_dyn_gate_chain(&a, p, &ep, ac, rc, x, BLOCK, hold, credit_pole);
    ref_gate_chain(&b, p, &ep, ac, rc, y, BLOCK, hold, credit_pole);
    for (uint32_t k = 0; k < BLOCK; k++) {
      if (memcmp(&x[k], &y[k], sizeof x[k])) {
        ok(0, "the chain's gain is the per-sample loop's, bit for bit", x[k], y[k]);
        printf("  thresh %g ratio %g knee %g shift %g range %g hyst %g hold %u detect %d sample %u\n", p->gc.thresh_db,
               p->gc.ratio, p->gc.knee_db, p->knee_shift_db, p->gc.range_db, p->hyst_db, hold, detect, at + k);
        bad = 1;
        break;
      }
      if (y[k] == p->gc.makeup_lin) g_unity++;
      else if (y[k] == floor_out) g_floor++;
      else g_between++;
    }
    if (!bad && !same_state(&a, &b)) {
      ok(0, "the chain's state is the per-sample loop's, bit for bit", (double)a.hold_left, (double)b.hold_left);
      bad = 1;
    }
  }
  if (!bad) ok(1, "", 0, 0);
}

int main(void) {
  static const float thresh[] = {-80.0f, -50.0f, -30.0f, -6.0f, 0.0f};
  static const float ratio[] = {1.0f, 1.0005f, 1.5f, 4.0f, 40.0f, 100.0f};
  static const float knee[] = {0.0f, 6.0f, 24.0f};
  static const float range[] = {0.0f, -0.5f, -10.0f, -40.0f, -80.0f, -150.0f};
  static const float hyst[] = {0.0f, 3.0f, 10.0f};
  static const uint32_t hold[] = {0u, 1u, 480u};
  static const float makeup[] = {1.0f, 1.9952623f};
  static const float poles[][2] = {{0.0f, 0.9f}, {0.99f, 0.9995f}};
  for (size_t t = 0; t < sizeof thresh / sizeof *thresh; t++)
    for (size_t r = 0; r < sizeof ratio / sizeof *ratio; r++)
      for (size_t kn = 0; kn < sizeof knee / sizeof *knee; kn++)
        for (int sh = -1; sh <= 1; sh++)
          for (size_t g = 0; g < sizeof range / sizeof *range; g++)
            for (size_t h = 0; h < sizeof hyst / sizeof *hyst; h++)
              for (size_t ho = 0; ho < sizeof hold / sizeof *hold; ho++) {
                if (hold[ho] == 0u && hyst[h] == 0.0f) continue; /* the chain runs only with hold or hysteresis */
                struct omx_dyn p;
                memset(&p, 0, sizeof p);
                p.gc.mode = OMX_DYN_BELOW;
                p.gc.thresh_db = thresh[t];
                p.gc.ratio = ratio[r];
                p.gc.knee_db = knee[kn];
                p.gc.range_db = range[g];
                p.gc.makeup_lin = makeup[(t + g) % 2u];
                p.knee_shift_db = 0.5f * knee[kn] * (float)sh;
                p.hyst_db = hyst[h];
                const int detect = (int)((r + kn) % 2u) ? OMX_DETECT_RMS : OMX_DETECT_PEAK;
                one(&p, detect, poles[(h + ho) % 2u][0], poles[(h + ho) % 2u][1], hold[ho]);
              }
  ok(g_unity > 100000, "the sweep holds the gate open above its knee", (double)g_unity, 100000.0);
  ok(g_floor > 100000, "the sweep holds the gate closed on its floor", (double)g_floor, 100000.0);
  ok(g_between > 100000, "the sweep runs the per-sample path between them", (double)g_between, 100000.0);
  printf("gate_chain_steady: %d checks, %d failed (open %ld, floor %ld, between %ld samples)\n", g_checks, g_failed,
         g_unity, g_floor, g_between);
  return g_failed ? 1 : 0;
}
