// Chrome, and other browsers made from Chromium.

import { readState, start } from './common/main.js';
import { throughServer } from './common/rule.js';

const failed = 'net::ERR_TUNNEL_CONNECTION_FAILED';
const everywhere = { urls: ['<all_urls>'] };
const signInUrl = link => `https://${link.signInHost}/`;

// Chrome asks this script about each connection. It never names a second way, so a site does not open directly when
// the server is down.
const proxyScript = rule => `${throughServer}
const rule = ${JSON.stringify(rule)};
function FindProxyForURL(url, host) {
  return throughServer(host, rule) ? "HTTPS ${rule.server}:${rule.port}" : "DIRECT";
}`;

// The relay carries only encrypted connections, so http:// becomes https:// for the sites that go through it.
// The own network of the user keeps http:// (the same addresses as in throughServer; Chrome wants short patterns).
const ownNetwork = [
  '^http://[^.:/]+[:/]',
  '^http://[^/]+\\.(local|localhost)[:/]',
  '^http://(127|10|192\\.168|169\\.254)\\.[0-9.]+[:/]',
  '^http://172\\.(1[6-9]|2[0-9]|3[01])\\.[0-9.]+[:/]',
  '^http://\\[',
];

function upgradeRules(rule) {
  const resourceTypes = Object.values(chrome.declarativeNetRequest.ResourceType);
  const upgrade = where => ({
    id: 1,
    priority: 1,
    action: { type: 'upgradeScheme' },
    condition: { urlFilter: '|http://', resourceTypes, ...where },
  });
  if (!rule.all) {
    const requestDomains = Object.keys(rule.sites);
    return requestDomains.length > 0 ? [upgrade({ requestDomains })] : [];
  }
  const keep = ownNetwork.map((regexFilter, i) =>
    ({ id: i + 2, priority: 2, action: { type: 'allow' }, condition: { regexFilter, resourceTypes } }));
  return [upgrade({ excludedRequestDomains: [rule.server] }), ...keep];
}

async function setUpgrades(addRules) {
  const removeRuleIds = (await chrome.declarativeNetRequest.getDynamicRules()).map(r => r.id);
  await chrome.declarativeNetRequest.updateDynamicRules({ removeRuleIds, addRules });
}

// Chrome gives the key only when it is asked for it, and only the server's secret host asks. After that Chrome sends it
// with every request, until it is closed. Private windows remember it separately.
let askedAt = 0;
const answered = new Set();
chrome.webRequest.onAuthRequired.addListener((details, answer) => {
  readState().then(({ link, on }) => {
    if (!details.isProxy || !on || details.challenger.host !== link?.server) return answer({});
    // Asked again for the same request: the key is wrong.
    if (answered.has(details.requestId)) return answer({ cancel: true });
    answered.add(details.requestId);
    askedAt = Date.now();
    answer({ authCredentials: { username: link.user, password: link.password } });
  });
}, everywhere, ['asyncBlocking']);

let signingIn = null;
function signIn(link) {
  // There is no such site, so this always ends with an error.
  signingIn ??= fetch(signInUrl(link), { cache: 'no-store', credentials: 'omit', signal: AbortSignal.timeout(10000) })
    .catch(() => {})
    .finally(() => { signingIn = null; });
  return signingIn;
}

// A page can be faster than the sign-in, for example when Chrome opens the pages of last time. It is opened again.
const triedAt = new Map();
const goBack = new Map();
chrome.webRequest.onErrorOccurred.addListener(async ({ type, error, tabId, url }) => {
  if (type !== 'main_frame' || error !== failed) return;
  const { link, on } = await readState();
  if (!on) return;
  const open = to => chrome.tabs.update(tabId, { url: to }).catch(() => {});
  if (url === signInUrl(link)) {
    if (goBack.has(tabId)) open(goBack.get(tabId));
    goBack.delete(tabId);
    return;
  }
  if (Date.now() - (triedAt.get(tabId) ?? 0) < 10000) return;
  triedAt.set(tabId, Date.now());
  const tab = await chrome.tabs.get(tabId).catch(() => null);
  if (tab?.incognito) {
    goBack.set(tabId, url);
    open(signInUrl(link));
    return;
  }
  const before = Date.now() - 10000;
  await signIn(link);
  // Not asked: Chrome had sent the key, so the site itself cannot be reached.
  if (askedAt > before) open(url);
}, everywhere);

start({
  async apply(rule) {
    const { all } = rule;
    await chrome.proxy.settings.set({
      scope: 'regular',
      value: { mode: 'pac_script', pacScript: { data: proxyScript(rule), mandatory: true } },
    });
    // Calls in web pages use UDP, which the server does not carry: they would go around it and show the user's address.
    const calls = chrome.privacy.network.webRTCIPHandlingPolicy;
    await (all ? calls.set({ value: 'disable_non_proxied_udp' }) : calls.clear({}));
    await setUpgrades(upgradeRules(rule));
  },
  async clear() {
    await chrome.proxy.settings.clear({ scope: 'regular' });
    await chrome.privacy.network.webRTCIPHandlingPolicy.clear({});
    await setUpgrades([]);
  },
  signIn,
  async takenOver() {
    const { levelOfControl } = await chrome.proxy.settings.get({});
    return levelOfControl === 'controlled_by_other_extensions' || levelOfControl === 'not_controllable';
  },
  privateWindows: () => chrome.extension.isAllowedIncognitoAccess(),
  privateWindowsSettings: `chrome://extensions/?id=${chrome.runtime.id}`,
});
