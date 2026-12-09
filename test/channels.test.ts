// The analog channel list on the host: tg_ui reads keys from $TG_UI_KEYS,
// the analog dir lives under a temporary $TG_ROOT, and the assertions read
// back the command file and the remembered channel.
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

const SCAN = // the daemon's two layouts: est_dbm and hit are the last two columns
  "# band ch freq nf rms est_dbm hit\n" +
  "R 5 5806 0x1e 12.34 -62 1\n" +
  "E 1 5705 0x22 4.00 -87 0\n" +
  "B 3 5771 0x20 9.87 -70 1\n" +
  "R 5 5806 0x1e 11.00 -64 1\n";   // a repeated channel replaces its row

function root(opts: { conf?: string; status?: string; scan?: string | null; scanAgeMin?: number; setting?: string } = {}): string {
  const r = mkdtempSync(join(TMP, "root-"));
  const dir = join(r, DATA);
  mkdirSync(join(r, LOG), { recursive: true });
  mkdirSync(join(r, RUN, POPUP_DIR), { recursive: true });   // the list is a popup (core.display's)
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

// the daemon's real status file: link, signal_db, frames… — no mode
const STATUS = (link = 0) => `link=${link}\nsignal_db=-90\nframes=42\nuptime_s=7\ndie=Sparrow2-USB3-5G\nair_model=Sparrow2-Internal-SDR\nair_sw=s2-ap-hook-b4\nair_hw=Sparrow2-RXDFE\nscan_mask=0\n`;

test("OK on a channel tunes it, remembers it and closes", () => {
  const r = root({ status: STATUS(), scan: SCAN });
  run(r, "DOWN,OK");   // R5 5806 is the strongest row, right below the search
  assert.equal(cmd(r), "set-mode analog band R ch 5 freq 5806\n");
  const c = conf(r);
  assert.match(c, /^mode=1$/m);
  assert.match(c, /^locked=1$/m);
  assert.match(c, /^band=R$/m);
  assert.match(c, /^channel=4$/m);
  assert.match(c, /^freq_mhz=5806$/m);
  assert.match(c, /^theme=Ember$/m);   // keys we do not know pass through
});

test("armed refuses the lock and the search", () => {
  const r = root({ status: STATUS(1), scan: SCAN });
  writeFileSync(join(r, DATA, "flying"), "");   // an O4 aircraft is, says the UI
  run(r, "OK,DOWN,OK,EXIT");
  assert.equal(cmd(r), "");   // nothing is ever sent while armed
});

test("analog with a picture: a search needs a second OK, and leaving re-sends the mode", () => {
  // the conf's mode is the analog state (the status has no mode); link says a picture is on air
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n",
    status: STATUS(1), scan: SCAN });
  run(r, "OK,OK,EXIT");   // the page opens on SEARCH AGAIN
  assert.equal(cmd(r), "search all\nset-mode analog band R ch 5 freq 5806\n");
});

test("with a picture, one OK on the search only asks", () => {
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n", status: STATUS(1), scan: SCAN });
  run(r, "OK,EXIT");
  assert.equal(cmd(r), "");
});

test("the question stays although the list itself paused the picture", async () => {
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n",
    status: `state=viewing\n${STATUS(1)}`, scan: SCAN });
  const p = start(r, "OK,EXIT");
  // the list has seen the picture once it takes its lock, and then waits for the plane
  for (let i = 0; i < 500 && !existsSync(join(r, DATA, "list.lock")); i++) await new Promise((f) => setTimeout(f, 10));
  writeFileSync(join(r, DATA, "analog.status"), "state=paused\nlink=0\n");
  assert.equal(await p, 0);
  assert.equal(cmd(r), "");
});

test("armed: the first entry does not search by itself", () => {
  const r = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: null });
  writeFileSync(join(r, DATA, "flying"), "");
  run(r, "EXIT");
  assert.equal(cmd(r), "");
});

test("a conf that does not fit is left as it is, and the list says so", () => {
  const big = `mode=0\nband=R\nchannel=4\nfreq_mhz=5806\nlocked=0\nx=${"y".repeat(17000)}\n`;
  const r = root({ conf: big, status: STATUS(), scan: SCAN });
  run(r, "DOWN,OK,EXIT");
  assert.equal(conf(r), big);
});

test("digital, link or not: SEARCH AGAIN fires at the first OK", () => {
  const r = root({ status: STATUS(1), scan: SCAN });   // conf is digital: no picture to drop
  run(r, "OK,EXIT");
  assert.equal(cmd(r), "search all\nset-mode digital\n");
});

test("the first entry searches on its own, and leaving re-sends digital", () => {
  const r = root({ conf: "mode=0\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=1\nlocked=0\n",
    status: STATUS(), scan: null });
  run(r, "EXIT");   // nothing remembered, no results: the search starts (common, per scan_bands), the wait is aborted
  assert.equal(cmd(r), "search common\nset-mode digital\n");
});

test("--entry-search waits out a search the entry already requested, without a second one", () => {
  const r = root({ status: STATUS(), scan: null });
  run(r, "EXIT", ["--entry-search"]);   // entry.c wrote "search …"; leaving re-sends digital
  assert.equal(cmd(r), "set-mode digital\n");
});

test("BACK during the entry's search declines the entry, and the mode is re-sent", () => {
  const r = root({ status: STATUS(), scan: null });
  run(r, "BACK", ["--entry-search"]);   // the wait aborts, the app closes without a list
  assert.equal(cmd(r), "set-mode digital\n");
});

// the console's page: what the last screen before a key says, one block per frame (tg_ui_pane's TG_UI_TEXT)
function screens(file: string): string[][] {
  return readFileSync(file, "utf8").split(/^(?=screen\t)/m).map((b) => b.trim().split("\n"));
}

type Row = { label: string; detail: string; tag: string; selected: boolean };
const rows = (screen: string[]): Row[] => screen.filter((l) => l.startsWith("item")).map((l) => l.split("\t"))
  .map((i) => ({ label: i[2], detail: i[4], tag: i[5], selected: i.at(-1) === "*" }));
const labels = (screen: string[]) => rows(screen).map((i) => i.label);

const ON_AIR = "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n";
const LAST_B3 = "mode=0\nlocked=1\nband=B\nchannel=2\nfreq_mhz=5771\nscan_bands=0\n";

test("a console page: the search first and focused, the channels with video strongest first, the rest on request", () => {
  const r = root({ conf: ON_AIR, scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "EXIT", [], text);
  const last = screens(text).at(-1)!;
  assert.equal(last[0], "screen\tAnalog channels\t\t1");
  assert.deepEqual(last.filter((l) => l.startsWith("live")).map((l) => l.split("\t").slice(1, 3)), [["Mode", "Analog"], ["Channel", "R5"]]);
  const items = rows(last);
  assert.deepEqual(items.map((i) => i.label), ["Search again", "CHANNELS", "R5  ·  5806 MHz", "B3  ·  5771 MHz", "All channels"]);
  assert.equal(items[0].selected, true, "the page opens on the search, however many channels there are");
  assert.equal(items[2].tag, "on air");
  assert.equal(items[2].detail, "Video  ·  -64 dBm");   // the repeated row's
  assert.equal(items[4].detail, "1 more  ·  no video");
});

test("OK on All channels adds the channels without video after the others and puts the cursor on the first of them", () => {
  const r = root({ conf: ON_AIR, scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "DOWN,DOWN,DOWN,DOWN,OK,EXIT", [], text);
  const last = screens(text).at(-1)!;
  const items = rows(last);
  assert.deepEqual(items.map((i) => i.label), ["Search again", "CHANNELS", "R5  ·  5806 MHz", "B3  ·  5771 MHz", "E1  ·  5705 MHz"]);
  assert.equal(items[4].detail, "No video  ·  -87 dBm");
  assert.deepEqual(items.map((i) => i.selected), [false, false, false, false, true]);
  assert.equal(cmd(r), "");
});

test("a remembered channel without video comes first, a hit keeps its place", () => {
  const r = root({ conf: "mode=0\nlocked=1\nband=E\nchannel=0\nfreq_mhz=5705\nscan_bands=0\n", scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "EXIT", [], text);
  const items = rows(screens(text).at(-1)!);
  assert.deepEqual(items.map((i) => i.label), ["Search again", "CHANNELS", "E1  ·  5705 MHz", "R5  ·  5806 MHz", "B3  ·  5771 MHz"]);
  assert.equal(items[2].tag, "last");
  assert.equal(items[2].detail, "No video  ·  -87 dBm");
  const hit = root({ conf: LAST_B3, scan: SCAN });
  run(hit, "EXIT", [], join(hit, "ui.txt"));
  assert.deepEqual(labels(screens(join(hit, "ui.txt")).at(-1)!).slice(2, 5), ["R5  ·  5806 MHz", "B3  ·  5771 MHz", "All channels"]);
  assert.equal(rows(screens(join(hit, "ui.txt")).at(-1)!)[3].tag, "last");
});

test("a remembered channel that the last search did not list is still there", () => {
  const r = root({ conf: "mode=0\nlocked=1\nband=F\nchannel=1\nfreq_mhz=5760\nscan_bands=0\n", scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "DOWN,OK,EXIT", [], text);
  const items = rows(screens(text).at(-1)!);
  assert.deepEqual(items.slice(2, 3).map((i) => [i.label, i.detail, i.tag]), [["F2  ·  5760 MHz", "Not in the last search", "last"]]);
  assert.equal(cmd(r), "set-mode analog band F ch 2 freq 5760\n");
  assert.match(conf(r), /^freq_mhz=5760$/m);
});

test("results without any video: a note, the remembered channel, and the rest behind All channels", () => {
  const none = "R 5 5806 0x1e 1.00 -90 0\nE 1 5705 0x22 4.00 -87 0\n";
  const r = root({ conf: "mode=0\nlocked=0\n", scan: none, scanAgeMin: 0 });
  const text = join(r, "ui.txt");
  run(r, "EXIT", [], text);
  assert.equal(cmd(r), "");   // O4 mode: no search by itself
  const items = rows(screens(text).at(-1)!);
  assert.deepEqual(items.map((i) => i.label), ["Search again", "No video found", "All channels"]);
  assert.equal(items[2].detail, "2 more  ·  no video");
});

test("no results at all: the page says so and has only the search", () => {
  const r = root({ conf: "mode=0\nlocked=0\n", scan: null, setting: "search_on_open=0\n" });
  const text = join(r, "ui.txt");
  run(r, "EXIT", [], text);
  assert.deepEqual(labels(screens(text).at(-1)!), ["Search", "No channels yet"]);
});

test("a picture on air: the search row says that it stops the picture", () => {
  const r = root({ conf: ON_AIR, status: STATUS(1), scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "EXIT", [], text);
  assert.equal(rows(screens(text).at(-1)!)[0].detail, "Stops the picture  ·  about 10 s");
});

const searches = (r: string) => cmd(r).startsWith("search");

test("opening searches by itself when the last search is older than the contract's limit, and not before", () => {
  const stale = root({ conf: ON_AIR, status: STATUS(0), scan: SCAN, scanAgeMin: FRESH_MIN + 1 });
  run(stale, "EXIT");
  assert.equal(cmd(stale), "search all\nset-mode analog band R ch 5 freq 5806\n");
  const fresh = root({ conf: ON_AIR, status: STATUS(0), scan: SCAN, scanAgeMin: FRESH_MIN - 1 });
  run(fresh, "EXIT");
  assert.equal(cmd(fresh), "");
});

test("opening never searches over a picture on air, however old the results", () => {
  const r = root({ conf: ON_AIR, status: STATUS(1), scan: SCAN, scanAgeMin: 600 });
  run(r, "EXIT");
  assert.equal(cmd(r), "");
  const nothing = root({ conf: ON_AIR, status: STATUS(1), scan: null });
  run(nothing, "EXIT");
  assert.equal(cmd(nothing), "");
});

test("analog without a picture is searched on open when the last search found no video", () => {
  const r = root({ conf: ON_AIR, status: STATUS(0), scan: "R 5 5806 0x1e 1.00 -90 0\n", scanAgeMin: 0 });
  run(r, "EXIT");
  assert.equal(cmd(r), "search all\nset-mode analog band R ch 5 freq 5806\n");
});

test("O4 mode: only the very first entry searches by itself, an O4 aircraft may be linked", () => {
  // the O4 link is not visible here (analog.status is the analog radio's), and a search drops it
  const stale = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: SCAN, scanAgeMin: 600 });
  run(stale, "EXIT");
  assert.equal(cmd(stale), "");
  const none = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: "R 5 5806 0x1e 1.00 -90 0\n", scanAgeMin: 0 });
  run(none, "EXIT");
  assert.equal(cmd(none), "");
  const first = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: null });
  run(first, "EXIT");
  assert.equal(cmd(first), "search all\nset-mode digital\n");
});

test("opening never searches while an O4 aircraft is armed", () => {
  const r = root({ conf: ON_AIR, status: STATUS(0), scan: SCAN, scanAgeMin: 600 });
  writeFileSync(join(r, DATA, "flying"), "");
  run(r, "EXIT");
  assert.equal(cmd(r), "");
});

test("search_on_open off: only the very first entry searches by itself", () => {
  const off = "search_on_open=0\n";
  const stale = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: SCAN, scanAgeMin: 600, setting: off });
  run(stale, "EXIT");
  assert.equal(searches(stale), false, "old results do not start one");
  const first = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: null, setting: off });
  run(first, "EXIT");
  assert.equal(searches(first), true, "nothing remembered and no results does");
  const remembered = root({ conf: LAST_B3, status: STATUS(), scan: null, setting: off });
  run(remembered, "EXIT");
  assert.equal(searches(remembered), false);
});

test("after a search the cursor stays on it: another is one OK away", () => {
  const r = root({ conf: "mode=0\nlocked=0\n", status: STATUS(), scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "OK,EXIT", [], text);   // the radio does not answer: the wait runs out and shows the list again
  assert.equal(cmd(r), "search all\nset-mode digital\n");
  const last = screens(text).at(-1)!;
  assert.equal(rows(last)[0].selected, true);
  assert.equal(rows(last).filter((i) => i.selected).length, 1);
});

test("digital: the remembered channel is the last one, and a refusal shows in the head", () => {
  const r = root({ conf: LAST_B3, scan: SCAN });
  writeFileSync(join(r, DATA, "flying"), "");
  const text = join(r, "ui.txt");
  run(r, "DOWN,DOWN,OK,EXIT", [], text);
  const all = screens(text);
  const before = all.at(-2)!, after = all.at(-1)!;
  assert.ok(before.some((l) => l.startsWith("item") && l.includes("B3  ·  5771 MHz") && l.split("\t")[5] === "last" && l.endsWith("\t*")));
  assert.equal(after[0], "screen\tAnalog channels\tRefused: O4 armed\t1");
  assert.equal(cmd(r), "");
});
