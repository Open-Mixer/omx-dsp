<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> -->
# The meter view door: the view law as a shared object

The meter view law (`include/omx-dsp/mix/meter_view.h`) is how a surface draws a meter it has
already read: the peak marker that takes a louder fill at once and falls by elapsed time, and the
clip word that stays lit until it is cleared. It is header-only, every function `static inline`, so a
C program compiles it in and a program in another language has no symbol to call.

Zynthian draws OpenMixer plugin panels in Tk, from Python (Open-Mixer/zynthian-ui#93 stage 2). Its
ruling (zynthian-ui `docs/ui-look-tk-widgets.md`, section 6, Q6) is that the marker and the clip word
come from this law through ctypes, never re-implemented in Python, and that no meter is drawn from a raw
reading. This page specifies the door it calls (Open-Mixer/omx-dsp#200).

## What ships

One shared object, `libomx-dsp-view.so.0` (its soname), installed in the library directory. It is built
from `door/omxdsp_meter_view_door.c`, which compiles the header and nothing else, with the same
`-ffp-contract=off` as every consumer, so the door's marker is the inline law's to the bit.

It exports four symbols and no other (a version script, `door/omx-dsp-view.map`, node `OMXDSP_VIEW_0`):

```c
size_t omxdsp_meter_view_size(void);
double omxdsp_meter_view_step(struct omx_meter_view *v, double fill, double dt_s,
                              double fall_db_per_s, double floor_db);
bool   omxdsp_meter_view_clip(struct omx_meter_view *v, bool clip);
void   omxdsp_meter_view_clip_clear(struct omx_meter_view *v);
```

- `omxdsp_meter_view_step`, `omxdsp_meter_view_clip` and `omxdsp_meter_view_clip_clear` are
  `omx_meter_view_step()`, `omx_meter_view_clip()` and `omx_meter_view_clip_clear()`, with the same
  arguments and results. The header documents them.
- `omxdsp_meter_view_size` is `sizeof(struct omx_meter_view)`. The caller allocates at least that
  many bytes, zeroed (an empty marker, no clip), one block per drawn meter, and never reads them. The
  struct can then grow without a new soname. A caller whose own picture of the struct is larger than
  the door's size refuses the door.
- The fall and the floor are arguments, not baked in. The declared fall is `METER_VIEW
  fallDbPerSecond` of `data/primitives/meter.json`, which the omx-dsp contract package installs. A
  caller reads it there and does not type it.

The door is the law only. It reads no meter, holds no state of its own and takes no lock. Calls on
disjoint states are safe from any thread.

## Packages

- RPM: `omx-dsp-view`, `%{_libdir}/libomx-dsp-view.so.0`.
- Deb: `libomx-dsp-view0` (Multi-Arch: same), `usr/lib/<triplet>/libomx-dsp-view.so.0`.

No development symlink and no header ship: nothing links the door at build time. A C program includes
the header and compiles the law in. Zynthian's adapter (`zyngine/zynthian_meter_view.py`) loads
`libomx-dsp-view.so.0` by name, or the path in `ZYNTHIAN_OMX_METER_VIEW`.

The soname changes only when one of the four signatures, or the meaning of one, changes. A new symbol
is a new version node. The struct growing is not a change, because of `omxdsp_meter_view_size`.

## What holds it

`make view-door-test` (in `make test` and `make check-package`) loads the built object with `dlopen()`
by its path, as ctypes does, and resolves each symbol with `dlsym()`. Then:

- **The size** is `sizeof(struct omx_meter_view)`.
- **The exports** are the four symbols and nothing else (`nm -D --defined-only`). **The soname** is
  `libomx-dsp-view.so.0` (`readelf -d`).
- **The law** reads `vectors/meter-view.json`, the file the suite's `mix_meter_view` arm reads.
  - The `held` cases: each read's fill and elapsed time go through the door, and the marker it
    returns must be the file's, within 1e-12.
  - The `fall` cases: full scale, then each draw tick's elapsed time over the live fill.
  - The `clip` case: the word at every tick.
  - The file's `law` must be the declared numbers.

`make view-door-sabotage` builds the door wrong and the test must fail on each build:

- `per-change`: the marker falls only when the fill changes;
- `clip`: the clip word is not sticky;
- `args`: the fall and the floor are swapped at the door;
- `export`: a fifth symbol is exported;
- `soname`: the soname has the wrong major.

The real build is the control.
