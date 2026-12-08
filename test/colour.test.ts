// The analog decoder's colour killer on synthetic NTSC and PAL signals over the FM phase stream: a burst of 0.35x
// to 0.55x of nominal (what the link leaves of an FPV camera's burst) must give colour on every line of
// the picture, and no burst must stay grey, with or without noise. Fine detail next to it must survive the colour filter.
// Run: pnpm test (or tsx --test mods/analog/test/colour.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = mkdtempSync(join(tmpdir(), "tg-colour-"));

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-std=gnu11",
    "-o", join(BIN, "colour_test"), join(DIR, "colour_test.c"), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("a weak burst is colour on the whole picture, no burst stays grey", () => {
  const r = spawnSync(join(BIN, "colour_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
