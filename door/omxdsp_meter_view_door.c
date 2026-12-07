// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * libomxdsp-view.so.0, the meter view door (docs/meter-view-door.md): the view law of omx_meter_view.h as plain
 * symbols, for a caller that cannot compile the header in (Zynthian's Tk panel, through ctypes). Each function is the
 * header's, with its arguments and its result; the caller owns the state, omxdsp_meter_view_size() bytes, zeroed.
 * The version script (omxdsp-view.map) exports these four and nothing else.
 */
#include <stdbool.h>
#include <stddef.h>

#include <omxdsp/mix/omx_meter_view.h>

/* Built with -fvisibility=hidden: these four are the only symbols given default visibility, and the version script
 * names the same four. */
#define OMXDSP_VIEW_API __attribute__((visibility("default")))

OMXDSP_VIEW_API size_t omxdsp_meter_view_size(void);
OMXDSP_VIEW_API double omxdsp_meter_view_step(struct omx_meter_view *v, double fill, double dt_s, double fall_db_per_s, double floor_db);
OMXDSP_VIEW_API bool omxdsp_meter_view_clip(struct omx_meter_view *v, bool clip);
OMXDSP_VIEW_API void omxdsp_meter_view_clip_clear(struct omx_meter_view *v);

OMXDSP_VIEW_API size_t omxdsp_meter_view_size(void) {
  return sizeof(struct omx_meter_view);
}

OMXDSP_VIEW_API double omxdsp_meter_view_step(struct omx_meter_view *v, double fill, double dt_s, double fall_db_per_s, double floor_db) {
  return omx_meter_view_step(v, fill, dt_s, fall_db_per_s, floor_db);
}

OMXDSP_VIEW_API bool omxdsp_meter_view_clip(struct omx_meter_view *v, bool clip) {
  return omx_meter_view_clip(v, clip);
}

OMXDSP_VIEW_API void omxdsp_meter_view_clip_clear(struct omx_meter_view *v) {
  omx_meter_view_clip_clear(v);
}
