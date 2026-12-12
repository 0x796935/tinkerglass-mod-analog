// The HUD look page on the host: its rows come from analog's mod.json, each change is saved at once, and the
// preview follows the settings (the HUD's pixels move when the side changes, and go when it is off).
// Run: pnpm test (or tsx --test mods/analog/test/hud_look.test.ts)
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";
import { settingsText } from "../../../host/core/src/plan.ts";
import { validateManifest } from "../../../host/core/src/mod/manifest.ts";
import type { BundleMod } from "../../../host/core/src/bundle.ts";

const { after, before, test } = linuxC;

const REPO = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const TMP = tmpDir("tg-hud-look-");
const BIN = join(TMP, "hud_look");

before(() => {
  execFileSync("cc", [
    "-DTG_HOST", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation", "-std=gnu11",
    "-I", join(REPO, "device/sdk"), "-I", join(REPO, "device/runtime/common"), "-I", join(REPO, "device/lib/ui"),
    "-o", BIN, join(REPO, "mods/analog/hud_look.c"), join(REPO, "mods/analog/view/settings.c"),
    join(REPO, "device/lib/ui/ui.c"), join(REPO, "device/lib/ui/draw.c"), join(REPO, "device/runtime/common/tgc.c"),
    "-lm", "-lpthread",
  ], { stdio: "inherit" });
});
after(() => rmSync(TMP, { recursive: true, force: true }));

/** Run the page with these keys; the saved analog.conf and the frames (P6 PPM). */
function run(keys: string, conf = ""): { conf: string; frames: Buffer[] } {
  const root = mkdtempSync(join(TMP, "root-"));
  const ver = join(root, "vendor/tinkerglass/v1");
  mkdirSync(ver, { recursive: true });
  symlinkSync("v1", join(root, "vendor/tinkerglass/current"));
  for (const d of ["config", "run/display", "log"]) mkdirSync(join(root, "data/tinkerglass", d), { recursive: true });
  const manifest = validateManifest(JSON.parse(readFileSync(join(REPO, "mods/analog/mod.json"), "utf8")));
  writeFileSync(join(ver, "settings"), settingsText([{ manifest, files: [] } as BundleMod]));
  const confPath = join(root, "data/tinkerglass/config/analog.conf");
  if (conf) writeFileSync(confPath, conf);
  const dump = join(root, "frames");
  mkdirSync(dump);
  execFileSync(BIN, {
    env: { ...process.env, TG_ROOT: root, TG_UI_KEYS: keys, TG_UI_DUMP: join(dump, "f-%03d.ppm"),
      TG_UI_FONTS: join(REPO, "device/lib/ui/font") },
    timeout: 20000,
  });
  const frames = readdirSync(dump).sort().map((f) => readFileSync(join(dump, f)));
  return { conf: existsSync(confPath) ? readFileSync(confPath, "utf8") : "", frames };
}

/** The bounding box of bright pixels in the preview's lower part (where the bar goes; the caption and the centred
 * "HUD off" are above it), in screen pixels. */
function hudBox(ppm: Buffer): { x0: number; x1: number; y0: number; y1: number } | null {
  const head = ppm.toString("latin1", 0, 32).match(/^P6\s+(\d+)\s+(\d+)\s+255\s/)!;
  const w = Number(head[1]), off = head[0].length;
  const BOX_X = 340 + (1240 - 960) / 2, BOX_Y = 150;
  let box: { x0: number; x1: number; y0: number; y1: number } | null = null;
  for (let y = BOX_Y + 320; y < BOX_Y + 540; y++) {
    for (let x = BOX_X; x < BOX_X + 960; x++) {
      const i = off + (y * w + x) * 3, r = ppm[i], g = ppm[i + 1], b = ppm[i + 2];
      if (Math.max(r, g, b) < 0x80) continue;   // the screen and the picture area are darker
      box = box ? { x0: Math.min(box.x0, x), x1: Math.max(box.x1, x), y0: Math.min(box.y0, y), y1: Math.max(box.y1, y) }
        : { x0: x, x1: x, y0: y, y1: y };
    }
  }
  return box;
}

// The preview is the screen at half size from (480, 150): the HUD's 1240..1664 x 972..1044 (Medium, right) is at
// 1100..1312 x 636..672 there, Left's 256..680 at 608..820.
test("the defaults: the HUD at the picture's bottom right", () => {
  const r = run("BACK");
  assert.equal(r.conf, "", "nothing changed, nothing saved");
  const b = hudBox(r.frames.at(-1)!);
  assert.ok(b, "the HUD is in the preview");
  assert.ok(b.x0 >= 1100 && b.x1 < 1312 && b.y0 >= 636 && b.y1 < 672, JSON.stringify(b));
});

test("Right on the first row: Left, saved and shown on the left", () => {
  const r = run("RIGHT,BACK");
  assert.match(r.conf, /^hud_side=Left$/m);
  const b = hudBox(r.frames.at(-1)!);
  assert.ok(b && b.x0 >= 608 && b.x1 < 820 && b.y0 >= 636 && b.y1 < 672, JSON.stringify(b));
});

test("Left wraps round to Off: the preview has no HUD", () => {
  const r = run("LEFT,BACK");
  assert.match(r.conf, /^hud_side=Off$/m);
  assert.equal(hudBox(r.frames.at(-1)!), null);
});

test("each row saves its own key, and the others stay", () => {
  const r = run("DOWN,RIGHT,DOWN,RIGHT,DOWN,RIGHT,DOWN,LEFT,BACK", "antennas=Best one\n");
  assert.match(r.conf, /^antennas=Best one$/m);
  assert.match(r.conf, /^hud_layout=Side middle$/m);
  assert.match(r.conf, /^hud_font=Clean sans$/m);
  assert.match(r.conf, /^hud_size=Large$/m);
  assert.match(r.conf, /^hud_color=Violet$/m);
});
