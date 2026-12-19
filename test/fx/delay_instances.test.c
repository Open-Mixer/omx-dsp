// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * delay_instances.test.c — the two time-alignment instance cores, the input alignment
 * (align_instance.h) and the output delay (idelay_instance.h), through one table so the
 * arms are written once, every arm at every rate in OMX_DECLARED_RATES:
 *   A  a refused init (no rate, a non-finite rate) is the identity; the latency is zero;
 *   B  bypassed is the identity byte for byte, in place and out of place;
 *   C  the closed form: at a whole-sample delay (10 ms is rate/100 samples at every declared rate) a
 *      settled line gives out[t] = in[t - D], BIT FOR BIT, on both legs, in blocks of 256;
 *   D  a hostile control word lands inside its travel (a non-finite word at its default, no delay), and
 *      the delay it lands on is MEASURED with an impulse: the top of the travel for 1e30, none for the rest;
 *   E  re-engaging from bypass starts a fresh line: the first engaged block holds no sample from before
 *      the bypass;
 *   F  in == out (an aliased port) is the out-of-place answer;
 *   G  an instance run between two others leaves each the instance alone;
 *   H  nothing allocates (the allocators are wrapped and counted).
 *   make test-fx
 */
#include <math.h>
#include <stdlib.h>

#define OMX_CONTRACT_STORAGE 1

#include <omx-dsp/fx/align_instance.h>
#include <omx-dsp/fx/idelay_instance.h>
#include "instance_harness.h"

/* the allocation counter: fx_harness.h (linked with --wrap=malloc,calloc,realloc,free) */
#include "fx_harness.h"

#define BLK 256

/* one instance of either kind, as the arms see it */
typedef union {
  OmxAlignInstance a;
  OmxIdelayInstance d;
} Any;

typedef struct {
  const char *name;
  int (*init)(Any *, float);
  void (*resolve)(Any *, int, float);
  void (*run)(Any *, const float *, const float *, float *, float *, uint32_t);
  uint32_t (*latency)(const Any *);
  float max_ms; /* the top of the declared travel */
} Kind;

static int a_init(Any *s, float sr) { return omx_align_instance_init(&s->a, sr); }
static void a_resolve(Any *s, int b, float v) { omx_align_instance_resolve(&s->a, b, v); }
static void a_run(Any *s, const float *il, const float *ir, float *ol, float *orr, uint32_t n) {
  omx_align_instance_run(&s->a, il, ir, ol, orr, n);
}
static uint32_t a_latency(const Any *s) { return omx_align_instance_latency(&s->a); }
static int d_init(Any *s, float sr) { return omx_idelay_instance_init(&s->d, sr); }
static void d_resolve(Any *s, int b, float v) { omx_idelay_instance_resolve(&s->d, b, v); }
static void d_run(Any *s, const float *il, const float *ir, float *ol, float *orr, uint32_t n) {
  omx_idelay_instance_run(&s->d, il, ir, ol, orr, n);
}
static uint32_t d_latency(const Any *s) { return omx_idelay_instance_latency(&s->d); }

static const Kind KINDS[] = {
    {"align", a_init, a_resolve, a_run, a_latency, (float)OMX_INPUT_ALIGN_DELAY_RANGE_MAX},
    {"idelay", d_init, d_resolve, d_run, d_latency, (float)OMX_OUTPUT_DELAY_RANGE_MAX},
};

/* the instances are large (the output delay's rings are a second of audio at 192 kHz): static, never copied */
static Any g_a, g_b, g_c, g_alone;

#define LONG (1u << 18) /* 262144 frames: a settled 10 ms line at 192 kHz (1920 samples, slewing at 1/32) needs 61440 */
static float g_inl[LONG], g_inr[LONG], g_outl[LONG], g_outr[LONG];

/** Run `total` frames of the programme through `s` in blocks of BLK into g_out*, from time 0. */
static void run_programme(const Kind *k, Any *s, uint32_t total) {
  for (uint32_t t = 0; t < total; t += BLK) {
    programme(g_inl + t, g_inr + t, BLK, t);
    k->run(s, g_inl + t, g_inr + t, g_outl + t, g_outr + t, BLK);
  }
}

static void arm_refused(const Kind *k) {
  char what[96];
  float l[BLK], r[BLK], ol[BLK], or_[BLK];
  const float bad[] = {0.0f, NAN, INFINITY, -g_sr, 12345.0f};
  for (int i = 0; i < (int)(sizeof bad / sizeof bad[0]); i++) {
    snprintf(what, sizeof what, "A %s: rate %g refused, run is the identity, latency 0", k->name, (double)bad[i]);
    const int refused = k->init(&g_a, bad[i]) == 0;
    k->resolve(&g_a, 0, 5.0f);
    programme(l, r, BLK, 0);
    k->run(&g_a, l, r, ol, or_, BLK);
    ok(refused && same_bytes(l, ol, BLK) && same_bytes(r, or_, BLK) && k->latency(&g_a) == 0u, what);
  }
  drain_violations("A: no contract broken");
}

static void arm_bypass(const Kind *k) {
  float l[BLK], r[BLK], ol[BLK], or_[BLK], il[BLK], ir[BLK];
  int out_of_place = 1, in_place = 1;
  ok(k->init(&g_a, g_sr) == 1, "B: a declared rate is taken");
  for (int b = 0; b < 40; b++) {
    programme(l, r, BLK, (uint32_t)b * BLK);
    memcpy(il, l, sizeof l), memcpy(ir, r, sizeof r);
    k->resolve(&g_a, 1, 7.5f);
    k->run(&g_a, l, r, ol, or_, BLK);
    out_of_place &= same_bytes(il, ol, BLK) && same_bytes(ir, or_, BLK);
    k->run(&g_a, l, r, l, r, BLK);
    in_place &= same_bytes(il, l, BLK) && same_bytes(ir, r, BLK);
  }
  ok(out_of_place, "B: bypassed, out of place, is the input byte for byte");
  ok(in_place, "B: bypassed, in place, is the input byte for byte");
  drain_violations("B: no contract broken");
}

/* 10 ms is rate/100 whole samples at every declared rate: the closed form out[t] = in[t - D] */
static void arm_closed_form(const Kind *k) {
  const uint32_t d = (uint32_t)(g_sr / 100.0f + 0.5f);
  char what[96];
  ok(k->init(&g_a, g_sr) == 1, "C: a declared rate is taken");
  k->resolve(&g_a, 0, 10.0f);
  run_programme(k, &g_a, LONG);
  int exact = 1;
  for (uint32_t t = LONG - 4096u; t < LONG; t++) exact &= g_outl[t] == g_inl[t - d] && g_outr[t] == g_inr[t - d];
  snprintf(what, sizeof what, "C %s: 10 ms at %g Hz is %u samples, out[t] == in[t - D] on both legs", k->name, (double)g_sr, d);
  ok(exact, what);
  /* the control moved the output: the same programme with no delay is another signal */
  int differs = 0;
  for (uint32_t t = LONG - 4096u; t < LONG; t++) differs |= g_outl[t] != g_inl[t];
  ok(differs, "C: the delayed output is not the input (the control reached the audio)");
  drain_violations("C: no contract broken");
}

/* the delay a control word lands on, measured: an impulse after the line settled, its output peak's offset */
static uint32_t measure(const Kind *k, float landed_ms, float word) {
  (void)k->init(&g_a, g_sr);
  k->resolve(&g_a, 0, word);
  const uint32_t settle = (uint32_t)(landed_ms * g_sr / 1000.0f * 33.0f) + BLK; /* the slew's 1/32 per sample, with margin */
  float zero[BLK] = {0}, out[BLK], out_r[BLK];
  for (uint32_t t = 0; t < settle; t += BLK) k->run(&g_a, zero, zero, out, out_r, BLK);
  float imp[BLK] = {0};
  imp[0] = 1.0f;
  uint32_t at = 0, seen = 0;
  for (uint32_t pass = 0; pass < 4096u && !seen; pass++) {
    k->run(&g_a, pass ? zero : imp, zero, out, out_r, BLK);
    for (uint32_t i = 0; i < BLK; i++)
      if (out[i] > 0.5f) {
        at = pass * BLK + i;
        seen = 1;
        break;
      }
  }
  return seen ? at : UINT32_MAX;
}

static void arm_clamps(const Kind *k) {
  char what[128];
  int ok_all = 1;
  for (int i = 0; i < HOSTILE_COUNT; i++) {
    const float lo = 0.0f, hi = k->max_ms;
    const float landed = land(HOSTILE[i], lo, hi, lo);
    const uint32_t want_max = landed == hi;
    const uint32_t got = measure(k, landed, HOSTILE[i]);
    const uint32_t cap = (uint32_t)(hi * g_sr / 1000.0f + 0.5f);
    /* the top of the travel is its ceiling in samples (the align ring reaches it exactly, the output delay's last slot is cap - 1) */
    const int good = want_max ? (got + 2u >= cap && got <= cap) : got == 0u;
    if (!good) {
      snprintf(what, sizeof what, "D %s: word %g landed at %u samples, wanted %s", k->name, (double)HOSTILE[i], got,
               want_max ? "the top" : "none");
      ok(0, what);
    }
    ok_all &= good;
  }
  ok(ok_all, "D: every hostile word lands inside the travel, measured by impulse");
  drain_violations("D: no contract broken");
}

static void arm_re_engage(const Kind *k) {
  const uint32_t d = (uint32_t)(g_sr / 100.0f + 0.5f); /* 10 ms */
  float l[BLK], r[BLK], ol[BLK], or_[BLK];
  (void)k->init(&g_a, g_sr);
  k->resolve(&g_a, 0, 10.0f);
  run_programme(k, &g_a, 128u * BLK); /* a loud history in the line */
  k->resolve(&g_a, 1, 10.0f);
  programme(l, r, BLK, 0);
  k->run(&g_a, l, r, ol, or_, BLK);
  k->resolve(&g_a, 0, 10.0f);
  programme(l, r, BLK, 5u * BLK);
  k->run(&g_a, l, r, ol, or_, BLK);
  /* a fresh line: no output sample may be a sample from before the bypass, so the first sample is this
   * block's own (the align line comes back at no delay, the output delay's ring is silent) */
  int fresh = 1;
  if (k == &KINDS[0]) fresh = ol[0] == l[0];
  else /* the output delay cross-fades the cleared ring in across the block: out = in * (1 - t) while the new tap is silent */
    for (uint32_t i = 0; i < BLK && i < d; i++) fresh &= fabsf(ol[i] - l[i] * (1.0f - (float)(i + 1) / (float)BLK)) < 1e-6f;
  ok(fresh, "E: a re-engaged line is a fresh one");
  drain_violations("E: no contract broken");
}

static void arm_alias_and_independence(const Kind *k) {
  float l[BLK], r[BLK], al[BLK], ar[BLK], bl[BLK], br[BLK], cl[BLK], cr[BLK], xl[BLK], xr[BLK];
  int alias = 1, indep = 1;
  (void)k->init(&g_a, g_sr), (void)k->init(&g_b, g_sr), (void)k->init(&g_c, g_sr), (void)k->init(&g_alone, g_sr);
  for (int n = 0; n < 40; n++) {
    const float ms = 1.0f + (float)(n % 5) * 3.0f;
    programme(l, r, BLK, (uint32_t)n * BLK);
    k->resolve(&g_a, 0, ms), k->resolve(&g_b, 0, ms), k->resolve(&g_alone, 0, ms), k->resolve(&g_c, 0, 40.0f - ms);
    k->run(&g_a, l, r, al, ar, BLK);
    programme(cl, cr, BLK, (uint32_t)(n + 77) * BLK);
    k->run(&g_c, cl, cr, cl, cr, BLK); /* a different one between */
    memcpy(bl, l, sizeof l), memcpy(br, r, sizeof r);
    k->run(&g_b, bl, br, bl, br, BLK);
    k->run(&g_alone, l, r, xl, xr, BLK);
    alias &= same_bytes(al, bl, BLK) && same_bytes(ar, br, BLK);
    indep &= same_bytes(al, xl, BLK) && same_bytes(ar, xr, BLK);
  }
  ok(alias, "F: in place is the out-of-place answer");
  ok(indep, "G: an instance between two others leaves them each the instance alone");
  drain_violations("F/G: no contract broken");
}

static void arm_no_allocation(const Kind *k) {
  float l[BLK], r[BLK];
  g_allocs = 0;
  g_counting = 1;
  (void)k->init(&g_a, g_sr);
  for (int n = 0; n < 64; n++) {
    programme(l, r, BLK, (uint32_t)n * BLK);
    k->resolve(&g_a, n % 17 == 5, (float)(n % 7) * 2.5f);
    k->run(&g_a, l, r, l, r, BLK);
  }
  g_counting = 0;
  ok(g_allocs == 0, "H: init, resolve and run allocate nothing");
  drain_violations("H: no contract broken");
}

int main(void) {
  omx_fx_require_rate_floor();
  for (int ri = 0; ri < (int)OMX_DECLARED_RATE_COUNT; ri++) {
    g_sr = OMX_DECLARED_RATES[ri];
    for (int ki = 0; ki < 2; ki++) {
      const Kind *k = &KINDS[ki];
      arm_refused(k);
      arm_bypass(k);
      arm_closed_form(k);
      arm_clamps(k);
      arm_re_engage(k);
      arm_alias_and_independence(k);
      arm_no_allocation(k);
    }
  }
  return finish("delay_instances");
}
