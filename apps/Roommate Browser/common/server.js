// What the server tells the extension about itself.

// The sites it serves: {all: true}, or {all: false, services: [{id, name, sites}]}. Throws an Error with the message
// 'refused' or 'no answer'.
export async function askForSites(link) {
  let answer;
  try {
    answer = await fetch(`https://${link.server}:${link.port}/sites`, {
      headers: { Authorization: `Basic ${btoa(`${link.user}:${link.password}`)}` },
      cache: 'no-store',
      credentials: 'omit',
      redirect: 'error',
      signal: AbortSignal.timeout(10000),
    });
  } catch {
    throw new Error('no answer');
  }
  // Without a right key the server is an ordinary web server with nothing to show.
  if (!answer.ok) throw new Error('refused');
  try {
    const { all, services } = await answer.json();
    return { all: all === true, services: services.map(s => ({ id: s.id, name: s.name, sites: s.domains })) };
  } catch {
    throw new Error('refused');
  }
}
