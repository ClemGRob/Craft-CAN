import { connection } from './connection.js';
import { currentTrace, selectedKeys } from './app.js';

const $ = id => document.getElementById(id);
const states = { listen: 'écoute seule', active: 'actif sans émission', armed: 'ARMÉ' };
const reasons = {
  none: '',
  end_of_trace: 'Fin de la trace.',
  user: 'Arrêté.',
  emergency_stop: 'Arrêt d’urgence. Le canal est désarmé.',
  link_lost: 'Liaison perdue : rejeu arrêté et canal désarmé.',
  conflict: 'Un autre nœud a émis un ID rejoué : rejeu arrêté et canal désarmé.',
  too_late: 'Le bus ou la machine ne suit plus : rejeu arrêté et canal désarmé.',
  bus_error: 'Erreur du bus : canal désarmé.',
};
let connected = false;
let channel = null;
let busy = false;
let pending = null;  // rejeu bloqué par un conflit : { replay, conflicts }

const describe = key => `0x${key.id.toString(16).toUpperCase().padStart(key.extended ? 8 : 3, '0')}`;

// Ce que l'utilisateur voit choisi. Un rejeu préparé pour un autre choix ne doit jamais partir.
const choice = () => JSON.stringify([currentTrace(), selectedKeys()]);

function render() {
  if (pending && pending.choice !== choice()) pending = null;
  const armed = channel?.state === 'armed';
  const text = !connected ? 'Liaison coupée'
    : !channel ? 'Aucun canal'
    : `${channel.interface} : ${channel.replaying ? 'REJEU EN COURS' : states[channel.state]}`;
  if ($('channel-state').textContent !== text) $('channel-state').textContent = text;
  $('channel-state').dataset.state = channel?.replaying ? 'replaying' : channel?.state ?? 'none';
  const ready = connected && !busy;
  $('open-channel').disabled = !ready || armed || !$('interface').value;
  for (const state of Object.keys(states)) {
    const button = $(`state-${state}`);
    button.setAttribute('aria-pressed', String(channel?.state === state));
    button.disabled = !ready || !channel || (state === 'armed' && channel.state !== 'active');
  }
  const count = selectedKeys().length;
  $('replay-selection').textContent = count
    ? `${count} message(s) choisi(s) dans la trace affichée.`
    : 'Cochez les messages à rejouer dans la liste de gauche.';
  $('start-replay').disabled = !ready || !armed || channel.replaying || !count || Boolean(pending);
  $('stop-replay').disabled = !connected || !channel?.replaying;
  $('conflicts').hidden = !pending;
  $('confirm-conflicts').disabled = !ready || !armed;
  if (!channel) return;
  $('replay-progress').max = channel.total || 1;
  $('replay-progress').value = channel.sent;
  const progress = channel.total
    ? `${channel.sent} / ${channel.total} trames, retard maximal ${channel.max_late_ms.toFixed(2)} ms.` : '';
  const lost = channel.lost ? ` ${channel.lost} trame(s) reçue(s) perdue(s).` : '';
  const status = [reasons[channel.stop_reason], channel.error, progress + lost].filter(Boolean).join(' ');
  if ($('replay-status').textContent !== status) $('replay-status').textContent = status;
}

async function act(work) {
  busy = true;
  $('error').textContent = '';
  render();
  try { await work(); } catch (reason) { $('error').textContent = String(reason); }
  busy = false;
  render();
}

async function refreshInterfaces() {
  const list = await connection.request('interfaces');
  const previous = $('interface').value;
  $('interface').replaceChildren(...list.map(item => {
    const option = document.createElement('option');
    option.value = item.name;
    option.textContent = `${item.name}${item.virtual ? ' (virtuel)' : ''}${item.up ? '' : ' (coupée)'}`;
    return option;
  }));
  if (list.some(item => item.name === previous)) $('interface').value = previous;
}

async function start(replay, confirmed, chosen) {
  if (choice() !== chosen) throw 'Le choix a changé : rien n’a été émis. Relancez le rejeu.';
  const result = await connection.request('start', { replay, confirmed });
  pending = result.started ? null : { replay, conflicts: result.conflicts, choice: chosen };
  if (!pending) return;
  $('conflict-list').replaceChildren(...pending.conflicts.map(key => {
    const item = document.createElement('li');
    item.textContent = describe(key);
    return item;
  }));
}

function emergencyStop() {
  pending = null;
  connection.request('emergency_stop').catch(() => {});  // liaison coupée : le service s'arrête seul
}

$('emergency-stop').addEventListener('click', emergencyStop);
document.addEventListener('keydown', event => { if (event.key === 'Escape') emergencyStop(); }, true);
$('open-channel').addEventListener('click', () => act(() =>
  connection.request('open', { interface: $('interface').value })));
for (const state of Object.keys(states))
  $(`state-${state}`).addEventListener('click', () => act(() => connection.request('set_state', { state })));
$('start-replay').addEventListener('click', () => act(async () => {
  const chosen = choice();
  const { replay } = await connection.request('load', { trace: currentTrace(), keys: selectedKeys() });
  await start(replay, [], chosen);
}));
$('stop-replay').addEventListener('click', () => connection.request('stop').catch(() => {}));
$('confirm-conflicts').addEventListener('click', () => act(() => start(pending.replay, pending.conflicts, pending.choice)));
$('cancel-conflicts').addEventListener('click', () => { pending = null; render(); });
$('interface').addEventListener('focus', () => refreshInterfaces().then(render, () => {}));
document.addEventListener('trace-changed', () => { pending = null; render(); });
document.addEventListener('change', () => render());

connection.on('open', () => { connected = true; refreshInterfaces().then(render, () => {}); });
for (const event of ['silent', 'closed'])
  connection.on(event, () => { connected = false; channel = null; pending = null; render(); });
connection.on('status', message => {
  channel = message.channel;
  if (channel?.state !== 'armed') pending = null;
  render();
});
render();
