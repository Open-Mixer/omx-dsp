// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * The amp face's golden digests (golden.h) at the nine oracle rates: the standard stimulus through the face at its
 * defaults but for a gain swept from 0 to 48 dB, the cabinet stepping through every id, resolved every 128-frame
 * block, so the preamp, the tone stack, presence, sag, the power stage, each cabinet and the mic all reach the digest.
 *
 *   make test-fx                              compare
 *   build/fx_amp_instance_golden --write     print test/golden/amp_instance.sha256
 */
#include <stdint.h>

#define OMX_FX_GOLDEN_ORACLE_RATES 1
#include <omx-dsp/fx/amp_instance.h>

#include "golden.h"

#define BLOCK 128

static void render(float sr, float *out) {
  static OmxAmpInstance w;
  omx_amp_instance_init(&w, sr);
  uint32_t lcg = 0x1234567u;
  float l[BLOCK], r[BLOCK], ol[BLOCK], orr[BLOCK];
  for (int o = 0; o < OMX_FX_GOLDEN_FRAMES; o += BLOCK) {
    const float u = (float)o / (float)OMX_FX_GOLDEN_FRAMES;
    const int cab = (o / BLOCK) % (int)OMX_AMP_CABINETS_COUNT;
    omx_amp_instance_resolve(&w, 0, 48.0f * u, 3.0f, 6.0f, 7.0f, 6.5f, 60.0f, 9.0f, cab, 40.0f, -6.0f);
    for (int i = 0; i < BLOCK; i++) omx_fx_golden_stimulus(o + i, &lcg, &l[i], &r[i]);
    omx_amp_instance_run(&w, l, r, ol, orr, BLOCK);
    for (int i = 0; i < BLOCK; i++) { out[2 * (o + i)] = ol[i]; out[2 * (o + i) + 1] = orr[i]; }
  }
}

int main(int argc, char **argv) { return omx_fx_golden_main(argc, argv, "amp_instance", render); }
