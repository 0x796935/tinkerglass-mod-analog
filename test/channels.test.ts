// The analog channel list on the host: tg_ui reads keys from $TG_UI_KEYS,
// the analog dir lives under a temporary $TG_ROOT, and the assertions read
// back the command file and the remembered channel.
// Run: pnpm test (or tsx --test mods/analog/test/channels.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const CONTRACT = JSON.parse(readFileSync(join(REPO, "contract/device.json"), "utf8"));
const { analog_dir: DATA, log: LOG, run: RUN } = CONTRACT.paths;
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

function root(opts: { conf?: string; status?: string; scan?: string | null } = {}): string {
  const r = mkdtempSync(join(TMP, "root-"));
  const dir = join(r, DATA);
  mkdirSync(join(r, LOG), { recursive: true });
  mkdirSync(join(r, RUN, POPUP_DIR), { recursive: true });   // the list is a popup (core.display's)
  mkdirSync(dir, { recursive: true });
  if (opts.conf !== null) writeFileSync(join(dir, "analog.conf"), opts.conf ?? "mode=0\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\ntheme=Ember\n");
  if (opts.status) writeFileSync(join(dir, "analog.status"), opts.status);
  if (opts.scan !== null && opts.scan !== undefined) writeFileSync(join(dir, "scan-results.txt"), opts.scan);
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

test("OK on the remembered row tunes it, remembers it and closes", () => {
  const r = root({ status: STATUS(), scan: SCAN });
  run(r, "OK");   // R5 5806 is the strongest row and the remembered one: the cursor starts there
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
  run(r, "OK,UP,OK,EXIT");
  assert.equal(cmd(r), "");   // nothing is ever sent while armed
});

test("analog with a picture: a search needs a second OK, and leaving re-sends the mode", () => {
  // the conf's mode is the analog state (the status has no mode); link says a picture is on air
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n",
    status: STATUS(1), scan: SCAN });
  run(r, "UP,OK,OK,EXIT");   // SEARCH AGAIN is right above the first channel
  assert.equal(cmd(r), "search all\nset-mode analog band R ch 5 freq 5806\n");
});

test("with a picture, one OK on the search only asks", () => {
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n", status: STATUS(1), scan: SCAN });
  run(r, "UP,OK,EXIT");
  assert.equal(cmd(r), "");
});

test("the question stays although the list itself paused the picture", async () => {
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n",
    status: `state=viewing\n${STATUS(1)}`, scan: SCAN });
  const p = start(r, "UP,OK,EXIT");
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
  run(r, "UP,OK,EXIT");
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

test("a console page: the search, the channels strongest first, the one on air marked and focused", () => {
  const r = root({ conf: "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\nscan_bands=0\n", scan: SCAN });
  const text = join(r, "ui.txt");
  run(r, "EXIT", [], text);
  const last = screens(text).at(-1)!;
  assert.equal(last[0], "screen\tAnalog channels\t\t1");
  assert.deepEqual(last.filter((l) => l.startsWith("live")).map((l) => l.split("\t").slice(1, 3)), [["Mode", "Analog"], ["Channel", "R5"]]);
  const items = last.filter((l) => l.startsWith("item")).map((l) => l.split("\t"));
  assert.deepEqual(items.map((i) => i[2]), ["Search again", "CHANNELS", "R5  ·  5806 MHz", "B3  ·  5771 MHz", "E1  ·  5705 MHz"]);
  assert.equal(items[2][5], "on air");
  assert.equal(items[2][4], "Video  ·  -64 dBm");   // the repeated row's
  assert.equal(items[2].at(-1), "*");
  assert.equal(items[4][4], "No video  ·  -87 dBm");
});

test("digital: the remembered channel is the last one, and a refusal shows in the head", () => {
  const r = root({ conf: "mode=0\nlocked=1\nband=B\nchannel=2\nfreq_mhz=5771\nscan_bands=0\n", scan: SCAN });
  writeFileSync(join(r, DATA, "flying"), "");
  const text = join(r, "ui.txt");
  run(r, "OK,EXIT", [], text);
  const all = screens(text);
  const before = all.at(-2)!, after = all.at(-1)!;
  assert.ok(before.some((l) => l.startsWith("item") && l.includes("B3  ·  5771 MHz") && l.split("\t")[5] === "last" && l.endsWith("\t*")));
  assert.equal(after[0], "screen\tAnalog channels\tRefused: O4 armed\t1");
  assert.equal(cmd(r), "");
});
