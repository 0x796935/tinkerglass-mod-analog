# Line and field sync at the edge of range

What was measured for the settings `sync_flywheel` and `hold_lost_lines` (2026-12-11). Offline only: none of it has
been seen on the goggles yet.

## The problem

The decoder took any line sync more than 0.78 of a line after the last one, and any field sync 180 lines after the
last. On our weak recordings (20 MHz, all four antennas, about -87 dB) the bad fields come every sixth field or so
(102 ms, a Wi-Fi router's beacons): one burst of noise gave a field sync in the middle of a field, and the rest of the
field went to the wrong rows; noise pulses accepted as line syncs moved lines sideways.

## The flywheel

- Line: once locked, a sync is taken only within 1 us of where the line period puts it, and moves the line start
  only 15 % of its error (the period learns at 1 % after a lock, then over some hundred lines). In noise, where pulses
  land in that window now and then and unevenly, nothing moves (below half of the recent lines with a pulse). Another
  phase is taken after 6 pulses as wide as a line sync agree on it, 3 lines apart at most (18 for half a line off:
  the vertical interval's pulses).
- Field: a field length is a whole number of half lines; two in a row of the same length lock it. Then a field sync
  is taken only within 1.5 lines of the prediction, and a missing one is replaced by it; a field sync in noise comes
  late or early by up to a line, so the phase follows only clean ones agreeing on another half line. Another phase is
  taken after 2 (clean signal) or 3 field syncs a field apart, or at once when the line phase was taken anew.
- The slicer's level is learnt only from lines whose sync was found.

## How it was measured

Recordings replayed through this mod's own code on a PC (mrc4, offset, the decoder, field_calm), and a synthetic
NTSC/PAL FM signal on four antennas at the levels of our recordings, with Rayleigh fading, shadowing, dropouts, Wi-Fi
like bursts, transmitter restarts and radio pauses, whose timing is known exactly. For a recording, the camera's line
grid comes from folding the whole clip at candidate periods (a crystal: straight over a second). A line is bad when
its start is more than 8 samples (about 6 pixels) off the grid or it is drawn in the wrong row; a field is bad with
more than 10 bad lines.

| Clip | Bad fields before → after | Lines in a wrong row | Lines off by > 8 samples | Jitter, samples rms |
|---|---|---|---|---|
| weak1 (33 fields) | 23 → 0 | 16.4 % → 0 | 9.5 % → 0 | 2.64 → 1.19 |
| weak2 (34 fields) | 12 → 0 | 23.8 % → 0 | 10.0 % → 0 | 2.20 → 1.06 |
| synthetic dropouts 0.3-100 ms | 33 → 0 | 12.0 % → 0 | 7.7 % → 0 | |
| synthetic Wi-Fi like bursts | 155 → 4 | 42.7 % → 0.6 % | 28 % → 0.2 % | |
| synthetic flight at the edge | 166 → 0 | 50 % → 0 | 31 % → 0 | |
| synthetic, five transmitter restarts | 49 → 10 | | | |
| synthetic PAL flight | 166 → 10 | | | |

The "synced" share in the logs barely changes (30/35 and 26/36 before and after): it is the noise squelch, not the
sync. Cost: 7-40 % fewer calls of the sync separator's slow path, 1-4 % more lines decoded (lines the old decoder lost
in broken fields); estimated well under 1 % of one core, not measured on the goggles.

Independent of the setting, two fixes in `view.c`: the field parity's votes start again when the flywheel locks onto
a new field phase (they took up to 24 fields to turn), and fields that passed in a radio pause are counted (after a
20 ms pause the parity was wrong for 11 fields).

## Lost lines

`hold_lost_lines`: a line whose noise runs from end to end (`line_noise` 15) shows the frame before's, up to two frames
in a row, however many such lines there are; field_calm otherwise holds only short bursts. Fields with a dropout:
15.2 → 20.4 dB PSNR against the clean picture (synthetic dropouts).
