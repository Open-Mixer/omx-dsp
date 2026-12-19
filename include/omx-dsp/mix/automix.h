// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file automix.h
 * @brief Gain-sharing automix in groups: each member's share of one open microphone, in power.
 *
 * For each group G and each member i in role `auto`, with detected power `p_i`, weight `w_i` and the
 * group's floor `f`:
 *
 *     p'_i = max(p_i, f),     g_i = sqrt( w_i·p'_i / Σ_{j∈G, auto} w_j·p'_j ),   so   Σ g_i² = 1.
 *
 * The power form: two equal talkers sit at −3 dB each and the room stays one microphone loud when a
 * second person speaks (the amplitude form, `L_i / Σ L_j`, would give −6 dB each and drop the room
 * 3 dB). The weight is a power ratio (omx_automix_weight()), a side-chain sensitivity, never a level.
 *
 * The detector is a one-pole on the square of the member's contribution (its chain out × fader ×
 * mute, the legs' squares summed), asymmetric: the attack pole while `x²` is above the power, the
 * release pole while below, so a first syllable takes the group in about one attack time and the
 * gaps of speech do not modulate the room. A group is idle when every auto member's power is at or
 * below the floor: `hold` keeps every gain where it was (the last talker stays open), `share` puts
 * every member at `1/sqrt(N)`. Leaving idle needs no threshold.
 *
 * The share is read one block late across strips: each member's walk writes its power into a parity
 * slot, the driver forms each group's sum (omx_automix_sum_add()) from the other slot once before
 * the walk, and each member's gain (omx_automix_gain()) reads its own power from that slot too, so
 * the strip order and the worker split change no result. The gain is a factor of the fader
 * coefficient; this header adds no sample stage and delays nothing.
 *
 * `manual` is 1 and outside the sum, `mute` is 0 and outside the sum, `off` is not a member and is
 * never touched. While the group's override is on, a member whose override is set acts as `manual`
 * and every other member as `mute` (omx_automix_role()).
 *
 * Pure, allocation-free, no lock; the coefficient constructors call libm and run on the control
 * thread. Header-only. Not in all.h: include <omx-dsp/mix/automix.h>.
 */
#ifndef OMX_DSP_MIX_AUTOMIX_H
#define OMX_DSP_MIX_AUTOMIX_H

#include <math.h>
#include <stdint.h>

#include <omx-dsp/laws.h>
#include <omx-dsp/denormal.h>
#include <omx-dsp/onepole.h>

/** @brief A member's mode, and the role omx_automix_role() resolves: not a member, untouched (g = 1). */
#define OMX_AUTOMIX_OFF 0
/** @brief In the share. */
#define OMX_AUTOMIX_AUTO 1
/** @brief Unity, outside the sum. */
#define OMX_AUTOMIX_MANUAL 2
/** @brief Silent, outside the sum. */
#define OMX_AUTOMIX_MUTE 3

/** @brief A group's idle behaviour: every member keeps its last gain (the last talker stays open). */
#define OMX_AUTOMIX_IDLE_HOLD 0
/** @brief A group's idle behaviour: every auto member at `1/sqrt(N)`. */
#define OMX_AUTOMIX_IDLE_SHARE 1

/* The gain reading's floor, dB: what omx_automix_gain_db() answers for a gain of 0, is OMX_AUTOMIX_GAIN_DB_FLOOR.
 * It is declared once, in data/kernels/automix.json, and reaches this header through omx_contract.h's
 * omxdsp_definitions.h; this header holds no copy of it. */

/** @brief The detector's two poles at the running rate. */
struct omx_automix_poles {
  float attack;  /**< The pole while the square is above the power. */
  float release; /**< The pole while the square is at or below the power. */
};

/** @brief One group's sum over its auto members, formed once a block from the last block's powers. */
struct omx_automix_sum {
  float wp;         /**< Σ w_j·max(p_j, floor) over the auto members. */
  uint32_t members; /**< The auto members counted. */
  uint32_t live;    /**< The auto members whose power is above the floor; 0 is idle. */
};

/** @brief A group's readings over its auto members' gains: the total and the open microphones. */
struct omx_automix_reading {
  float g2;         /**< Σ g². */
  float g4;         /**< Σ g⁴. */
  uint32_t members; /**< The auto members counted. */
};

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "automix/poles"
/**
 * @brief The detector's poles: attack `attack_ms` and release `release_ms` at `sr`.
 * @param attack_ms The attack time constant, ms, positive.
 * @param release_ms The release time constant, ms, positive.
 * @param sr The live rate, Hz.
 * @return Both poles, from omx_pole_from_time_ms().
 * @pre `times-positive`.
 * @post `poles-in-range`.
 * @note Two `expf`. Thread-safe: pure.
 * @thread control
 */
static inline struct omx_automix_poles omx_automix_poles(float attack_ms, float release_ms, float sr) {
  OMX_PRE(attack_ms > 0.0f && release_ms > 0.0f, "times-positive");
  struct omx_automix_poles k;
  k.attack = omx_pole_from_time_ms(attack_ms, sr);
  k.release = omx_pole_from_time_ms(release_ms, sr);
  OMX_POST(k.attack >= 0.0f && k.attack < 1.0f && k.release >= 0.0f && k.release < 1.0f, "poles-in-range");
  return k;
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief A weight in dB as the power ratio the share multiplies: `10^(dB/10)`.
 * @param db The weight, dB.
 * @return The ratio, positive.
 * @note One `powf`. Thread-safe: pure.
 * @thread control
 */
static inline float omx_automix_weight(float db) { return powf(10.0f, db / 10.0f); }

/**
 * @brief A floor in dB (of power, dBFS) as the power the share counts at least: `10^(dB/10)`.
 * @param db The floor, dB.
 * @return The power.
 * @note One `powf`. Thread-safe: pure.
 * @thread control
 */
static inline float omx_automix_floor(float db) { return powf(10.0f, db / 10.0f); }

#define OMX_CONTRACT_STAGE "automix/detect"
/**
 * @brief Run the detector over one block of a member's contribution: `x² = (l² + r²)·scale`, a
 *        one-pole toward it on the attack pole while above the power, the release pole while not.
 * @param l The left (or only) leg, `n` samples; finite.
 * @param r The right leg, `n` samples, or NULL for one leg.
 * @param n The block length; 0 returns `p`.
 * @param scale The power factor the legs carry into the mix (the fader and mute squared), not negative.
 * @param k The poles.
 * @param p The power at the end of the last block; a non-finite or negative value reads as 0.
 * @return The power at the end of this block, flushed: 0 or at least OMX_FLUSH_THRESHOLD.
 * @pre `finite-in`, `scale-not-negative`.
 * @post `power-not-negative-not-denormal`.
 * @note Two multiplies, two adds and one compare a sample. Thread-safe: pure.
 * @thread audio
 */
static inline float omx_automix_detect(const float *l, const float *r, uint32_t n, float scale,
                                       const struct omx_automix_poles *k, float p) {
  OMX_PRE(omx_block_finite(l, n) && (r == NULL || omx_block_finite(r, n)), "finite-in");
  OMX_PRE(scale >= 0.0f, "scale-not-negative");
  float y = p >= 0.0f && p - p == 0.0f ? p : 0.0f;
  /* omx_onepole_toward()'s increment form, written out so the hot loop carries no per-sample contract */
  const float ka = 1.0f - k->attack, kr = 1.0f - k->release;
  if (r) {
    for (uint32_t i = 0; i < n; i++) {
      const float x2 = (l[i] * l[i] + r[i] * r[i]) * scale;
      y += (x2 > y ? ka : kr) * (x2 - y);
    }
  } else {
    for (uint32_t i = 0; i < n; i++) {
      const float x2 = l[i] * l[i] * scale;
      y += (x2 > y ? ka : kr) * (x2 - y);
    }
  }
  y = omx_flush(y);
  OMX_POST(y == 0.0f || y >= OMX_FLUSH_THRESHOLD, "power-not-negative-not-denormal");
  return y;
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief The detector over a block of digital silence without reading it: `p·release^n`, the
 *        decay of a member whose strip skipped its walk.
 * @param p The power at the end of the last block.
 * @param k The poles.
 * @param n The block length.
 * @return The power, flushed.
 * @note log2(n) multiplies. Thread-safe: pure.
 * @thread audio
 */
static inline float omx_automix_decay(float p, const struct omx_automix_poles *k, uint32_t n) {
  float f = 1.0f, b = k->release;
  for (uint32_t e = n; e; e >>= 1) {
    if (e & 1u) f *= b;
    b *= b;
  }
  return omx_flush(p * f);
}

/**
 * @brief The role a member plays this block: its mode, as the group's switch and override leave it.
 * @param mode The member's mode, OMX_AUTOMIX_OFF to OMX_AUTOMIX_MUTE; anything else reads as off.
 * @param group_on Non-zero while the group is on; off makes every member OMX_AUTOMIX_OFF.
 * @param group_override Non-zero while the group's override is on.
 * @param member_override Non-zero when the member is one the override keeps open.
 * @return The role, OMX_AUTOMIX_OFF to OMX_AUTOMIX_MUTE.
 * @note Thread-safe: pure.
 * @thread audio
 */
static inline int omx_automix_role(int mode, int group_on, int group_override, int member_override) {
  if (!group_on || mode < OMX_AUTOMIX_AUTO || mode > OMX_AUTOMIX_MUTE) return OMX_AUTOMIX_OFF;
  if (group_override) return member_override ? OMX_AUTOMIX_MANUAL : OMX_AUTOMIX_MUTE;
  return mode;
}

/**
 * @brief Clear a group's sum before the driver forms it.
 * @param s The sum.
 * @thread audio
 */
static inline void omx_automix_sum_clear(struct omx_automix_sum *s) {
  s->wp = 0.0f;
  s->members = 0u;
  s->live = 0u;
}

/**
 * @brief Count one auto member into its group's sum: `w·max(p, floor)`, and whether it is live.
 * @param s The group's sum.
 * @param p The member's power from the last block.
 * @param w The member's weight, omx_automix_weight().
 * @param floor_p The group's floor, omx_automix_floor().
 * @note Two compares, one multiply. Thread-safe on distinct sums.
 * @thread audio
 */
static inline void omx_automix_sum_add(struct omx_automix_sum *s, float p, float w, float floor_p) {
  s->wp += w * (p > floor_p ? p : floor_p);
  s->members++;
  s->live += p > floor_p;
}

#define OMX_CONTRACT_STAGE "automix/gain"
/**
 * @brief One member's automix gain this block, from its group's sum.
 * @param role The member's role, omx_automix_role().
 * @param s The group's sum over its auto members, from the last block's powers.
 * @param p The member's power from the last block (the slot the sum was formed from).
 * @param w The member's weight.
 * @param floor_p The group's floor.
 * @param idle OMX_AUTOMIX_IDLE_HOLD or OMX_AUTOMIX_IDLE_SHARE.
 * @param last The gain the member had last block, what `hold` keeps.
 * @return The amplitude gain, in [0, 1]: 1 off or manual, 0 mute, the share in auto.
 * @pre `sum-formed`: an auto member is counted in its sum.
 * @post `gain-in-unit-range`.
 * @note One divide and one `sqrtf` for an auto member. Thread-safe: pure.
 * @thread audio
 */
static inline float omx_automix_gain(int role, const struct omx_automix_sum *s, float p, float w, float floor_p, int idle,
                                     float last) {
  if (role == OMX_AUTOMIX_MUTE) return 0.0f;
  if (role != OMX_AUTOMIX_AUTO) return 1.0f;
  OMX_PRE(s->members > 0u && s->wp > 0.0f, "sum-formed");
  float g;
  if (s->live == 0u)
    g = idle == OMX_AUTOMIX_IDLE_SHARE ? 1.0f / sqrtf((float)s->members) : (last >= 0.0f && last <= 1.0f ? last : 1.0f);
  else {
    const float q = w * (p > floor_p ? p : floor_p) / s->wp;
    g = sqrtf(q < 1.0f ? q : 1.0f);
  }
  OMX_POST(g >= 0.0f && g <= 1.0f, "gain-in-unit-range");
  return g;
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief Count one auto member's gain into its group's reading.
 * @param r The reading, zeroed before the first member.
 * @param g The member's gain.
 * @thread audio
 */
static inline void omx_automix_reading_add(struct omx_automix_reading *r, float g) {
  const float g2 = g * g;
  r->g2 += g2;
  r->g4 += g2 * g2;
  r->members++;
}

/**
 * @brief The group total, `10·log10 Σ g²`, dB: 0 while the group shares.
 * @param r The reading.
 * @return dB; OMX_AUTOMIX_GAIN_DB_FLOOR for no gain.
 * @note One `log10f`. Thread-safe: pure.
 * @thread control
 */
static inline float omx_automix_total_db(const struct omx_automix_reading *r) {
  return r->g2 > 0.0f ? 10.0f * log10f(r->g2) : OMX_AUTOMIX_GAIN_DB_FLOOR;
}

/**
 * @brief The open microphones, `(Σ g²)² / Σ g⁴`: 1 for one talker, 2 for two equal ones, N idle in share.
 * @param r The reading.
 * @return The count, 0 for no gain. While the group shares Σ g² = 1, and this is the `1/Σ g⁴` of the spec.
 * @note Thread-safe: pure.
 * @thread control
 */
static inline float omx_automix_open_mics(const struct omx_automix_reading *r) {
  return r->g4 > 0.0f ? r->g2 * r->g2 / r->g4 : 0.0f;
}

/**
 * @brief A member's gain reading, `20·log10 g`, dB.
 * @param g The gain.
 * @return dB; OMX_AUTOMIX_GAIN_DB_FLOOR for 0.
 * @note One `log10f`. Thread-safe: pure.
 * @thread control
 */
static inline float omx_automix_gain_db(float g) {
  const float db = g > 0.0f ? 20.0f * log10f(g) : OMX_AUTOMIX_GAIN_DB_FLOOR;
  return db > OMX_AUTOMIX_GAIN_DB_FLOOR ? db : OMX_AUTOMIX_GAIN_DB_FLOOR;
}

#endif /* OMX_DSP_MIX_AUTOMIX_H */
