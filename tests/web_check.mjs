// Browser check of the trace page at 375, 1024 and 1280 px with Verdana forced.
// Usage: node tests/web_check.mjs [screenshot-dir]   (COBBLEREST_ROOT overrides the source root)
import { chromium } from "playwright";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const root = process.env.COBBLEREST_ROOT || path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const shots = process.argv[2];
const url = pathToFileURL(path.join(root, "web", "index.html")).href;
const browser = await chromium.launch({ args: ["--use-angle=swiftshader", "--enable-unsafe-swiftshader"] });
let failed = 0;
const check = (ok, what) => {
  if (!ok) failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${what}`);
};

async function ink(page, id) {
  return page.evaluate((id) => {
    const c = document.getElementById(id);
    const d = c.getContext("2d").getImageData(0, 0, c.width, c.height).data;
    let n = 0;
    for (let i = 0; i < d.length; i += 4) if (d[i + 3] > 0 && (d[i] < 200 || d[i + 1] < 200)) n++;
    return n;
  }, id);
}

for (const width of [375, 1024, 1280]) {
  const page = await browser.newPage({ viewport: { width, height: 900 } });
  const errors = [];
  page.on("pageerror", (e) => errors.push(String(e)));
  page.on("console", (m) => { if (m.type() === "error") errors.push(m.text()); });
  await page.goto(url);
  await page.addStyleTag({ content: "*{font-family:Verdana,sans-serif !important}" });
  await page.evaluate(() => window.dispatchEvent(new Event("resize")));
  const scenarios = await page.locator("#scenario option").evaluateAll((o) => o.map((x) => x.value));
  check(scenarios.length === 8, `${width}px: eight recorded traces`);
  for (const s of scenarios) {
    await page.getByLabel("Scenario").selectOption(s);
    for (const win of ["0", "40"]) {
      await page.getByLabel("Window").selectOption(win);
      const overflow = await page.evaluate(() => document.documentElement.scrollWidth - window.innerWidth);
      check(overflow <= 0, `${width}px ${s} window ${win}: no horizontal overflow (${overflow})`);
      check((await ink(page, "gantt")) > 300, `${width}px ${s} window ${win}: Gantt chart drawn`);
    }
    check((await ink(page, "rta-chart")) > 100, `${width}px ${s}: response-time chart drawn`);
    const rows = await page.locator("#rta tbody tr").count();
    check(rows > 0, `${width}px ${s}: analysis table has ${rows} rows`);
    const bad = await page.locator("#rta td.bad").count();
    check(bad === (s === "pathfinder-none" ? 1 : 0), `${width}px ${s}: ${bad} rows flagged (only bc_dist without a protocol)`);
  }
  await page.getByLabel("Scenario").selectOption("pathfinder-none");
  check(/bc_dist worst response 66 ticks, 2 missed/.test(await page.locator("#cap-none").textContent()), `${width}px: no-protocol caption shows the miss`);
  check(/bc_dist worst response 6 ticks, 0 missed/.test(await page.locator("#cap-inherit").textContent()), `${width}px: inheritance caption`);
  check((await ink(page, "pf-none")) > 300 && (await ink(page, "pf-inherit")) > 300, `${width}px: both Pathfinder charts drawn`);
  await page.getByLabel("Scenario").selectOption("sensors");
  await page.getByLabel("Window").selectOption("40");
  await page.getByLabel("Start tick").fill("200");
  check((await ink(page, "gantt")) > 300, `${width}px: scrolled window drawn`);
  check(errors.length === 0, `${width}px: no console errors ${errors.join("; ")}`);
  if (shots) {
    await page.getByLabel("Scenario").selectOption("pathfinder-inherit");
    await page.getByLabel("Window").selectOption("0");
    await page.screenshot({ path: path.join(shots, `page-${width}.png`), fullPage: true });
  }
  await page.close();
}
await browser.close();
console.log(failed ? `${failed} checks failed` : "all browser checks passed");
process.exit(failed ? 1 : 0);
