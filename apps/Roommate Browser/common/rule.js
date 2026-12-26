// Which connections go through the server.

export function makeRule({ link, all, sites }) {
  return {
    server: link.server,
    port: link.port,
    signInHost: link.signInHost,
    all,
    sites: Object.fromEntries(sites.map(s => [s, true])),
  };
}

// Chrome runs the text of this function in its proxy script, so it must not use anything outside itself.
export function throughServer(host, rule) {
  host = host.toLowerCase().replace(/\.$/, '');
  if (host === rule.signInHost) return true;
  // The user's own network goes directly, because the server cannot reach it.
  const own = host === rule.server || !/[.:]/.test(host) || /\.(local|localhost)$/.test(host) ||
    /^(127|10|192\.168|169\.254|172\.(1[6-9]|2\d|3[01]))\.[\d.]+$/.test(host) || /^\[?(::1|f[cd][0-9a-f]{2}:.*|fe80:.*)\]?$/.test(host);
  if (own) return false;
  if (rule.all) return true;
  for (let name = host; name; name = name.includes('.') ? name.slice(name.indexOf('.') + 1) : '') {
    if (Object.prototype.hasOwnProperty.call(rule.sites, name)) return true;
  }
  return false;
}

// "https://www.video.example/watch" or "video.example" as a name that includes its subdomains; null if it is none.
export function siteName(text) {
  const address = text.trim();
  if (!address) return null;
  try {
    const { hostname } = new URL(address.includes('://') ? address : `http://${address}`);
    const name = hostname.replace(/^www\./, '').replace(/\.$/, '');
    return /^[a-z0-9_-]+(\.[a-z0-9_-]+)+$/.test(name) ? name : null;
  } catch {
    return null;
  }
}
