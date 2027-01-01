const listeners = new Map();
const pending = new Map();
let socket;
let nextId = 1;
let busy = false;
let retryAt = 0;
let lastStatus = 0;
let silent = false;
let transfer = null;

function emit(event, value) {
  for (const callback of listeners.get(event) || []) {
    try { callback(value); } catch (error) { console.error(error); }
  }
}

function connect() {
  if (socket && socket.readyState < WebSocket.CLOSING) return;
  busy = false;
  const ws = new WebSocket(`${location.protocol === 'https:' ? 'wss:' : 'ws:'}//${location.host}/ws`);
  socket = ws;
  ws.binaryType = 'arraybuffer';
  ws.onopen = () => {
    lastStatus = performance.now();
    silent = false;
    emit('open');
  };
  ws.onclose = event => {
    for (const { reject } of pending.values()) reject('Liaison interrompue.');
    pending.clear();
    transfer = null;
    busy = event.code === 1013 && event.reason === 'busy';
    retryAt = performance.now() + 1000;
    emit('closed');
    if (busy) emit('busy');
  };
  ws.onmessage = event => {
    try {
      if (event.data instanceof ArrayBuffer) {
        const view = new DataView(event.data);
        if (view.byteLength < 8) throw new Error('Réponse binaire incomplète.');
        const id = view.getUint32(0, true);
        const n = view.getUint32(4, true);
        const task = pending.get(id);
        if (!task) return;
        pending.delete(id);
        if (view.byteLength !== 8 + n * 16) {
          task.reject('Taille de série invalide.');
          return;
        }
        const x = new Float64Array(n);
        const y = new Float64Array(n);
        for (let i = 0; i < n; i++) {
          x[i] = view.getFloat64(8 + i * 8, true);
          y[i] = view.getFloat64(8 + (n + i) * 8, true);
        }
        task.resolve({ x, y });
        return;
      }
      const message = JSON.parse(event.data);
      if (message.event) {
        if (message.event === 'status') {
          lastStatus = performance.now();
          silent = false;
        }
        if (message.event === 'upload' && transfer) sendChunk(message.received);
        emit(message.event, message);
      } else {
        const task = pending.get(message.id);
        if (!task) return;
        pending.delete(message.id);
        if (message.ok) task.resolve(message.result);
        else task.reject(String(message.error));
      }
    } catch (error) {
      emit('error', String(error.message || error));
    }
  };
}

async function sendChunk(received) {
  const active = transfer;
  if (!active || active.reading) return;
  if (!Number.isSafeInteger(received) || received !== active.expected || received > active.file.size) {
    socket.close(1002, 'upload');
    return;
  }
  active.onProgress?.(received, active.file.size);
  if (received === active.file.size) return;
  active.reading = true;
  try {
    const end = Math.min(received + 1024 * 1024, active.file.size);
    const data = await active.file.slice(received, end).arrayBuffer();
    if (transfer !== active || socket.readyState !== WebSocket.OPEN) return;
    active.expected = end;
    active.reading = false;
    socket.send(data);
  } catch (error) {
    emit('error', `Lecture du fichier impossible : ${error.message || error}`);
    socket.close(1000, 'upload');
  }
}

export const connection = {
  request(cmd, params = {}) {
    if (!socket || socket.readyState !== WebSocket.OPEN) return Promise.reject('Service déconnecté.');
    const id = nextId++;
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      try { socket.send(JSON.stringify({ ...params, cmd, id })); }
      catch (error) { pending.delete(id); reject(String(error.message || error)); }
    });
  },
  on(event, callback) {
    if (!listeners.has(event)) listeners.set(event, new Set());
    listeners.get(event).add(callback);
    return () => listeners.get(event).delete(callback);
  },
  async upload(file, kind, onProgress) {
    if (transfer) throw 'Un transfert est déjà en cours.';
    const active = { file, onProgress, expected: 0, reading: false };
    transfer = active;
    try { return await this.request('upload', { kind, name: file.name, size: file.size }); }
    finally { if (transfer === active) transfer = null; }
  },
  retry() { connect(); },
};

const worker = new Worker(new URL('./heartbeat.js', import.meta.url));
worker.onmessage = () => {
  if (socket?.readyState === WebSocket.OPEN) {
    socket.send(JSON.stringify({ cmd: 'heartbeat' }));
    if (!silent && performance.now() - lastStatus >= 1000) {
      // Sans état du service, l'écran serait faux pendant un rejeu. Fermer arrête aussi les
      // signes de vie : le service désarme le canal, même si la fermeture n'arrive pas.
      silent = true;
      emit('silent');
      socket.close();
    }
  } else if (!busy && performance.now() >= retryAt) connect();
};
connect();
