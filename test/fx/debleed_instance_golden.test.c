// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * The bleed suppressor's golden digests (golden.h) at the nine oracle rates: the standard stimulus's left leg plus
 * 0.3 of its right is the target, the right leg the one reference, resolved every 128-frame block; the left channel of
 * the digest is the suppressor at its defaults, the right the same with the waveform canceller on and a 128-frame block.
 *
 *   make test-fx                                 compare
 *   build/fx_debleed_instance_golden --write      print test/golden/debleed_instance.sha256
 */
#include <stdint.h>

#define OMX_FX_GOLDEN_ORACLE_RATES 1
#include <omx-dsp/fx/debleed_instance.h>

#include "golden.h"

#define BLOCK 128

static void render(float sr, float *out) {
  static OmxDebleedInstance a, c;
  omx_debleed_instance_init(&a, sr);
  omx_debleed_instance_init(&c, sr);
  uint32_t lcg = 0x1234567u;
  float l[BLOCK], r[BLOCK], t[BLOCK], oa[BLOCK], oc[BLOCK];
  for (int o = 0; o < OMX_FX_GOLDEN_FRAMES; o += BLOCK) {
    omx_debleed_instance_resolve(&a, 0, -12.0f, 1.5f, 9.0f, 0.8f, 0.2f, 10.0f, 1, 0, 0, 100.0f, 0);
    omx_debleed_instance_resolve(&c, 0, -12.0f, 1.5f, 9.0f, 0.8f, 0.2f, 10.0f, 0, 0, 0, 100.0f, 1);
    for (int i = 0; i < BLOCK; i++) {
      omx_fx_golden_stimulus(o + i, &lcg, &l[i], &r[i]);
      t[i] = l[i] + 0.3f * r[i];
    }
    const float *refs[1] = {r};
    omx_debleed_instance_run(&a, t, refs, 1u, oa, BLOCK);
    omx_debleed_instance_run(&c, t, refs, 1u, oc, BLOCK);
    for (int i = 0; i < BLOCK; i++) { out[2 * (o + i)] = oa[i]; out[2 * (o + i) + 1] = oc[i]; }
  }
}

int main(int argc, char **argv) { return omx_fx_golden_main(argc, argv, "debleed_instance", render); }
