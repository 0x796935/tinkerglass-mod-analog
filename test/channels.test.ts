// The analog channel matrix & picker on the host: tg_ui reads keys from $TG_UI_KEYS,
// the analog dir lives under a temporary $TG_ROOT, and the assertions read back the
// command file and remembered channel.
// Run: pnpm test (or tsx --test mods/analog/test/channels.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, utimesSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const CONTRACT = JSON.parse(readFileSync(join(REPO, "contract/device.json"), "utf8"));
const { analog_dir: DATA, log: LOG, run: RUN, config: CONFIG } = CONTRACT.paths;
const FRESH_MIN: number = CONTRACT.limits.analog_search_fresh_min;
const POPUP_DIR = dirname(CONTRACT.files.popup as string);
const TMP = tmpDir("tg-channels-");
const BIN = join(TMP, "channels");

before(() => {
  execFileSync("cc", [
    "-DTG_HOST", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    "-Wl,--wrap=tgc_mono_ms", join(REPO, "mods/analog/test/late_clock.c"),
    "-o", BIN, join(REPO, "mods/analog/channels.c"), join(REPO, "device/lib/ui/ui.c"),
    join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"), "-lm", "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(TMP, { recursive: true, force: true }));

const SCAN =
  "# band ch freq nf rms est_dbm hit\n" +
  "R 5 5806 0x1e 12.34 -62 1\n" +
  "E 1 5705 0x22 4.00 -87 0\n" +
  "B 3 5771 0x20 9.87 -70 1\n" +
  "R 5 5806 0x1e 11.00 -64 1\n";

function root(opts: { conf?: string; status?: string; scan?: string | null; scanAgeMin?: number; setting?: string } = {}): string {
  const r = mkdtempSync(join(TMP, "root-"));
  const dir = join(r, DATA);
  mkdirSync(join(r, LOG), { recursive: true });
  mkdirSync(join(r, RUN, POPUP_DIR), { recursive: true });
  mkdirSync(dir, { recursive: true });
  if (opts.conf !== null) writeFileSync(join(dir, "analog.conf"), opts.conf ?? "mode=0\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\ntheme=Ember\n");
  if (opts.status) writeFileSync(join(dir, "analog.status"), opts.status);
  if (opts.scan !== null && opts.scan !== undefined) {
    writeFileSync(join(dir, "scan-results.txt"), opts.scan);
    const then = new Date(Date.now() - (opts.scanAgeMin ?? 0) * 60000);
    utimesSync(join(dir, "scan-results.txt"), then, then);
  }
  if (opts.setting) {
    mkdirSync(join(r, CONFIG), { recursive: true });
    writeFileSync(join(r, CONFIG, "analog.conf"), opts.setting);
  }
  return r;
}

function run(r: string, keys: string, args: string[] = [], text?: string): void {
  const p = spawnSync(BIN, args, {
    env: { ...process.env, TG_ROOT: r, TG_UI_KEYS: keys, TG_UI_FONTS: join(REPO, "device/lib/ui/font"), ...(text ? { TG_UI_TEXT: text } : {}) },
    encoding: "utf8", timeout: 20000,
  });
  assert.equal(p.status, 0, `channels failed:\n${p.stdout ?? ""}${p.stderr ?? ""}`);
}

const start = (r: string, keys: string): Promise<number | null> => new Promise((done) => {
  spawn(BIN, [], { env: { ...process.env, TG_ROOT: r, TG_UI_KEYS: keys, TG_UI_FONTS: join(REPO, "device/lib/ui/font") }, stdio: "ignore" })
    .on("exit", done);
});

const cmd = (r: string) => (existsSync(join(r, DATA, "analog.cmd"))
  ? readFileSync(join(r, DATA, "analog.cmd"), "utf8") : "");
const conf = (r: string) => readFileSync(join(r, DATA, "analog.conf"), "utf8");

const STATUS = (link = 0) => `link=${link}\nsignal_db=-90\nframes=42\nuptime_s=7\ndie=Sparrow2-USB3-5G\nair_model=Sparrow2-Internal-SDR\nair_sw=s2-ap-hook-b4\nair_hw=Sparrow2-RXDFE\nscan_mask=0\n`;

const ON_AIR = "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n";
const LAST_B3 = "mode=0\nlocked=1\nband=B\nchannel=2\nfreq_mhz=5771\nscan_bands=0\n";

// Navigate from R5 (col 4) to Search tab: 5x LEFT enters rail, 2x DOWN selects Search, OK enters Search content
const TO_SEARCH_FROM_R5 = "LEFT,LEFT,LEFT,LEFT,LEFT,DOWN,DOWN,OK";

test("OK on open tunes the remembered channel immediately without scanning", () => {
  const r = root({ status: STATUS(), scan: null });
  run(r, "OK");   // starts directly on R5 in the Matrix
  assert.equal(cmd(r), "set-mode analog band R ch 5 freq 5806\n");
  const c = conf(r);
  assert.match(c, /^mode=1$/m);
  assert.match(c, /^locked=1$/m);
  assert.match(c, /^band=R$/m);
  assert.match(c, /^channel=4$/m);
  assert.match(c, /^freq_mhz=5806$/m);
  assert.match(c, /^theme=Ember$/m);
});

test("matrix navigation picks any band and channel directly without a scan", () => {
  const r = root({ status: STATUS(), scan: null });
  // From R5 (row 0, col 4): DOWN -> F5, LEFT -> F4 (5800 MHz), OK -> tune
  run(r, "DOWN,LEFT,OK");
  assert.equal(cmd(r), "set-mode analog band F ch 4 freq 5800\n");
  assert.match(conf(r), /^band=F$/m);
  assert.match(conf(r), /^channel=3$/m);
  assert.match(conf(r), /^freq_mhz=5800$/m);
});

test("top bar quick-tune tunes the remembered channel, ignores OK when none is remembered, and band toggle switches to More 5", () => {
  const r = root({ conf: LAST_B3, status: STATUS(), scan: null });
  // Starts on B3 (row 3, col 2). Go up to top bar (4x UP -> top0 = last), OK tunes B3
  run(r, "UP,UP,UP,UP,OK");
  assert.equal(cmd(r), "set-mode analog band B ch 3 freq 5771\n");

  // No remembered channel: top-left card must not tune R1 on OK
  const empty = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: null });
  run(empty, "UP,OK,EXIT");
  assert.equal(cmd(empty), "");

  const r2 = root({ status: STATUS(), scan: null });
  // Starts on R5 (row 0, col 4). UP -> top0, RIGHT -> top1 (Main 5), OK -> More 5, DOWN -> L5 (5493 MHz), OK -> tune
  run(r2, "UP,RIGHT,OK,DOWN,OK");
  assert.equal(cmd(r2), "set-mode analog band L ch 5 freq 5493\n");
});

test("armed refuses tuning from matrix and searching from Search tab", () => {
  const r = root({ status: STATUS(1), scan: SCAN });
  writeFileSync(join(r, DATA, "flying"), "");
  run(r, `OK,${TO_SEARCH_FROM_R5},OK,EXIT`);
  assert.equal(cmd(r), "");
});

test("analog with a picture: Search tab needs a second OK, and leaving re-sends the mode", () => {
  const r = root({ conf: ON_AIR, status: STATUS(1), scan: SCAN });
  run(r, `${TO_SEARCH_FROM_R5},OK,OK,EXIT`);
  assert.equal(cmd(r), "search all\nset-mode analog band R ch 5 freq 5806\n");
});

test("with a picture, one OK on Search only asks for confirmation", () => {
  const r = root({ conf: ON_AIR, status: STATUS(1), scan: SCAN });
  run(r, `${TO_SEARCH_FROM_R5},OK,EXIT`);
  assert.equal(cmd(r), "");
});

test("the question stays although the list itself paused the picture", async () => {
  const r = root({ conf: ON_AIR, status: `state=viewing\n${STATUS(1)}`, scan: SCAN });
  const p = start(r, `${TO_SEARCH_FROM_R5},OK,EXIT`);
  for (let i = 0; i < 500 && !existsSync(join(r, DATA, "list.lock")); i++) await new Promise((f) => setTimeout(f, 10));
  writeFileSync(join(r, DATA, "analog.status"), "state=paused\nlink=0\n");
  assert.equal(await p, 0);
  assert.equal(cmd(r), "");
});

test("a conf that does not fit is left as it is", () => {
  const big = `mode=0\nband=R\nchannel=4\nfreq_mhz=5806\nlocked=0\nx=${"y".repeat(17000)}\n`;
  const r = root({ conf: big, status: STATUS(), scan: SCAN });
  run(r, "OK,EXIT");
  assert.equal(conf(r), big);
});

test("digital mode: Search fires at the first OK and restores digital on exit", () => {
  const r = root({ status: STATUS(1), scan: SCAN });
  run(r, `${TO_SEARCH_FROM_R5},OK,EXIT`);
  assert.equal(cmd(r), "search all\nset-mode digital\n");
});

test("opening never forces a scan by default even on first entry with no results", () => {
  const r = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: null });
  run(r, "EXIT");
  assert.equal(cmd(r), "");
});

test("--entry-search waits out an external search and restores digital on exit", () => {
  const r = root({ status: STATUS(), scan: null });
  run(r, "EXIT", ["--entry-search"]);
  assert.equal(cmd(r), "set-mode digital\n");
});

test("BACK during --entry-search declines and restores digital", () => {
  const r = root({ status: STATUS(), scan: null });
  run(r, "BACK", ["--entry-search"]);
  assert.equal(cmd(r), "set-mode digital\n");
});

test("search_on_open=1 searches when analog has no picture and scan is stale, never over a picture", () => {
  const on = "search_on_open=1\n";
  const stale = root({ conf: ON_AIR, status: STATUS(0), scan: SCAN, scanAgeMin: FRESH_MIN + 1, setting: on });
  run(stale, "EXIT");
  assert.equal(cmd(stale), "search all\nset-mode analog band R ch 5 freq 5806\n");
  const fresh = root({ conf: ON_AIR, status: STATUS(0), scan: SCAN, scanAgeMin: FRESH_MIN - 1, setting: on });
  run(fresh, "EXIT");
  assert.equal(cmd(fresh), "");
  const live = root({ conf: ON_AIR, status: STATUS(1), scan: SCAN, scanAgeMin: 600, setting: on });
  run(live, "EXIT");
  assert.equal(cmd(live), "");
});

test("opening never searches while an O4 aircraft is armed, even with search_on_open=1", () => {
  const r = root({ conf: ON_AIR, status: STATUS(0), scan: SCAN, scanAgeMin: 600, setting: "search_on_open=1\n" });
  writeFileSync(join(r, DATA, "flying"), "");
  run(r, "EXIT");
  assert.equal(cmd(r), "");
});

function screens(file: string): string[][] {
  return readFileSync(file, "utf8").split(/^(?=screen\t)/m).map((b) => b.trim().split("\n"));
}

type Row = { label: string; detail: string; tag: string; selected: boolean };
const rows = (screen: string[]): Row[] => screen.filter((l) => l.startsWith("item")).map((l) => l.split("\t"))
  .map((i) => ({ label: i[2], detail: i[4], tag: i[5], selected: i.at(-1) === "*" }));

test("Detected tab lists video hits strongest-first and tunes on OK", () => {
  const r = root({ conf: ON_AIR, scan: SCAN });
  const text = join(r, "ui.txt");
  // From R5 (col 4): 5x LEFT -> rail, DOWN -> Detected, OK -> enter Detected, DOWN -> B3, OK -> tune B3
  run(r, "LEFT,LEFT,LEFT,LEFT,LEFT,DOWN,OK,DOWN,OK", [], text);
  const before = screens(text).at(-1)!;
  const items = rows(before);
  assert.deepEqual(items.map((i) => i.label), ["DETECTED CHANNELS", "R5  ·  5806 MHz", "B3  ·  5771 MHz", "All scanned channels"]);
  assert.equal(items[1].tag, "on air");
  assert.equal(items[2].selected, true);
  assert.equal(cmd(r), "set-mode analog band B ch 3 freq 5771\n");
});
