// Sparrow2 CP 4-antenna MRC + 2 KiB phase LUT + 20 MHz stride-4 LPF.
// Run: pnpm test (or tsx --test mods/analog/test/cp_mrc4.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = mkdtempSync(join(tmpdir(), "tg-cp-mrc4-"));

before(() => {
  execFileSync("cc", ["-O2", "-Wall", "-Wextra", "-std=gnu11",
    "-o", join(BIN, "cp_mrc4_test"), join(DIR, "cp_mrc4_test.c"), "-lm"], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("cp_mrc4: 2 KiB LUT accuracy, +6 dB 4-antenna gain, weak-antenna immunity, stride-4 LPF", () => {
  const r = spawnSync(join(BIN, "cp_mrc4_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
