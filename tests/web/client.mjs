// Démarre craft-can sur un port libre et parle son protocole, comme le ferait l'interface.
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

export async function startServer() {
  const data = mkdtempSync(join(tmpdir(), 'craft-can-test-'));
  const child = spawn(process.env.CRAFT_CAN, ['--port', '0', '--data', data],
    { stdio: ['ignore', 'pipe', 'inherit'] });
  const port = await new Promise((resolve, reject) => {
    child.stdout.on('data', text => resolve(Number(/localhost:(\d+)/.exec(text)[1])));
    child.on('exit', code => reject(new Error(`arrêt avec le code ${code}`)));
  });
  const stop = () => new Promise(resolve => {
    child.removeAllListeners('exit');
    child.on('exit', code => { rmSync(data, { recursive: true }); resolve(code); });
    child.kill('SIGTERM');
  });
  return { port, data, stop };
}

export class Client {
  static async open(port, { origin = `http://localhost:${port}`, heartbeat = true } = {}) {
    const client = new Client();
    client.ws = new WebSocket(`ws://localhost:${port}/ws`, origin ? { headers: { origin } } : {});
    client.ws.binaryType = 'arraybuffer';
    client.pending = new Map();
    client.listeners = new Set();
    client.next = 1;
    client.closed = new Promise(resolve => { client.ws.onclose = resolve; });
    client.ws.onmessage = ({ data }) => client.receive(data);
    await new Promise((resolve, reject) => {
      client.ws.onopen = resolve;
      client.ws.onerror = () => reject(new Error('connexion refusée'));
    });
    if (heartbeat) {
      client.timer = setInterval(() => client.send({ cmd: 'heartbeat' }), 100);
      client.closed.then(() => clearInterval(client.timer));
    }
    return client;
  }
  receive(data) {
    if (data instanceof ArrayBuffer) {
      const [id, n] = new Uint32Array(data, 0, 2);
      this.pending.get(id).resolve({
        x: new Float64Array(data, 8, n), y: new Float64Array(data, 8 + 8 * n, n) });
      return;
    }
    const message = JSON.parse(data);
    if (message.event) return this.listeners.forEach(f => f(message));
    const { resolve, reject } = this.pending.get(message.id);
    message.ok ? resolve(message.result) : reject(new Error(message.error));
  }
  send(message) { if (this.ws.readyState === 1) this.ws.send(JSON.stringify(message)); }
  request(cmd, params = {}) {
    const id = this.next++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.send({ id, cmd, ...params });
    });
  }
  // Attend un événement qui vérifie la condition.
  until(condition, limit = 5000) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => { this.listeners.delete(check); reject(new Error('délai dépassé')); }, limit);
      const check = message => {
        if (!condition(message)) return;
        clearTimeout(timer);
        this.listeners.delete(check);
        resolve(message);
      };
      this.listeners.add(check);
    });
  }
  async upload(kind, name, bytes, chunk = 1 << 20) {
    const feed = message => {
      if (message.event === 'upload' && message.received < bytes.length)
        this.ws.send(bytes.subarray(message.received, message.received + chunk));
    };
    this.listeners.add(feed);
    try { return await this.request('upload', { kind, name, size: bytes.length }); }
    finally { this.listeners.delete(feed); }
  }
  close() { this.ws.close(); return this.closed; }
}
