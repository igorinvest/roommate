// Drives a real Chromium with the browser extension, for suite-browser.sh:
//   node browser.mjs PROFILE EXTENSION PORT
// It runs each script that is posted to http://127.0.0.1:PORT/ with the functions below, and answers with the result.
import { spawn } from 'node:child_process';
import http from 'node:http';

const [profile, extension, port] = process.argv.slice(2);
const sleep = ms => new Promise(done => setTimeout(done, ms));

const chromium = spawn('chromium', [
  '--headless=new', '--no-sandbox', '--no-first-run', '--disable-gpu', '--disable-background-networking', '--disable-component-update',
  '--disable-sync', '--remote-debugging-pipe', '--enable-unsafe-extension-debugging', `--user-data-dir=${profile}`,
  // Loaded before anything else, as an installed extension is.
  `--load-extension=${extension}`, '--disable-features=DisableLoadExtensionCommandLineSwitch',
  ...(process.env.FIRST_PAGE ? [process.env.FIRST_PAGE] : []),
], { stdio: ['ignore', 'inherit', 'inherit', 'pipe', 'pipe'] });
chromium.on('exit', () => process.exit(0));

let id = 0;
let rest = '';
const waiting = new Map();
chromium.stdio[4].on('data', data => {
  rest += data;
  for (let end; (end = rest.indexOf('\0')) >= 0; rest = rest.slice(end + 1)) {
    const message = JSON.parse(rest.slice(0, end));
    const [done, failed] = waiting.get(message.id) ?? [];
    waiting.delete(message.id);
    if (message.error) failed?.(new Error(message.error.message));
    else done?.(message.result);
  }
});
const send = (method, params = {}, sessionId) => new Promise((done, failed) => {
  waiting.set(++id, [done, failed]);
  chromium.stdio[3].write(`${JSON.stringify({ id, method, params, sessionId })}\0`);
});

async function until(what, get, tries = 100) {
  for (let i = 0; i < tries; i++) {
    const found = await get();
    if (found) return found;
    await sleep(100);
  }
  throw new Error(`waited in vain for ${what}`);
}
const targets = async () => (await send('Target.getTargets')).targetInfos;
const attach = async targetId => (await send('Target.attachToTarget', { targetId, flatten: true })).sessionId;
async function run(session, expression) {
  const { result, exceptionDetails } = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true }, session);
  if (exceptionDetails) throw new Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
  return result.value;
}

const home = async () => (await until('the extension', async () =>
  (await targets()).find(t => t.type === 'service_worker' && t.url.endsWith('/background.js')))).url.replace('background.js', '');

// The text of a page some time after it was opened: what the user ends up with.
async function visit(url, { context, wait = 1500 } = {}) {
  const { targetId } = await send('Target.createTarget', { url: 'about:blank', browserContextId: context });
  const session = await attach(targetId);
  await send('Page.enable', {}, session);
  await Promise.race([send('Page.navigate', { url }, session).catch(() => {}), sleep(15000)]);
  await sleep(wait);
  const text = await run(session, 'location.href + " " + document.body.innerText').catch(e => `error ${e.message}`);
  await send('Target.closeTarget', { targetId });
  return text.replaceAll('\n', ' ').slice(0, 200);
}

let popup = null;
let popupTab = null;
async function reopen() {
  if (popup) await send('Target.closeTarget', { targetId: popupTab }).catch(() => {});
  popup = null;
  return '';
}
// Runs a script in the extension's own window, opened as a page. `click` and `text` are for what is in it.
async function window(script) {
  if (!popup) {
    const { targetId } = await send('Target.createTarget', { url: `${await home()}common/popup.html` });
    popup = await attach(targetId);
    popupTab = targetId;
    await sleep(1500);
  }
  return run(popup, `(async () => {
    const all = s => [...document.querySelectorAll(s)].filter(e => e.checkVisibility());
    const text = s => all(s).map(e => e.innerText.trim()).join(' ');
    const click = s => { const e = all(s)[0]; if (!e) throw new Error('not there: ' + s); e.click(); };
    const wait = ms => new Promise(r => setTimeout(r, ms));
    ${script}
  })()`);
}

const tools = { send, sleep, targets, attach, run, visit, window, reopen, home, extension };
const AsyncFunction = (async () => {}).constructor;
http.createServer(async (request, response) => {
  let script = '';
  for await (const chunk of request) script += chunk;
  try {
    const result = await new AsyncFunction(...Object.keys(tools), script)(...Object.values(tools));
    response.end(`${typeof result === 'string' ? result : JSON.stringify(result)}\n`);
  } catch (e) {
    response.statusCode = 500;
    response.end(`${e.stack}\n`);
  }
}).listen(Number(port), '127.0.0.1');
