// The analog picture's scaler on the host: flat colours stay exact, the two fields line up, nothing is
// written outside the picture, and a noisy sync does not change which field is which.
// Run: pnpm test (or tsx --test mods/analog/test/picture.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = mkdtempSync(join(tmpdir(), "tg-picture-"));

before(() => {
  execFileSync("cc", [
    "-O2", "-Wall", "-Wextra", "-std=gnu11",
    "-o", join(BIN, "picture_test"), join(DIR, "picture_test.c"), "-lm",
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("color burst amplitude tracks its measured phasor at low deviation", () => {
  const exe = join(BIN, "burst_gain_test");
  execFileSync("cc", ["-O3", "-std=gnu11", join(DIR, "burst_gain_test.c"), "-lm", "-o", exe]);
  execFileSync(exe);
});

test("field to picture", () => {
  const r = spawnSync(join(BIN, "picture_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
