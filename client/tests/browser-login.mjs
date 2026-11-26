/** Bare-origin spectator entry against the actual native server; no injected credential. */
import { chromium } from "@playwright/test";
import { readFileSync, writeFileSync, statSync, mkdirSync } from "node:fs";
import { resolve, join } from "node:path";

const root = resolve(import.meta.dirname, "../..");
const out = resolve(
  process.env.AMB_TEST_OUTPUT || join(root, ".cache/client/login"),
);
const url = process.env.AMB_TEST_URL || "http://127.0.0.1:18080/";
const keyFile =
  process.env.AMB_TEST_KEY_FILE || join(root, ".runtime/keys/spectator.key");
if ((statSync(keyFile).mode & 0o777) !== 0o600)
  throw Error("Expected private mode0600 key file");
const credential = readFileSync(keyFile, "utf8").trim();
const redact = (value) => String(value).replaceAll(credential, "[credential]");
mkdirSync(out, { recursive: true });
const report = {
  kind: "Actual bare-URL spectator credential UI; no configured/injected credential or model calls",
  url,
  errors: [],
  checks: {},
  hello: { acceptedCredential: 0, rejectedCredential: 0 },
};
function require(value, message) {
  if (!value) throw Error(message);
}
function checkpoint(stage) {
  report.stage = stage;
  writeFileSync(
    join(out, "login-report.json"),
    JSON.stringify(report, null, 2),
  );
}
const center = (rect) => [rect[0] + rect[2] / 2, rect[1] + rect[3] / 2];
let browser, page;
try {
  browser = await chromium.launch({
    headless: true,
    args: [
      "--no-sandbox",
      "--enable-unsafe-swiftshader",
      "--use-angle=swiftshader",
    ],
  });
  page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
  page.on("pageerror", (error) => report.errors.push(redact(error.message)));
  page.on("console", (message) => {
    if (message.type() === "error") report.errors.push(redact(message.text()));
  });
  page.on("websocket", (socket) => {
    socket.on("framesent", ({ payload }) => {
      if (typeof payload !== "string") return;
      const value = JSON.parse(payload);
      if (value.t !== "hello") return;
      report.hello[
        value.key === credential ? "acceptedCredential" : "rejectedCredential"
      ] += 1;
    });
  });
  // Only layout diagnostics are enabled. Authentication still uses the rendered form.
  await page.addInitScript(() => {
    window.ambergris_config = { diagnostics: true };
  });
  const started = Date.now();
  await page.goto(url, { waitUntil: "domcontentloaded" });
  await page.waitForFunction(
    () => window.ambergris?.ui?.connection,
    undefined,
    { timeout: 90000 },
  );
  require(!(await page.evaluate(
    () => window.ambergris.connected,
  )), "Bare URL bypassed credential entry");
  require(report.hello.acceptedCredential + report.hello.rejectedCredential ===
    0, "Missing credential caused an automatic authentication attempt");
  await page.screenshot({ path: join(out, "spectator-entry.png") });
  checkpoint("entry");
  let entry = await page.evaluate(() => window.ambergris.ui.connection);
  await page.mouse.click(...center(entry.input));
  await page.keyboard.type("invalid-spectator-key");
  await page.waitForFunction(
    () => window.ambergris?.ui?.connection?.ready,
    undefined,
    { timeout: 15000 },
  );
  entry = await page.evaluate(() => window.ambergris.ui.connection);
  await page.mouse.click(...center(entry.connect));
  await page.waitForFunction(
    () => window.ambergris?.ui?.connection?.status.includes("not accepted"),
    undefined,
    { timeout: 15000 },
  );
  await page.waitForTimeout(2500);
  require(report.hello.rejectedCredential ===
    1, "Rejected key kept retrying automatically");
  entry = await page.evaluate(() => window.ambergris.ui.connection);
  await page.mouse.click(...center(entry.input));
  await page.keyboard.type(credential);
  await page.keyboard.press("Enter");
  await page.waitForFunction(
    () =>
      window.ambergris?.connected &&
      window.ambergris.entities > 300 &&
      window.ambergris.assets > 15 &&
      window.ambergris.groups > 0 &&
      window.ambergris.loading.neutral + window.ambergris.loading.measured ===
        0,
    undefined,
    { timeout: 90000 },
  );
  report.joinedMs = Date.now() - started;
  require(report.hello.acceptedCredential ===
    1, "Typed credential did not authenticate exactly once");
  report.stats = await page.evaluate(() => window.ambergris);
  checkpoint("authenticated");
  // Select a resident by clicking where the client draws it. A panel or a
  // nearer object can cover one resident, so try each until one is selected.
  await page.waitForFunction(
    () =>
      window.ambergris.ui.objects?.some(
        (object) => object.name === "Embodied resident",
      ),
    undefined,
    { timeout: 15000 },
  );
  // Residents walk, so read fresh points before each try and accept any resident.
  let picked = false;
  for (let attempt = 0; attempt < 12 && !picked; attempt++) {
    const residents = await page.evaluate(() =>
      window.ambergris.ui.objects.filter(
        (object) =>
          object.name === "Embodied resident" &&
          object.point[0] > 340 &&
          object.point[0] < 1080 &&
          object.point[1] > 120 &&
          object.point[1] < 830,
      ),
    );
    if (residents.length === 0) {
      await page.waitForTimeout(1000);
      continue;
    }
    const resident = residents[attempt % residents.length];
    await page.mouse.click(...resident.point);
    picked = await page
      .waitForFunction(
        (handles) => handles.includes(window.ambergris.selected),
        residents.map((other) => other.handle),
        { timeout: 4000 },
      )
      .then(() => true)
      .catch(() => false);
  }
  require(picked, "No resident could be selected by clicking it");
  await page.waitForFunction(
    () => window.ambergris.inspection_ready,
    undefined,
    { timeout: 15000 },
  );
  const follow = await page.evaluate(() =>
    window.ambergris.ui.controls.find(
      (control) => control.kind === "button" && control.text === "Follow",
    ),
  );
  require(follow, "Actual object follow control is absent");
  await page.mouse.click(...center(follow.rect));
  await page.waitForFunction(
    () => window.ambergris?.following && window.ambergris.inspection_ready,
    undefined,
    { timeout: 15000 },
  );
  await page.screenshot({ path: join(out, "spectator-connected.png") });
  report.stats = await page.evaluate(() => window.ambergris);
  const button = (text) =>
    page.evaluate(
      (text) =>
        window.ambergris.ui.controls.find(
          (control) => control.kind === "button" && control.text === text,
        ),
      text,
    );
  await page.mouse.click(...center((await button("Free camera")).rect));
  await page.waitForFunction(
    () => window.ambergris.following === "",
    undefined,
    { timeout: 15000 },
  );
  await page.mouse.click(...center((await button("Home")).rect));
  require(!JSON.stringify(report).includes(credential) &&
    !page
      .url()
      .includes(credential), "Credential leaked into diagnostic report or URL");
  report.checks = {
    entry: true,
    noDefaultHandshake: true,
    rejectedKeyCorrection: true,
    loadedActualAssets: true,
    follow: true,
    inspect: true,
    freeCamera: true,
    home: true,
  };
  require(report.errors.length === 0, "Browser reported errors");
  report.status = "passed";
  checkpoint("completed");
  console.log(
    JSON.stringify({
      status: report.status,
      errors: report.errors,
      evidence: join(out, "login-report.json"),
    }),
  );
} catch (error) {
  report.status = "failed";
  report.problem = redact(error);
  checkpoint("failed");
  console.error(report.problem);
  process.exitCode = 1;
} finally {
  if (browser) await browser.close();
}
