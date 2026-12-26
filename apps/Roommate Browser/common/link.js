// The import link: roommate://import/ and a configuration in base64url. The extension reads only its part, [browser].

const prefix = 'roommate://import/';

function decode(text) {
  try {
    const bytes = atob(text.replaceAll('-', '+').replaceAll('_', '/'));
    return new TextDecoder().decode(Uint8Array.from(bytes, c => c.charCodeAt(0)));
  } catch {
    return null;
  }
}

function browserPart(config) {
  const values = {};
  let inside = false;
  for (const line of config.split('\n').map(l => l.trim())) {
    if (line.startsWith('[')) {
      inside = line === '[browser]';
    } else if (inside) {
      const [, name, text, number] = line.match(/^(\w+) *= *(?:"([^"\\]*)"|(\d+))$/) ?? [];
      if (name) values[name] = text ?? Number(number);
    }
  }
  return values;
}

// The server and the user's key. Throws an Error whose message is for the user.
export function readLink(text) {
  const link = text.trim();
  if (!link.startsWith(prefix) || link.length > 16384) {
    throw new Error(`This is not a Roommate link. It starts with ${prefix}`);
  }
  const config = decode(link.slice(prefix.length));
  if (config === null) throw new Error('This link is damaged. Copy the whole link again.');
  const part = browserPart(config);
  if (Object.keys(part).length === 0) {
    throw new Error("This link is for the Roommate app. Ask the server's operator for a browser link.");
  }
  const { server, port, user, password, sign_in_host: signInHost } = part;
  const name = /^[a-z0-9-]+(\.[a-z0-9-]+)+$/;
  const key = /^[A-Za-z0-9_=-]+$/;
  const texts = [server, user, password, signInHost].every(v => typeof v === 'string');
  if (!texts || !name.test(server) || !name.test(signInHost) || !signInHost.endsWith(`.${server}`) || !key.test(user) ||
      !key.test(password) || !Number.isInteger(port) || port < 1 || port > 65535) {
    throw new Error('This link is damaged. Copy the whole link again.');
  }
  return { server, port, user, password, signInHost };
}
