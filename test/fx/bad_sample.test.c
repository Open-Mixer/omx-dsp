// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>

/* bad_sample: what one bad word in the sound does to an instance face. A graph client or a plugin upstream
 * can hand over any float word (docs/threat-model.md): NaN, an infinity, or a finite word far above any sound.
 * A filter, a delay line or a follower that takes one in keeps it for ever, and the channel stays dead until
 * the plugin is loaded again.
 *
 * The law, for every face of the fuzz table (fuzz/fuzz_fx.c) and for the two faces that take a key of their
 * own, at the nine oracle rates, over settings drawn port by port as a host may write them:
 *  - S: a bad word counts as silence. An engaged face that takes one at frame k gives, bit for bit and for
 *       ever after, what it gives when frame k holds 0, and every sample it gives is finite. The block the
 *       host handed over is not written;
 *  - B: a steady bypass is the input, bit for bit, the bad word included, and none of it stays in the face:
 *       engaged again, it still gives what the run with 0 gives;
 *  - L: the loudest word that counts as sound (OMX_SAMPLE_MAX), at every sample, gives finite samples;
 *  - C: each face changes the sound it is given in one setting of eight or more, so S measured a face at work.
 * The word sits on the left leg, on the right leg or on both. Sabotage: test/fx/bad_sample-perturb.sh. */
#include "../../fuzz/fuzz_fx.c"

#include "fx_rates.h"

#include <float.h>

/* Words that are no sound: not a number, the infinities, and finite words above +120 dB re full scale. */
static const struct { const char *name; float x; } WORDS[] = {
    {"NaN", NAN}, {"+Inf", INFINITY}, {"-Inf", -INFINITY}, {"FLT_MAX", FLT_MAX}, {"-1e10", -1e10f}, {"2e6", 2e6f},
};
#define WORD_COUNT (sizeof WORDS / sizeof WORDS[0])
static const char *const LEGS[] = {"left leg", "right leg", "both legs"};

#define SETTINGS 8u      /* per face and rate */
#define PORT_WORDS 1024u /* more words than any face has ports */

static int g_fail = 0, g_checks = 0;
static const char *g_arm = "";
static float g_sr_now = 0.0f;
static char g_where[128]; /* the face, the setting and the word under test */

static void check(int cond, const char *what) {
  g_checks++;
  if (!cond) {
    g_fail++;
    printf("FAIL [%s @ %.0f Hz] %s: %s\n", g_arm, (double)g_sr_now, g_where, what);
  }
}

static uint32_t g_seed = 1u;
static uint32_t rnd32(void) { /* xorshift32 */
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}
static float rnd(float lo, float hi) { return lo + (hi - lo) * (float)(rnd32() >> 8) / 16777216.0f; }

/* One word as a host may write it on a port whose kind and range the table does not say: a choice of an
 * int port, a value in one of the usual spans of a float port, or any word at all. */
static uint32_t port_word(void) {
  float f;
  uint32_t w;
  switch (rnd32() % 8u) {
    case 0: case 1: return rnd32() % 4u;
    case 2: f = rnd(0.0f, 1.0f); break;
    case 3: f = rnd(0.0f, 12.0f); break;
    case 4: f = rnd(0.0f, 100.0f); break;
    case 5: f = rnd(-60.0f, 0.0f); break;
    case 6: f = 20.0f * powf(1000.0f, rnd(0.0f, 1.0f)); break;
    default: return rnd32();
  }
  memcpy(&w, &f, sizeof w);
  return w;
}

/* The two faces that take a key of their own, as rows of the table's kind: the left leg is the sound of both
 * legs, the right leg is the key. The key is copied first, so the row runs in place like every other. */
static float g_key[BLOCK_MAX];
static void comp_keyed_run(void *s, const float *il, const float *ir, float *ol, float *or_, uint32_t n) {
  memcpy(g_key, ir, n * sizeof(float));
  omx_comp_instance_run_keyed((OmxCompInstance *)s, g_key, NULL, il, il, ol, or_, n);
}
static void gate_keyed_run(void *s, const float *il, const float *ir, float *ol, float *or_, uint32_t n) {
  memcpy(g_key, ir, n * sizeof(float));
  omx_gate_instance_run((OmxGateInstance *)s, g_key, il, il, ol, or_, n);
}
static const struct fx KEYED[] = {
    {"comp with a key", sizeof(OmxCompInstance), comp_init, comp_resolve, comp_keyed_run},
    {"gate with a key", sizeof(OmxGateInstance), gate_init, gate_resolve, gate_keyed_run},
};
#define KEYED_COUNT (sizeof KEYED / sizeof KEYED[0])

/* The first setting of a face that a drawn port word hardly ever puts to work: its ports in resolve's order and
 * the seconds of sound it needs after the bad word. A NaN port reads as the face's default, a 0 as an int port's
 * first choice. The de-esser: its defaults. The loudness leveler: a target 24 dB away, over its 400 ms window. */
static const struct { const char *name; float seconds; float port[8]; } AT_WORK[] = {
    {"deesser", 0.0f, {NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN}},
    {"loudlevel", 0.6f, {-40.0f, 24.0f, 6.0f, -50.0f, 0.0f}},
};
#define AT_WORK_COUNT (sizeof AT_WORK / sizeof AT_WORK[0])

/* The two runs of one setting: `a` takes the bad word, `b` takes 0 in its place. */
struct pair {
  const struct fx *fx;
  void *a, *b;
  int keyed;     /* the right output is the left input's when the face is bypassed */
  int left_only; /* the right output is not the face's: the table copies the bleed suppressor's reference */
  int changed;   /* an engaged block came out other than it went in */
};

/* One sample of the noise both runs get: up to `amp`, or, at the loudest word there is, that word itself. */
static float noise(float amp) { return amp < OMX_SAMPLE_MAX ? rnd(-amp, amp) : rnd32() & 1u ? amp : -amp; }

/* One block of the same noise to both runs; `word` (NULL: none) at one frame of the legs in `legs` (bit 0
 * left, bit 1 right), 0 there in the other run. `a` runs out of place, `b` in place. */
static void pair_block(struct pair *p, uint32_t n, float amp, const float *word, uint32_t legs, int bypassed) {
  static float il[BLOCK_MAX], ir[BLOCK_MAX], kl[BLOCK_MAX], kr[BLOCK_MAX];
  static float al[BLOCK_MAX], ar[BLOCK_MAX], bl[BLOCK_MAX], br[BLOCK_MAX], zl[BLOCK_MAX], zr[BLOCK_MAX];
  const size_t bytes = n * sizeof(float);
  for (uint32_t i = 0; i < n; i++) {
    bl[i] = il[i] = noise(amp);
    br[i] = ir[i] = noise(amp);
  }
  if (word) {
    const uint32_t at = rnd32() % n;
    if (legs & 1u) { il[at] = *word; bl[at] = 0.0f; }
    if (legs & 2u) { ir[at] = *word; br[at] = 0.0f; }
  }
  memcpy(kl, il, bytes);
  memcpy(kr, ir, bytes);
  memcpy(zl, bl, bytes);
  memcpy(zr, br, bytes);
  p->fx->run(p->a, il, ir, al, ar, n);
  p->fx->run(p->b, bl, br, bl, br, n);
  check(!memcmp(il, kl, bytes) && !memcmp(ir, kr, bytes), "the block the host handed over is written");
  if (bypassed) {
    check(!memcmp(al, kl, bytes) && (p->left_only || !memcmp(ar, p->keyed ? kl : kr, bytes)),
          "a bypassed face is not its input");
    return;
  }
  check(fuzz_all_finite(al, n) && (p->left_only || fuzz_all_finite(ar, n)), "a sample that is not finite comes out");
  check(!memcmp(al, bl, bytes) && (p->left_only || !memcmp(ar, br, bytes)),
        "not the sound of the run with 0 in the bad word's place");
  if (memcmp(bl, zl, bytes) || (!p->left_only && memcmp(br, p->keyed ? zl : zr, bytes))) p->changed = 1;
}

/* One setting: engaged with the bad word, then bypassed with another, then engaged again, then as loud as a word
 * can be. */
static int face_setting(const struct fx *fx, int keyed, uint32_t setting, uint32_t trial) {
  static uint32_t words[PORT_WORDS];
  struct pair p = {fx, fx_alloc(fx->size), fx_alloc(fx->size), keyed, !strcmp(fx->name, "debleed"), 0};
  const uint32_t w = trial % WORD_COUNT, legs = 1u + trial / WORD_COUNT % 3u;
  uint32_t tail = 4u; /* blocks after the bad word */
  snprintf(g_where, sizeof g_where, "%s, setting %u, %s on the %s", fx->name, setting, WORDS[w].name, LEGS[legs - 1u]);
  g_arm = "S";
  const int ready_a = fx->init(p.a, g_sr_now), ready_b = fx->init(p.b, g_sr_now);
  check(ready_a && ready_b, "a rate the face owes a yes is refused");
  for (uint32_t i = 0; i < PORT_WORDS; i++) words[i] = port_word();
  for (uint32_t k = 0; setting == 0u && !keyed && k < AT_WORK_COUNT; k++)
    if (!strcmp(fx->name, AT_WORK[k].name)) {
      memcpy(words, AT_WORK[k].port, sizeof AT_WORK[k].port);
      tail += (uint32_t)(AT_WORK[k].seconds * g_sr_now) / 256u;
    }
  for (int bypass = 0; bypass < 3; bypass++) { /* engaged, bypassed, engaged again */
    struct fuzz_in ia = fuzz_in((const uint8_t *)words, sizeof words), ib = ia;
    fx->resolve(p.a, bypass == 1, &ia);
    fx->resolve(p.b, bypass == 1, &ib);
    check(ia.n > 0, "PORT_WORDS is less than the face's ports");
    if (bypass == 1) {
      /* two blocks for a face that fades between its two bodies, then a steady bypass */
      for (int b = 0; b < 2; b++) pair_block(&p, 256u, 0.5f, NULL, 0u, 0);
      g_arm = "B";
      for (int b = 0; b < 3; b++) pair_block(&p, 256u, 0.5f, b == 1 ? &WORDS[w].x : NULL, legs, 1);
    } else {
      for (int b = 0; b < 2; b++) pair_block(&p, 256u, 0.5f, NULL, 0u, 0);
      if (bypass == 0) pair_block(&p, 1u + rnd32() % 256u, 0.5f, &WORDS[w].x, legs, 0);
      for (uint32_t b = 0; b < (bypass ? 4u : tail); b++) pair_block(&p, 256u, 0.5f, NULL, 0u, 0);
    }
  }
  const int changed = p.changed;
  g_arm = "L";
  for (int b = 0; b < 4; b++) pair_block(&p, 256u, OMX_SAMPLE_MAX, NULL, 0u, 0);
  free(p.a);
  free(p.b);
  return changed;
}

/* A face at one rate it takes, over its settings; `trials` counts them over the rates, so that each word meets
 * each leg. */
static void face_at_rate(const struct fx *fx, int keyed, uint32_t *trials, uint32_t *changed) {
  if (!keyed && !rate_owed(fx->name, g_sr_now)) return; /* the phaser and the graphic EQ at 32 kHz */
  for (uint32_t s = 0; s < SETTINGS; s++) *changed += (uint32_t)face_setting(fx, keyed, s, (*trials)++);
}

int main(void) {
  omx_fx_require_rate_floor();
  omx_fx_require_full_rates_cover_declared();
  static uint32_t trials[FX_COUNT + KEYED_COUNT], changed[FX_COUNT + KEYED_COUNT];
  for (uint32_t r = 0; r < OMX_FX_ORACLE_RATE_COUNT; r++) {
    g_sr_now = OMX_FX_ORACLE_RATES[r];
    fuzz_rate_undeclared = !omx_rate_is_declared(g_sr_now);
    for (uint32_t f = 0; f < FX_COUNT; f++) face_at_rate(&FX[f], 0, &trials[f], &changed[f]);
    for (uint32_t f = 0; f < KEYED_COUNT; f++)
      face_at_rate(&KEYED[f], 1, &trials[FX_COUNT + f], &changed[FX_COUNT + f]);
    g_arm = "S";
    snprintf(g_where, sizeof g_where, "every face");
    check(omx_fx_drain_ledger(g_sr_now) == 0u, "no unexplained contract violation recorded");
  }
  g_arm = "C";
  for (uint32_t f = 0; f < FX_COUNT + KEYED_COUNT; f++) {
    snprintf(g_where, sizeof g_where, "%s", f < FX_COUNT ? FX[f].name : KEYED[f - FX_COUNT].name);
    check(changed[f] * 8u >= trials[f], "fewer than one setting in eight changes the sound");
  }
  printf("bad_sample: %d/%d checks passed\n", g_checks - g_fail, g_checks);
  return g_fail ? 1 : 0;
}
