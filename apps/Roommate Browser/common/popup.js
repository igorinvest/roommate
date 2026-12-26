// The window behind the toolbar button. It shows the state and passes on what the user does; main.js does the work.

const $ = selector => document.querySelector(selector);
const power = $('#power input');

async function ask(message) {
  const answer = await chrome.runtime.sendMessage(message);
  $('#error').textContent = answer.error ?? '';
  $('#error').hidden = !answer.error;
  if (!answer.error) show(answer);
  return !answer.error;
}

function statusOf(state) {
  if (!state.on) return ['Off. All sites open directly.', false];
  if (state.takenOver) return ['Another extension or a policy decides about the proxy, so sites do not go through the server.', true];
  if (state.problem === 'refused') return ['The server does not accept your link any more. Ask its operator for a new one.', true];
  if (state.problem) return ['The server does not answer. Sites that go through it do not open until it does.', true];
  return ['On', false];
}

function show(state) {
  const added = state.server !== null;
  $('#add').hidden = added;
  $('main').hidden = $('#power').hidden = !added;
  if (!added) return;
  power.checked = state.on;
  const [text, bad] = statusOf(state);
  $('#status').textContent = text;
  $('#status').classList.toggle('bad', bad);
  $('#server').textContent = state.server;
  $('#private').hidden = !state.on || state.privateWindows;

  const any = state.list?.all === true;
  $('#any').hidden = !any;
  $('#services').hidden = any;
  if (any) {
    $(`#any input[value=${state.all ? 'yes' : 'no'}]`).checked = true;
    $('#own').hidden = state.all;
    $('#calls').hidden = !state.all;
    if (document.activeElement !== $('#own textarea')) $('#own textarea').value = state.own.join('\n');
    return;
  }
  const services = state.list?.services ?? [];
  const rows = services.map(({ id, name, sites }) => {
    const row = document.createElement('li');
    const label = document.createElement('label');
    const box = document.createElement('input');
    label.className = 'row';
    label.title = sites.join(', ');
    box.type = 'checkbox';
    box.checked = !state.skipped.includes(id);
    box.addEventListener('change', () => ask({ type: 'service', id, on: box.checked }));
    label.append(box, name);
    row.append(label);
    return row;
  });
  // Keeps the box the user just clicked, and with it the keyboard's place.
  const list = $('#services ul');
  const key = JSON.stringify([services, state.skipped]);
  if (list.dataset.key !== key) {
    const at = [...list.querySelectorAll('input')].indexOf(document.activeElement);
    list.dataset.key = key;
    list.replaceChildren(...rows);
    list.querySelectorAll('input')[at]?.focus();
  }
  if (services.length === 0) list.textContent = 'The server has no sites in its list.';
}

$('#add').addEventListener('submit', async event => {
  event.preventDefault();
  const button = $('#add button');
  button.disabled = true;
  if (await ask({ type: 'add', text: $('#link').value })) $('#link').value = '';
  button.disabled = false;
});
$('#own').addEventListener('submit', event => {
  event.preventDefault();
  document.activeElement?.blur();
  ask({ type: 'own', text: $('#own textarea').value });
});
power.addEventListener('change', () => ask({ type: 'turn', on: power.checked }));
$('#any').addEventListener('change', event => {
  if (event.target.name === 'all') ask({ type: 'all', all: event.target.value === 'yes' });
});
$('#private button').addEventListener('click', () => ask({ type: 'privateWindows' }));

// Removing takes a second click: the link is gone afterwards.
$('#remove').addEventListener('click', ({ target }) => {
  if (target.textContent === 'Remove') {
    target.textContent = 'Remove this server?';
    return;
  }
  target.textContent = 'Remove';
  ask({ type: 'remove' });
});

await ask({ type: 'view' });
ask({ type: 'refresh' });
