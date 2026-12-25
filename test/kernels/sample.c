// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>

/* ---- sample ---------------------------------------------------------------------------------- */

#include <float.h>

/* 1 when the two words are the same 32 bits: 0 and -0 are not. */
static int sample_same_bits(float a, float b) { return !memcmp(&a, &b, sizeof a); }

static void arm_sample(void) {
  g_arm = "sample";
  /* what no sound can be counts as silence */
  const float bad[] = {NAN, -NAN, INFINITY, -INFINITY, FLT_MAX, -FLT_MAX, 1e30f, -1e10f, nextafterf(OMX_SAMPLE_MAX, FLT_MAX)};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
    ok(sample_same_bits(omx_sample_clean(bad[i]), 0.0f), "a word no sound can be reads as 0", bad[i], 0.0);
  /* every other word is handed on, the largest one, a subnormal one and -0 included */
  const float good[] = {0.0f, -0.0f, 1.0f, -1.0f, 1e-40f, -1e-40f, FLT_MIN, 16.0f, OMX_SAMPLE_MAX, -OMX_SAMPLE_MAX};
  for (size_t i = 0; i < sizeof good / sizeof *good; i++)
    ok(sample_same_bits(omx_sample_clean(good[i]), good[i]), "a sample is handed on bit for bit", good[i], good[i]);
  ok(20.0 * log10((double)OMX_SAMPLE_MAX) > 120.0 && 20.0 * log10((double)OMX_SAMPLE_MAX) < 121.0,
     "the largest sample is 120 dB above full scale", 20.0 * log10((double)OMX_SAMPLE_MAX), 120.0);
  ok((double)OMX_SAMPLE_MAX * pow(10.0, 32.0 * 18.0 / 20.0) < (double)FLT_MAX,
     "thirty-two bands at +18 dB keep it a float", (double)OMX_SAMPLE_MAX * pow(10.0, 32.0 * 18.0 / 20.0), FLT_MAX);

  /* the block form is the word form at every length and place, and touches nothing outside its block */
  float b[48], want[48];
  int same = 1;
  for (uint32_t n = 0u; n <= 40u; n++)
    for (uint32_t at = 0u; at < 48u; at++) {
      for (uint32_t i = 0u; i < 48u; i++) b[i] = want[i] = rnd(-2.0f, 2.0f);
      b[at] = want[at] = bad[(n + at) % (sizeof bad / sizeof *bad)];
      if (at >= 4u && at < 4u + n) want[at] = 0.0f;
      omx_sample_clean_block(b + 4, n);
      if (memcmp(b, want, sizeof b)) same = 0;
    }
  ok(same, "a block of 0 to 40 samples: the bad word reads as 0, the rest and what lies outside is untouched", same, 1.0);
  omx_sample_clean_block(NULL, 0u);
  expect_clean();
}
