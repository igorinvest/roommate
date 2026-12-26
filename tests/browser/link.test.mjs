import assert from 'node:assert/strict';
import test from 'node:test';

import { readLink } from '../../apps/Roommate Browser/common/link.js';

const good = {
  server: '"vpn.example"', port: '443', user: '"abc-_1"', password: '"k3y_-="', sign_in_host: '"0123456789abcdef.vpn.example"',
};
const part = values => '[browser]\n' + Object.entries(values).map(([k, v]) => `${k} = ${v}\n`).join('');
const link = config => 'roommate://import/' + Buffer.from(config).toString('base64url');

test('a right link, also with other parts around', () => {
  const want = { server: 'vpn.example', port: 443, user: 'abc-_1', password: 'k3y_-=', signInHost: '0123456789abcdef.vpn.example' };
  assert.deepEqual(readLink(` ${link(part(good))}\n`), want);
  assert.deepEqual(readLink(link(`token = "t"\n[websocket]\nserver = "198.51.100.1"\n${part(good)}[reality]\nport = 1\n`)), want);
});

test('what is not a link for browsers is refused, with the reason', () => {
  for (const text of ['', 'https://vpn.example/', 'roommate://', 'Roommate://import/AAAA', link('x'.repeat(20000))]) {
    assert.throws(() => readLink(text), /not a Roommate link/, text.slice(0, 40));
  }
  for (const text of ['roommate://import/!!!', link(part(good)).slice(0, -30)]) {
    assert.throws(() => readLink(text), /damaged/, text);
  }
  for (const text of [link('token = "t"\n[websocket]\nserver = "vpn.example"\n'), 'roommate://import/']) {
    assert.throws(() => readLink(text), /for the Roommate app/, text);
  }
});

test('a wrong or missing value is refused', () => {
  const bad = {
    server: ['""', '"vpn"', '"VPN.example"', '"vpn.example:1"', '"vpn.example\\"; DIRECT"', '"evil.example"'],
    port: ['0', '65536', '"443"', '-1'],
    user: ['""', '"a:b"', '"a b"'],
    password: ['""', '"a b"'],
    sign_in_host: ['""', '"vpn.example"', '"x.other.example"', '"xvpn.example"'],
  };
  for (const [name, values] of Object.entries(bad)) {
    for (const value of values) assert.throws(() => readLink(link(part({ ...good, [name]: value }))), /damaged/, `${name} = ${value}`);
    const { [name]: _, ...rest } = good;
    assert.throws(() => readLink(link(part(rest))), /damaged/, `no ${name}`);
  }
});
