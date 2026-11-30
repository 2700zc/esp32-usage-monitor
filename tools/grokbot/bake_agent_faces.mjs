#!/usr/bin/env node
/**
 * Bake the five GrokBot clips used by the ESP32 Agent page.
 *
 * The upstream renderer is loaded from a local Stopwatch-GrokBot checkout.
 * This script never fetches application assets from the network.
 *
 * Usage:
 *   PUPPETEER_CORE_PATH=/path/to/puppeteer-core/lib/esm/puppeteer/puppeteer-core.js \
 *   CHROME_BIN='/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge' \
 *   node tools/grokbot/bake_agent_faces.mjs <upstream-checkout> <output-dir> \
 *     [--size 160] [--fps 15] [--force]
 */
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const args = process.argv.slice(2);
if (args.length < 2) {
  console.error('usage: bake_agent_faces.mjs <upstream-checkout> <output-dir> [--size 160] [--fps 15] [--force]');
  process.exit(2);
}

const upstream = path.resolve(args[0]);
const output = path.resolve(args[1]);

function canonicalPath(target) {
  const absolute = path.resolve(target);
  try {
    return fs.realpathSync(absolute);
  } catch (error) {
    if (error.code !== 'ENOENT') throw error;
    const parent = path.dirname(absolute);
    if (parent === absolute) return absolute;
    return path.join(canonicalPath(parent), path.basename(absolute));
  }
}

function contains(parent, child) {
  const relative = path.relative(parent, child);
  return relative === '' || (!path.isAbsolute(relative) && relative !== '..' && !relative.startsWith(`..${path.sep}`));
}

let size = 160;
let fps = 15;
let force = false;
let thinkingState = 'thinking';
for (let i = 2; i < args.length; ++i) {
  if (args[i] === '--size') size = Number(args[++i]);
  else if (args[i] === '--fps') fps = Number(args[++i]);
  else if (args[i] === '--thinking-state') thinkingState = args[++i];
  else if (args[i] === '--force') force = true;
  else throw new Error(`unknown argument: ${args[i]}`);
}
if (!Number.isInteger(size) || size < 16 || size > 512 || size % 2 !== 0) {
  throw new Error('size must be an even integer from 16 to 512');
}
if (!Number.isInteger(fps) || fps < 1 || fps > 60 || 60 % fps !== 0) {
  throw new Error('fps must divide 60 exactly');
}

const clipStates = [
  ['idle', 'idle'],
  ['thinking', thinkingState],
  ['working', 'working'],
  ['waiting', 'waiting'],
  ['finished', 'finished'],
];
const recipesPath = path.join(upstream, 'third_party/grokbot/grok-recipes.json');
const renderPath = path.join(upstream, 'tools/grokbot/render.html');
const playerPath = path.join(upstream, 'third_party/grokbot/grok-player.js');
for (const file of [recipesPath, renderPath, playerPath]) {
  if (!fs.statSync(file).isFile()) throw new Error(`missing upstream file: ${file}`);
}
if (fs.existsSync(output) && fs.readdirSync(output).length && !force) {
  throw new Error(`${output} is not empty; pass --force to replace it`);
}
const upstreamReal = canonicalPath(upstream);
const outputReal = canonicalPath(output);
if (outputReal === path.parse(outputReal).root ||
    contains(upstreamReal, outputReal) || contains(outputReal, upstreamReal)) {
  throw new Error('output directory must not overlap the upstream checkout or filesystem root');
}

const modulePath = process.env.PUPPETEER_CORE_PATH;
const puppeteer = modulePath
  ? await import(pathToFileURL(path.resolve(modulePath)).href)
  : await import('puppeteer-core');
const chrome = process.env.CHROME_BIN || [
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  '/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge',
  '/Applications/Chromium.app/Contents/MacOS/Chromium',
  '/usr/bin/google-chrome',
  '/usr/bin/chromium',
].find(candidate => fs.existsSync(candidate));
if (!chrome) throw new Error('set CHROME_BIN to a Chromium-based browser executable');

const recipes = JSON.parse(fs.readFileSync(recipesPath, 'utf8'));
const available = new Set(recipes.lifecycleGroups.flatMap(group => group.states));
for (const [clip, state] of clipStates) {
  if (!available.has(state)) throw new Error(`upstream recipes do not contain state ${state} for clip ${clip}`);
}

const mime = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
};
const server = http.createServer((req, res) => {
  const pathname = decodeURIComponent(new URL(req.url, 'http://localhost').pathname);
  const relative = pathname === '/' ? 'tools/grokbot/render.html' : pathname.replace(/^\/+/, '');
  const file = path.resolve(upstream, relative);
  const rel = path.relative(upstream, file);
  if (rel.startsWith('..') || path.isAbsolute(rel)) {
    res.writeHead(403).end();
    return;
  }
  fs.readFile(file, (error, data) => {
    if (error) {
      res.writeHead(404).end();
      return;
    }
    res.writeHead(200, { 'Content-Type': mime[path.extname(file)] || 'application/octet-stream' });
    res.end(data);
  });
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const port = server.address().port;

if (force) fs.rmSync(output, { recursive: true, force: true });
fs.mkdirSync(output, { recursive: true });
const browser = await puppeteer.launch({
  headless: true,
  executablePath: chrome,
  args: ['--no-sandbox', '--disable-gpu'],
});
const page = await browser.newPage();
page.setDefaultTimeout(30000);
await page.setRequestInterception(true);
page.on('request', request => {
  const url = request.url();
  if (url.startsWith(`http://127.0.0.1:${port}/`) || url.startsWith('data:') || url.startsWith('blob:')) {
    request.continue();
  } else {
    request.abort();
  }
});
await page.setViewport({ width: size, height: size, deviceScaleFactor: 1 });

const summary = [];
try {
  for (const [clip, state] of clipStates) {
    const out = path.join(output, clip);
    fs.mkdirSync(out, { recursive: true });
    await page.goto(`http://127.0.0.1:${port}/tools/grokbot/render.html?state=${state}&size=${size}&seed=stopwatch`, {
      waitUntil: 'networkidle0',
    });
    await page.waitForFunction('window.bakerReady === true');
    const snapshot = await page.evaluate(() => window.bot.debugFrame());
    const count = Math.max(1, Math.round(snapshot.duration * fps));
    for (let i = 0; i < count; ++i) {
      const png = await page.screenshot({
        format: 'png',
        omitBackground: true,
        clip: { x: 0, y: 0, width: size, height: size },
      });
      fs.writeFileSync(path.join(out, `${String(i).padStart(4, '0')}.png`), png);
      if (i + 1 < count) await page.evaluate(step => window.bot.step(step), 60 / fps);
    }
    summary.push({ state: clip, clip: snapshot.clip, duration: snapshot.duration, count, fps });
    console.log(`${clip.padEnd(10)} ${String(snapshot.clip).padEnd(12)} ${count} frames (source=${state})`);
  }
} finally {
  await browser.close();
  server.close();
}

fs.writeFileSync(path.join(output, 'summary.json'), JSON.stringify({ size, fps, states: summary }, null, 2));
console.log(`wrote ${output}`);
