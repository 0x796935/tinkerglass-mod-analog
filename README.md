# analog — ANALOG in the stock Select Aircraft menu

Adds an **ANALOG** row at the end of the stock list under middle button →
**Status** → **Switch** → **Select Aircraft**. Goggles 3, fw `01.00.1600`
(build 38460) only.

Pressing it:

1. writes `analog-enter`, then `menu.cmd` = `analog` in the analog dir
   (`/data/local/tmp/analog`, from `contract/device.json`); the analog radio
   daemon — a separate process, deployed on its own — takes over from there;
2. closes the stock menus the way a finished aircraft switch does.

The stock aircraft setter is not called, so there is no confirmation dialog
and no pairing attempt. All other rows behave as before. Without the daemon
running, the press only closes the menus.

## How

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
- If `menu.cmd` cannot be written, the menu stays open and the log says why.
- No `/system` or partition writes; the patched pages are read-only again
  afterwards.

## Build, test, try

```sh
./tg dev build --only=analog
pnpm test                     # includes test/aircraft_switch.test.ts
./tg dev push analog          # RAM install; a reboot undoes it
./tg logs --mod=analog         # expect "installed: ANALOG added to Select Aircraft"
```
