# analog — ANALOG in the stock Select Aircraft menu, and the channel list

Adds an **ANALOG** row at the end of the stock list under middle button →
**Status** → **Switch** → **Select Aircraft**, and an **Analog Channel** entry
in the More menu that opens the channel list. Goggles 3, fw `01.00.1600`
(build 38460) only.

The analog radio itself is not part of this mod: `s2_sdr_daemon` (deployed on
its own, the OpenDJI world) receives. This side writes its command files in
the analog dir (`/data/local/tmp/analog`, from `contract/device.json`) and
shows its results.

## Select Aircraft → ANALOG

The press writes `analog-enter`, then `menu.cmd` = `analog` in the analog dir
and closes the stock menus the way a finished aircraft switch does. A worker
inside the UI consumes the two files (the flag only counts for 5 s) and
decides:

| State | What happens |
|---|---|
| `armed=1` in `analog.status` | nothing (refused, logged) |
| already analog (the conf's `mode=1`) | the channel list opens, cursor on the remembered channel |
| a channel is remembered | it is tuned at once: one `set-mode analog …` line, no UI at all |
| nothing remembered yet | `search all` (or `common`, per `scan_bands`) and the channel list opens, waiting out the search with a seconds counter |

The stock aircraft setter is not called, so there is no confirmation dialog
and no pairing attempt. All other rows behave as before. Without the radio
running, the press only closes the menus and the files say so.

The radio's `analog.status` carries no mode (it writes `link`, `armed`,
`signal_db`, `frames`, `sync`, …): the conf's `mode` is the UI's own record of what
it switched, and "on air" for the search guard is the conf's mode together
with `link`. The daemon reads `analog.conf` at startup and returns to the
remembered channel itself (OpenDJI-demod `524f432`), so a radio restart no
longer comes up digital.

Leaving analog is the mirror gesture: choosing a real aircraft in
Select Aircraft runs the stock switch and marks the radio to go digital
(`analog-leave`, consumed by the entry worker; the conf's mode returns
to 0). A lost marker only means the next ANALOG press re-tunes.

## The channel list (Analog Channel in More)

`scan-results.txt` from the last search, sorted by strength; one **OK tunes a
channel, remembers it** (`mode`, `band`, `channel`, `freq_mhz`, `locked=1` in
`analog.conf`, other keys pass through) **and closes** — the picture is only
visible with the list closed. The cursor starts on the remembered channel;
its row is tagged `LOCKED` while analog is on, `LAST` while digital.

A search is always deliberate (a search drops the picture for about 10 s):

- it starts by itself only on the very first entry: nothing remembered, not
  analog, no results yet (`search all`, or `common` per `scan_bands`);
- otherwise it needs OK on **SEARCH AGAIN**, and a second OK within 5 s
  while a picture is on air;
- `armed=1` in `analog.status` refuses the entry switch, a search and a lock;
- leaving after a search without locking re-sends the current mode
  (`set-mode digital`, or the remembered channel), so the radio is never
  left parked on a scan frequency.

The channel list follows the plan: the whole scan table sorted by strength,
the hits bright and the noise rows dimmed (a `dim` flag added to the
toolkit's list items, so any list can mix strong and weak rows).

## Files in the analog dir

| File | Who writes | What |
|---|---|---|
| `analog.cmd` | this mod | appended actions: `set-mode analog band R ch 5 freq 5806`, `set-mode digital`, `search all\|common`; rotated to `.1` at 64 KiB |
| `analog.conf` | this mod | `key=value`, atomic: the remembered channel |
| `analog-enter`, `menu.cmd` | the preload | the Select Aircraft ANALOG press |
| `analog-leave` | the preload | an aircraft was chosen: the entry worker sends `set-mode digital` and sets the conf's mode to 0 |
| `analog.status` | the radio | `link`, `armed`, `signal_db`, `frames`, `sync` (hsync confidence, for the no-signal card), `uptime_s`, `die`, `air_*`, `scan_mask` — no mode |
| `scan-results.txt` | the radio | `band ch freq nf rms [rms3 pk2 pk3] est_dbm hit` |

## How the ANALOG row works

The class map is in [`RE-aircraft-switch.md`](RE-aircraft-switch.md). Three
pointers in `libew_gls.so` are replaced from a late thread:

| Pointer | Replacement |
|---|---|
| `DuStatusMenuUavSwitchItemMenuDataSource` vtable slot 11, `Size` | stock count + 1 |
| same vtable, slot 12, `At` | the extra index returns a copy of a stock tile titled ANALOG, without a picture |
| GOT entry of `DuStatusMenuUavSwitchDataSource_OnSetToSetUavType` | the ANALOG index runs our action, the rest goes to the stock setter |

## Safety

- **Build-gated** to 38460. In addition each pointer must equal the exported
  symbol expected in that place; otherwise nothing is patched.
- If the tile looks different than expected, the stock list is shown unchanged.
- If `analog.cmd` cannot be written, the menu stays open and the log says why.
- No `/system` or partition writes; the patched pages are read-only again
  afterwards.
- The channel list never touches RF itself; armed always refuses.

## Build, test, try

```sh
./tg dev build --only=analog
pnpm test                     # aircraft_switch + channels host tests
./tg dev push analog          # RAM install; a reboot undoes it
./tg logs --mod=analog        # expect "installed: ANALOG added to Select Aircraft"
./tg dev open analog          # the channel list, as a menu tap starts it
```

## The picture (`view/`)

`analog_view` receives and shows the video: samples from the goggles' own radio, FM and NTSC/PAL
decoding, and the picture on the video plane below the stock UI. The map of its threads and files is
at the top of `view/view.c`. It is started by hand for now, and needs the receive hook in the radio.

The video decoder (`fm_cvbs_demod.c`, `fm_cvbs_demod.h`) and the sample format (`iq_pack.h`) come from
[OpenDJI](https://github.com/LAP87/OpenDJI) by LAP87 and contributors, under the MIT licence
(`view/LICENSE.OpenDJI`). Thank you!
