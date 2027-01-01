import assert from 'node:assert/strict';
import { readFileSync, readdirSync } from 'node:fs';
import { request as httpRequest } from 'node:http';
import { join } from 'node:path';
import { after, before, test } from 'node:test';
import { Client, startServer } from './client.mjs';

const data = name => readFileSync(new URL(`../data/${name}`, import.meta.url));
const motion = { channel: 0, id: 0x0A0102A1, extended: true };
const rule = {
  key: motion,
  edits: [{ signal: 'BeltSpeed', operation: 'scale', value: 1.5 }],
  counter: { signal: 'SequenceNo' },
  checksum: { signal: 'Crc', algorithm: 'crc8_sae_j1850', first_byte: 0, last_byte: 6 },
};

let server;
before(async () => { server = await startServer(); });
after(async () => assert.equal(await server.stop(), 0));

const get = (path, headers = {}, method = 'GET') => new Promise((resolve, reject) => {
  httpRequest({ host: '127.0.0.1', port: server.port, path, headers, method }, r => {
    r.resume();
    resolve(r);
  }).on('error', reject).end();
});

test('sert la page, et seulement à une adresse locale', async () => {
  const page = await get('/');
  assert.equal(page.statusCode, 200);
  assert.match(page.headers['content-security-policy'], /frame-ancestors 'none'/);
  assert.equal((await get('/../CMakeLists.txt')).statusCode, 404);
  assert.equal((await get('/', { host: 'exemple.test' })).statusCode, 403);
  assert.equal((await get('/', {}, 'POST')).statusCode, 405);
});

test('refuse une connexion venue d\'un autre site', async () => {
  const port = server.port;
  for (const origin of [null, 'http://exemple.test', `http://localhost:${port + 1}`,
    `https://localhost:${port}`, `http://localhost:${port}.exemple.test`, 'null'])
    await assert.rejects(Client.open(port, { origin }), `origine ${origin}`);
});

test('un seul client à la fois, sauf si le premier ne donne plus signe de vie', async () => {
  const first = await Client.open(server.port);
  await first.until(m => m.event === 'status');
  const second = await Client.open(server.port);
  assert.equal((await second.closed).code, 1013);
  clearInterval(first.timer);
  await new Promise(r => setTimeout(r, 1200));
  const third = await Client.open(server.port);
  await third.until(m => m.event === 'status');
  await first.closed;
  await third.close();
});

test('importe, décode, modifie et recalcule', async () => {
  const c = await Client.open(server.port);
  const trace = await c.upload('trace', '../convoyeur.asc', data('convoyeur.asc'), 10_000);
  assert.equal(trace.rejected_lines, 0);
  assert.equal(trace.origin, null);
  assert.ok(trace.duration > 9.5);
  const files = readdirSync(join(server.data, 'traces'));
  assert.deepEqual(files, ['_convoyeur.asc']);

  await assert.rejects(c.request('series', { trace: trace.trace, key: motion, signal: 'BeltSpeed', points: 10 }), /DBC/);
  const dbc = await c.upload('dbc', 'convoyeur.dbc', data('convoyeur.dbc'));
  assert.equal(dbc.messages, 10);

  const messages = await c.request('messages', { trace: trace.trace });
  const belt = messages.find(m => m.key.id === motion.id);
  assert.equal(belt.name, 'SENS_BeltMotion');
  assert.ok(Math.abs(belt.period_ms - 20) < 0.5);

  const verified = await c.request('verify', { trace: trace.trace, rules: [rule] });
  assert.equal(verified[0].checksum.mismatches, 0);
  assert.equal(verified[0].counter.mismatches, 0);
  assert.equal(verified[0].checksum.checked, belt.count);

  const { trace: variant } = await c.request('prepare', { trace: trace.trace, rules: [rule], name: 'plus vite' });
  assert.equal(variant.origin, trace.trace);
  const read = t => c.request('series', { trace: t, key: motion, signal: 'BeltSpeed', points: 100_000 });
  const before = await read(trace.trace);
  const modified = await read(variant.trace);
  assert.equal(before.y.length, belt.count);
  const top = Math.max(...before.y);
  assert.ok(Math.abs(Math.max(...modified.y) - 1.5 * top) < 0.0011);
  const again = await c.request('verify', { trace: variant.trace, rules: [rule] });
  assert.equal(again[0].checksum.mismatches, 0);

  // Réduction : le maximum reste visible, et l'intervalle demandé est respecté.
  const few = await c.request('series', { trace: trace.trace, key: motion, signal: 'BeltSpeed', points: 20 });
  assert.ok(few.x.length <= 20 && Math.max(...few.y) === top);
  // Chaque intervalle garde son minimum et son maximum, dans l'ordre du temps.
  const buckets = 10, n = before.y.length;
  for (let b = 0; b < buckets; b++) {
    const from = Math.floor(n * b / buckets), to = Math.floor(n * (b + 1) / buckets);
    const values = Array.from(before.y.subarray(from, to));
    const kept = Array.from(few.x.keys())
      .filter(i => few.x[i] >= before.x[from] && few.x[i] <= before.x[to - 1]).map(i => few.y[i]);
    assert.deepEqual([Math.min(...kept), Math.max(...kept)], [Math.min(...values), Math.max(...values)]);
  }
  for (let i = 1; i < few.x.length; i++) assert.ok(few.x[i] > few.x[i - 1]);
  const part = await c.request('series', { trace: trace.trace, key: motion, signal: 'BeltSpeed', points: 1000, from: 2, to: 3 });
  assert.ok(part.x.length > 45 && part.x[0] >= 2 && part.x.at(-1) <= 3);

  // Un mauvais algorithme se voit avant le rejeu.
  const wrong = { ...rule, checksum: { ...rule.checksum, algorithm: 'crc8_autosar' } };
  const refused = await c.request('prepare', { trace: trace.trace, rules: [wrong], name: 'x' });
  assert.equal(refused.trace, null);
  assert.ok(refused.checks[0].checksum.mismatches > 0);
  const forced = await c.request('prepare', { trace: trace.trace, rules: [wrong], name: 'x', force: true });
  assert.ok(forced.trace);

  // Une valeur hors plage est refusée.
  const huge = { key: motion, edits: [{ signal: 'BeltSpeed', operation: 'set', value: 1e6 }] };
  await assert.rejects(c.request('prepare', { trace: trace.trace, rules: [huge], name: 'x' }), /ne tient pas/);
  await c.close();
});

test('refuse un bloc envoyé sans attendre et n\'en garde rien', async () => {
  const c = await Client.open(server.port);
  const bytes = data('convoyeur.asc');
  const failed = c.request('upload', { kind: 'trace', name: 'rafale.asc', size: 4950 });
  await c.until(m => m.event === 'upload');
  // Le dernier bloc dépasse la taille annoncée, si le service a pu suivre jusque-là.
  for (let i = 0; i < 50; i++) c.ws.send(bytes.subarray(i * 100, (i + 1) * 100));
  await assert.rejects(failed, /bloc inattendu/);
  // Un nouvel import sur la même connexion n'est pas perturbé par l'ancien.
  const again = await c.upload('trace', 'seconde.asc', bytes, 5000);
  assert.equal(again.rejected_lines, 0);
  await c.close();
  assert.ok(!readdirSync(join(server.data, 'traces')).includes('rafale.asc'));
});

test('résiste aux commandes et aux fichiers invalides', async () => {
  const c = await Client.open(server.port);
  for (const text of ['', '[', '[]', '{}', '{"cmd":1}', '{"cmd":"state"}', '{"cmd":"state","id":-1}'])
    c.ws.send(text);
  c.ws.send(new Uint8Array(10));
  await assert.rejects(c.request('inconnue'), /inconnue/);
  await assert.rejects(c.request('messages'), /mal formée/);
  await assert.rejects(c.request('messages', { trace: 999 }), /trace inconnue/);
  await assert.rejects(c.upload('trace', 'x.asc', Buffer.from('n\'importe quoi\n')), /[Ff]ormat/);
  await assert.rejects(c.upload('dbc', 'x.dbc', Buffer.from('BO_ 1')), /DBC/);
  await assert.rejects(c.upload('trace', 'x.asc', new Uint8Array(0)), /vide/);
  const files = readdirSync(join(server.data, 'traces'));
  assert.deepEqual(files, ['_convoyeur.asc', 'seconde.asc']);  // rien ne reste d'un import raté
  assert.ok((await c.request('state')).dbc);    // un DBC invalide ne remplace pas le précédent
  await c.close();
});
