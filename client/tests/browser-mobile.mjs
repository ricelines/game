/** Touch emulation against a running seeded world. Physical Safari is a separate check. */
import assert from "node:assert/strict";
import { readFileSync, statSync } from "node:fs";
import { chromium, devices } from "@playwright/test";

const url = process.env.AMB_TEST_URL || "http://127.0.0.1:18080/";
const keyPath = process.env.AMB_TEST_KEY_FILE || ".runtime/keys/spectator.key";
assert.equal(statSync(keyPath).mode & 0o777, 0o600);
const key = readFileSync(keyPath, "utf8").trim();
const browser = await chromium.launch({
  executablePath: process.env.AMB_CHROMIUM,
  args: [
    "--no-sandbox",
    "--enable-unsafe-swiftshader",
    "--use-angle=swiftshader",
  ],
});
try {
  const page = await browser.newPage({ ...devices["iPhone 13"] });
  page.setDefaultTimeout(60000);
  await page.addInitScript(() => {
    window.ambergris_config = { diagnostics: true };
  });
  await page.goto(url);
  await page.waitForFunction(() => window.ambergris?.ui.connection);
  const ui = () => page.evaluate(() => window.ambergris.ui);
  const tapRect = ([x, y, w, h]) => page.touchscreen.tap(x + w / 2, y + h / 2);
  const tapButton = async (name) => {
    const button = await page.waitForFunction(
      (name) => window.ambergris.ui.controls.find((b) => b.text === name),
      name,
    );
    await tapRect((await button.jsonValue()).rect);
  };
  const start = await ui();
  assert.deepEqual(start.graphics, {
    scale: 0.65,
    shadows: false,
    antialiasing: false,
  });
  assert.equal(start.viewport[0], Math.trunc(page.viewportSize().width * 0.65));
  await tapRect(start.connection.input);
  await page.keyboard.insertText(key);
  await page.waitForFunction(() => window.ambergris.ui.connection.ready);
  await tapRect((await ui()).connection.connect);
  await page.waitForFunction(
    () => window.ambergris.connected && window.ambergris.groups > 0,
  );

  const cdp = await page.context().newCDPSession(page);
  const touch = (type, points) =>
    cdp.send("Input.dispatchTouchEvent", {
      type,
      touchPoints: points.map(([id, x, y]) => ({ id, x, y })),
    });
  const before = (await ui()).camera;
  await touch("touchStart", [[0, 100, 160]]);
  await touch("touchMove", [[0, 150, 170]]);
  await touch("touchEnd", []);
  await page.waitForFunction(
    (yaw) => window.ambergris.ui.camera.yaw < yaw - 0.1,
    before.yaw,
  );
  await touch("touchStart", [
    [0, 100, 190],
    [1, 200, 190],
  ]);
  await touch("touchMove", [
    [0, 80, 230],
    [1, 240, 230],
  ]);
  await touch("touchEnd", []);
  await page.waitForFunction((before) => {
    const camera = window.ambergris.ui.camera;
    return (
      camera.distance < before.distance * 0.8 &&
      camera.target.some((v, i) => Math.abs(v - before.target[i]) > 0.1)
    );
  }, before);
  assert.equal(await page.evaluate(() => window.ambergris.selected), "");
  await tapButton("Camera");
  await tapButton("Home");
  await page.waitForFunction(() => window.ambergris.ui.camera.distance === 28);
  const objects = (await ui()).objects.filter(
    ({ point: [x, y] }) => x > 24 && x < 365 && y > 100 && y < 520,
  );
  assert.ok(objects.length);
  for (const object of objects.slice(0, 10)) {
    await page.touchscreen.tap(...object.point);
    if (
      await page
        .waitForFunction(() => window.ambergris.inspection_ready, null, {
          timeout: 3000,
        })
        .then(
          () => true,
          () => false,
        )
    )
      break;
  }
  assert.ok(await page.evaluate(() => window.ambergris.inspection_ready));
  await tapButton("×");
  await page.setViewportSize({ width: 664, height: 390 });
  await page.waitForFunction(
    () => window.ambergris.ui.viewport[0] > window.ambergris.ui.viewport[1],
  );
  await tapButton("Camera");
  await tapButton("Graphics");
  await page.waitForFunction(() =>
    window.ambergris.ui.controls.some((b) => b.text === "Done"),
  );
  // Evict ordinary network cache entries. Recovery should still use the saved bundles.
  await page.waitForFunction(async () => {
    const cache = await caches.open("ambergris-game-bundles");
    return (await cache.keys()).length === 2;
  });
  await cdp.send("Network.clearBrowserCache");
  let bundleRequests = 0;
  await page
    .context()
    .route(/\/build\/[^/]+\/index\.(?:wasm|pck)$/, (route) => {
      bundleRequests += 1;
      return route.abort();
    });
  await page.evaluate(() =>
    document
      .querySelector("canvas")
      .getContext("webgl2")
      .getExtension("WEBGL_lose_context")
      .loseContext(),
  );
  await page.getByRole("button", { name: "Reopen world" }).tap();
  await page.waitForFunction(
    () =>
      window.ambergris?.ui.connection &&
      window.ambergris.ui.graphics.scale === 0.5,
  );
  assert.equal((await ui()).graphics.shadows, false);
  const files = await page.evaluate(() =>
    performance
      .getEntriesByType("resource")
      .filter((entry) => /\.(wasm|pck)$/.test(entry.name))
      .map(({ decodedBodySize, name, workerStart }) => ({
        workerStart,
        decodedBodySize,
        name,
      })),
  );
  assert.equal(bundleRequests, 0);
  assert.equal(files.length, 2);
  for (const file of files) {
    assert.ok(new URL(file.name).pathname.startsWith("/build/"));
    assert.ok(file.workerStart > 0);
    assert.ok(file.decodedBodySize > 0);
  }
  console.log(
    "Mobile browser checks passed (Chromium touch emulation, software WebGL).",
  );
} finally {
  await browser.close();
}
