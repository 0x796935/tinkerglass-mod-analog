// Two antennas' phase bytes combined on the goggles (view/pair.c) against one, on a simulated FM signal
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { linuxC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { test } = linuxC;
const DIR = resolve(dirname(fileURLToPath(import.meta.url)));
const BIN = tmpDir("tg-combine-");

test("two antennas combined on the goggles: 3 dB with equal ones, nothing lost without the second", () => {
  const bin = join(BIN, "pair_test");
  execFileSync("cc", ["-O2", "-Wall", "-Wextra", "-std=gnu11", "-o", bin, join(DIR, "pair_test.c"), join(DIR, "../view/pair.c"), "-lm"], { stdio: "inherit" });
  const r = spawnSync(bin, { encoding: "utf8", timeout: 120000 });
  assert.equal(r.status, 0, r.stdout + r.stderr);
  assert.match(r.stdout, /pair: ok/);
});


// The hook's two-phase loops are ARM assembly (iq_pack.h): built for ARM and run in qemu-arm, where both are installed
const haveArm = ["arm-none-eabi-gcc", "qemu-arm"].every((t) => spawnSync("sh", ["-c", `command -v ${t}`]).status === 0);
test("the hook's two-phase loops in ARM assembly give the bytes of their C", { skip: haveArm ? false : "needs arm-none-eabi-gcc and qemu-arm" }, () => {
  const bin = join(BIN, "ph8x2_asm");
  execFileSync("arm-none-eabi-gcc", ["-march=armv7-a", "-mthumb", "-mfloat-abi=soft", "-O2", "-ffreestanding", "-nostdlib", "-nostartfiles",
    "-static", "-o", bin, join(DIR, "ph8x2_asm.c"), "-lgcc"], { stdio: "inherit" });
  const r = spawnSync("qemu-arm", [bin], { encoding: "utf8", timeout: 60000 });
  assert.equal(r.status, 0, "assembly and C differ");
});
