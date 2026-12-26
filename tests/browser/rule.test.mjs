import assert from 'node:assert/strict';
import test from 'node:test';

import { makeRule, siteName, throughServer } from '../../apps/Roommate Browser/common/rule.js';

const link = { server: 'vpn.example', port: 443, signInHost: '0123.vpn.example' };
const goes = (rule, host) => throughServer(host, rule);

test('only the chosen sites go through the server', () => {
  const rule = makeRule({ link, all: false, sites: ['video.example', 'a.b.example'] });
  for (const host of ['video.example', 'www.video.example', 'VIDEO.example', 'video.example.', 'x.y.a.b.example', '0123.vpn.example']) {
    assert.equal(goes(rule, host), true, host);
  }
  for (const host of ['vpn.example', 'example', 'b.example', 'notvideo.example', 'video.example.org', 'constructor', 'a.toString', '8.8.8.8', '']) {
    assert.equal(goes(rule, host), false, host);
  }
});

test('with all sites on, only the own network and the server go directly', () => {
  const rule = makeRule({ link, all: true, sites: [] });
  for (const host of ['vpn.example', 'localhost', 'router', 'printer.local', 'x.localhost', '127.0.0.1', '10.1.2.3', '192.168.1.1', '172.16.0.1',
    '172.31.0.1', '169.254.1.1', '::1', '[::1]', 'fe80::1', '[fd12::1]']) {
    assert.equal(goes(rule, host), false, host);
  }
  for (const host of ['video.example', '8.8.8.8', '172.32.0.1', '110.1.2.3', '192.169.1.1', '10.example', '10.1.2.3.example', 'local.example',
    'fd.example', '2001:db8::1', '[2001:db8::1]']) {
    assert.equal(goes(rule, host), true, host);
  }
});

test("the rule works from its text, as in Chrome's proxy script", () => {
  const rule = makeRule({ link, all: false, sites: ['video.example'] });
  const run = new Function('host', `${throughServer}\nreturn throughServer(host, ${JSON.stringify(rule)});`);
  assert.equal(run('www.video.example'), true);
  assert.equal(run('other.example'), false);
});

test('names of sites', () => {
  assert.equal(siteName(' https://www.Video.example:8443/watch?v=1 '), 'video.example');
  assert.equal(siteName('bücher.example'), 'xn--bcher-kva.example');
  for (const text of ['', ' ', 'video', 'a b.example', 'https://', '*.video.example', '[::1]', '"x".example']) {
    assert.equal(siteName(text), null, text);
  }
});
