// Rejeu sur vcan à travers le protocole. Une seconde instance de Craft CAN joue l'autre nœud.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { after, before, test } from 'node:test';
import { setTimeout as sleep } from 'node:timers/promises';
import { Client, startServer } from './client.mjs';

const asc = readFileSync(new URL('../data/convoyeur.asc', import.meta.url));
const motion = { channel: 0, id: 0x0A0102A1, extended: true };
const heartbeat = { channel: 0, id: 0x321, extended: false };
const servers = [];
let mine, other, trace;

async function prepare() {
  const server = await startServer();
  servers.push(server);
  const client = await Client.open(server.port);
  client.port = server.port;
  trace = (await client.upload('trace', 'convoyeur.asc', asc)).trace;
  await client.request('open', { interface: 'vcan0' });
  return client;
}
const arm = async c => {
  await c.request('set_state', { state: 'active' });
  await c.request('set_state', { state: 'armed' });
};
const load = async (c, keys) => (await c.request('load', { trace, keys })).replay;
const status = async (c, condition, limit) =>
  (await c.until(m => m.event === 'status' && condition(m.channel), limit)).channel;

before(async () => {
  [mine, other] = await Promise.all([prepare(), prepare()]);
  await sleep(5100);  // durée d'écoute exigée avant un rejeu
});
after(async () => {
  await Promise.all([mine.close(), other.close()]);
  await servers[1].stop();
});

test('démarre en écoute seule et exige un armement', async () => {
  const s = await status(mine, () => true);
  assert.equal(s.state, 'listen');
  const replay = await load(mine, [motion]);
  await assert.rejects(mine.request('start', { replay, confirmed: [] }), /armé/);
  await assert.rejects(mine.request('set_state', { state: 'armed' }), /activez/);
  await assert.rejects(mine.request('load', { trace, keys: [] }), /vide/);
});

test('rejoue seulement les messages choisis, et l\'autre nœud les reçoit', async () => {
  const before = (await status(other, () => true)).received;
  await arm(mine);
  const replay = await load(mine, [motion]);
  assert.deepEqual(await mine.request('start', { replay, confirmed: [] }), { started: true, conflicts: [] });
  const end = await status(mine, s => s.stop_reason === 'end_of_trace', 15_000);
  assert.equal(end.sent, end.total);
  assert.equal(end.state, 'armed');
  assert.ok(end.max_late_ms < 20, `retard ${end.max_late_ms} ms`);
  const received = (await status(other, () => true)).received - before;
  assert.equal(received, end.total);
});

test('bloque un ID déjà présent jusqu\'à sa confirmation', async () => {
  await arm(other);
  // L'autre nœud vient d'entendre motion : seul heartbeat est libre pour lui.
  const noise = await load(other, [heartbeat]);
  assert.ok((await other.request('start', { replay: noise, confirmed: [] })).started);
  await status(other, s => s.sent > 2);
  const replay = await load(mine, [motion, heartbeat]);
  const blocked = await mine.request('start', { replay, confirmed: [] });
  assert.deepEqual(blocked, { started: false, conflicts: [heartbeat] });
  assert.equal((await status(mine, () => true)).replaying, false);
  assert.ok((await mine.request('start', { replay, confirmed: [heartbeat] })).started);
  await status(mine, s => s.sent > 10);
  await mine.request('emergency_stop');
  const stopped = await status(mine, () => true);
  assert.equal(stopped.stop_reason, 'emergency_stop');
  assert.equal(stopped.state, 'active');
  // L'autre instance n'avait pas confirmé : notre heartbeat l'a arrêtée elle aussi.
  assert.equal((await status(other, s => !s.replaying)).stop_reason, 'conflict');
});

test('s\'arrête sans signe de vie, puis sur une liaison fermée', async () => {
  await arm(mine);
  const replay = await load(mine, [motion]);
  assert.ok((await mine.request('start', { replay, confirmed: [] })).started);
  await status(mine, s => s.sent > 10);
  clearInterval(mine.timer);
  const lost = await status(mine, s => !s.replaying, 2000);
  assert.equal(lost.stop_reason, 'link_lost');
  assert.equal(lost.state, 'active');

  await mine.close();
  const port = mine.port;
  mine = await Client.open(port);
  mine.port = port;
  await arm(mine);
  const again = await load(mine, [motion]);
  assert.ok((await mine.request('start', { replay: again, confirmed: [] })).started);
  await status(mine, s => s.sent > 10);
  await mine.close();
  mine = await Client.open(port);
  mine.port = port;
  const closed = await status(mine, () => true);
  assert.equal(closed.stop_reason, 'link_lost');
  assert.equal(closed.replaying, false);
});

test('la fermeture du programme arrête le rejeu', async () => {
  await arm(mine);
  const replay = await load(mine, [motion]);
  assert.ok((await mine.request('start', { replay, confirmed: [] })).started);
  await status(mine, s => s.sent > 10);
  await servers[0].stop();
  const at = (await status(other, () => true)).received;
  await sleep(300);
  assert.equal((await status(other, () => true)).received, at);
});
