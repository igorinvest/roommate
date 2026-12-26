// The extension without anything that differs between browsers. `browser` is that part:
//
//   apply(rule)              sends connections by the rule (rule.js) from now on
//   clear()                  sends everything directly
//   signIn(link)             makes the browser know the user's key
//   takenOver()              whether something else decides about the proxy
//   privateWindows()         whether the rule holds in private windows too
//   privateWindowsSettings   the page where the user can change that

import { readLink } from './link.js';
import { makeRule, siteName } from './rule.js';
import { askForSites } from './server.js';

const empty = {
  link: null,    // the server and the key, from the import link
  on: false,
  list: null,    // what the server serves, as it last said
  skipped: [],   // ids of its services that the user switched off
  all: true,     // when the server serves any site: send all of them, or only `own`
  own: [],
  problem: null, // 'refused' or 'no answer'
};

export async function readState() {
  return { ...empty, ...(await chrome.storage.local.get('state')).state };
}

function sitesOf(state) {
  if (!state.list) return [];
  if (state.list.all) return state.own;
  return state.list.services.filter(s => !state.skipped.includes(s.id)).flatMap(s => s.sites.map(siteName)).filter(Boolean);
}

export function start(browser) {
  // Changes of the state wait for one another.
  let last = Promise.resolve();
  const change = edit => {
    const done = last.then(async () => {
      const before = await readState();
      const state = { ...before, ...(await edit(before)) };
      await chrome.storage.local.set({ state });
      if (state.on) {
        await browser.apply(makeRule({ link: state.link, all: Boolean(state.list?.all && state.all), sites: sitesOf(state) }));
      } else {
        await browser.clear();
      }
      await showIcon(state);
      return state;
    });
    last = done.catch(() => {});
    return done;
  };

  // Asks the server for its list, and has the browser sign in.
  const refresh = async () => {
    const { link, on } = await readState();
    if (!link || !on) return;
    let news;
    try {
      news = { list: await askForSites(link), problem: null };
    } catch (e) {
      news = { problem: e.message };
    }
    // The user may have removed the server in the meantime.
    await change(now => (now.link?.password === link.password ? news : {}));
    if (!news.problem) await browser.signIn(link);
  };

  const view = async () => {
    const { link, ...state } = await readState();
    return {
      ...state,
      server: link?.server ?? null,
      takenOver: await browser.takenOver(),
      privateWindows: await browser.privateWindows(),
    };
  };

  const requests = {
    view: () => {},
    refresh,
    add: async ({ text }) => {
      const link = readLink(text);
      const list = await askForSites(link).catch(e => {
        throw new Error(e.message === 'refused'
          ? 'The server does not accept this link. Ask its operator for a new one.'
          : `${link.server} does not answer. Check your connection and try again.`);
      });
      await change(() => ({ ...empty, link, list, on: true }));
      await browser.signIn(link);
    },
    remove: () => change(() => empty),
    turn: async ({ on }) => {
      await change(({ link }) => ({ on: on && link !== null, problem: null }));
      await refresh();
    },
    service: ({ id, on }) => change(({ skipped }) => ({ skipped: [...skipped.filter(s => s !== id), ...(on ? [] : [id])] })),
    all: ({ all }) => change(() => ({ all })),
    own: ({ text }) => {
      const words = text.split(/[\s,]+/).filter(Boolean);
      const wrong = words.find(w => siteName(w) === null);
      if (wrong) throw new Error(`"${wrong}" is not the name of a site.`);
      return change(() => ({ own: [...new Set(words.map(siteName))] }));
    },
    privateWindows: () => chrome.tabs.create({ url: browser.privateWindowsSettings }),
  };

  chrome.runtime.onMessage.addListener((message, _sender, answer) => {
    (async () => requests[message.type](message))().then(view).then(answer, e => answer({ error: e.message }));
    return true;
  });
  chrome.runtime.onStartup.addListener(() => {});  // Wakes the extension when the browser starts.
  chrome.alarms.onAlarm.addListener(refresh);
  chrome.alarms.create('refresh', { periodInMinutes: 60 });
  // The browser forgets the key when it is closed, and this runs each time the extension wakes up.
  change(() => ({})).then(refresh);
}

async function showIcon({ on, problem }) {
  const icon = size => `/common/icons/${on ? 'on' : 'off'}-${size}.png`;
  await chrome.action.setIcon({ path: { 16: icon(16), 32: icon(32) } });
  await chrome.action.setBadgeText({ text: on && problem ? '!' : '' });
}
