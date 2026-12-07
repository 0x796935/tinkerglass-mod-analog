// The analog entry decision table on the host: decide() over text buffers,
// exactly as the worker reads the files on the goggles.
// Run: pnpm test (or tsx --test mods/analog/test/entry.test.ts)
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { linuxC } from "../../../host/testing.ts";
import { fileURLToPath } from "node:url";

const { after, before, test } = linuxC;

const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = mkdtempSync(join(tmpdir(), "tg-entry-"));

before(() => {
  execFileSync("cc", [
    "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-std=gnu11",
    "-I", join(DIR, "../../../device/sdk"),
    "-o", join(BIN, "entry_test"), join(DIR, "entry_test.c"),
  ], { stdio: "inherit" });
});
after(() => rmSync(BIN, { recursive: true, force: true }));

test("freshness, armed, the entry table, and the tune command", () => {
  const r = spawnSync(join(BIN, "entry_test"), { encoding: "utf8" });
  assert.equal(r.status, 0, `the C test failed:\n${r.stdout ?? ""}${r.stderr ?? ""}`);
});
