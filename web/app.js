import { connection } from './connection.js';

const $ = id => document.getElementById(id);
const keyId = key => `${key.channel}:${key.id}:${key.extended}`;
const hex = key => `0x${key.id.toString(16).toUpperCase().padStart(key.extended ? 8 : 3, '0')}`;
let traces = [];
let trace = null;
let messages = [];
let message = null;
let algorithms = [];
let ready = false;
let generation = 0;
let graphGeneration = 0;
let plot = null;
let interval = null;
let plotted = new Set();
const replay = new Map();
const rules = new Map();
let forced = null;
let working = false;

export function currentTrace() { return trace?.trace ?? null; }
export function selectedKeys() {
  return [...(replay.get(currentTrace())?.values() || [])].map(key => ({ ...key }));
}

function element(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}
function error(value = '') { $('error').textContent = String(value); }
function originId() { return trace?.origin ?? trace?.trace; }
function ruleMap() {
  const id = originId();
  if (!rules.has(id)) rules.set(id, new Map());
  return rules.get(id);
}
function invalidate() {
  forced = null;
  $('force-variant').hidden = true;
  $('check-results').textContent = '';
}
function controls() {
  for (const id of ['verify-rules', 'prepare-variant', 'force-variant']) $(id).disabled = !ready || !trace || working;
  for (const id of ['trace-file', 'dbc-file']) $(id).disabled = !ready || working;
  for (const input of $('rule-editor').querySelectorAll('input, select, button')) input.disabled = !ready || working;
  $('variant-name').disabled = !ready || working;
}
function announceTrace() {
  document.dispatchEvent(new CustomEvent('trace-changed', { detail: { trace: currentTrace() } }));
}
function clearPlot() {
  graphGeneration++;
  if (plot) plot.destroy();
  plot = null;
  $('graph').replaceChildren();
}

function renderTraces() {
  $('trace-list').replaceChildren();
  for (const item of traces) {
    const button = element('button', `${item.name} · ${item.origin == null ? 'Origine' : `Variante de #${item.origin}`}`);
    button.id = `trace-${item.trace}`;
    button.classList.toggle('selected', item.trace === currentTrace());
    button.setAttribute('aria-pressed', String(item.trace === currentTrace()));
    button.addEventListener('click', () => selectTrace(item));
    $('trace-list').append(button);
  }
  if (!traces.length) $('trace-list').textContent = 'Importer une trace pour commencer.';
}

async function selectTrace(item) {
  const version = ++generation;
  // Passer d'une trace à sa variante garde le message, les signaux tracés et le choix du rejeu.
  const kept = message && { id: keyId(message.key), signals: [...plotted] };
  if (!replay.has(item.trace)) replay.set(item.trace, new Map(replay.get(currentTrace())));
  trace = item;
  messages = [];
  message = null;
  plotted.clear();
  interval = null;
  invalidate();
  clearPlot();
  $('graph-status').textContent = 'Choisir des signaux à tracer.';
  renderTraces();
  renderMessages();
  renderMessage();
  controls();
  $('trace-details').textContent = `${item.frames} trames · ${item.duration} s · ${item.channels.join(', ')} · ${item.rejected_lines} lignes rejetées${item.errors?.length ? `\n${item.errors.join('\n')}` : ''}`;
  announceTrace();
  try {
    const result = await connection.request('messages', { trace: item.trace });
    if (version !== generation) return;
    messages = result;
    const present = new Set(messages.map(entry => keyId(entry.key)));
    for (const id of replay.get(item.trace).keys()) if (!present.has(id)) replay.get(item.trace).delete(id);
    const same = messages.find(entry => keyId(entry.key) === kept?.id);
    if (same) selectMessage(same, kept.signals);
    else if (messages.length) selectMessage(messages[0]);
    else renderMessages();
    announceTrace();
  } catch (reason) { if (version === generation) error(reason); }
}

function renderMessages() {
  const filter = $('message-filter').value.toLocaleLowerCase('fr');
  $('message-list').replaceChildren();
  for (const item of messages) {
    if (!`${hex(item.key)} ${item.key.id} ${item.key.channel} ${item.name || ''} ${item.transmitter || ''}`.toLocaleLowerCase('fr').includes(filter)) continue;
    const row = element('tr');
    row.classList.toggle('selected', message === item);
    const cell = element('td');
    const check = document.createElement('input');
    check.type = 'checkbox';
    check.id = `replay-${keyId(item.key)}`;
    check.setAttribute('aria-label', `Rejouer ${hex(item.key)}, canal ${item.key.channel}`);
    check.checked = replay.get(currentTrace())?.has(keyId(item.key)) || false;
    check.addEventListener('change', () => {
      const selection = replay.get(currentTrace());
      if (check.checked) selection.set(keyId(item.key), item.key);
      else selection.delete(keyId(item.key));
    });
    cell.append(check);
    row.append(cell);
    const idCell = element('td');
    const button = element('button', `${hex(item.key)} / ${item.key.channel}`);
    button.id = `message-${keyId(item.key)}`;
    button.addEventListener('click', () => selectMessage(item));
    idCell.append(button);
    row.append(idCell);
    for (const value of [`${item.key.extended ? 29 : 11} bits${item.fd ? ' FD' : ''}`, item.name || '—', item.transmitter || '—', item.count, item.period_ms == null ? '—' : item.period_ms.toFixed(1)]) row.append(element('td', String(value)));
    $('message-list').append(row);
  }
}
function selectMessage(item, signals = []) {
  message = item;
  plotted = new Set(signals.filter(name => item.signals.some(signal => signal.name === name)));
  interval = null;
  renderMessages();
  renderMessage();
  drawGraph();
}
function renderMessage() {
  $('message-title').textContent = message ? `${hex(message.key)} · ${message.name || 'Sans nom'}` : 'Choisir un message';
  $('signal-list').replaceChildren();
  if (message) {
    if (message.comment) $('signal-list').append(element('p', message.comment, 'hint'));
    for (const signal of message.signals) {
      const label = element('label');
      const check = document.createElement('input');
      check.type = 'checkbox';
      check.id = `signal-${message.signals.indexOf(signal)}`;
      check.checked = plotted.has(signal.name);
      label.append(check, element('span', ` ${signal.name}${signal.unit ? ` (${signal.unit})` : ''}`));
      if (signal.comment) label.append(element('span', ` — ${signal.comment}`, 'hint'));
      check.addEventListener('change', () => {
        if (check.checked) plotted.add(signal.name); else plotted.delete(signal.name);
        drawGraph();
      });
      $('signal-list').append(label);
    }
    if (!message.signals.length) $('signal-list').append(element('p', 'Aucun signal décodé. Charger un DBC correspondant.'));
  }
  renderRules();
}

async function drawGraph() {
  clearPlot();
  const version = graphGeneration;
  if (!message || !plotted.size) {
    $('graph-status').textContent = 'Choisir des signaux à tracer.';
    return;
  }
  if (!globalThis.uPlot) { $('graph-status').textContent = 'Bibliothèque uPlot indisponible.'; return; }
  $('graph-status').textContent = 'Chargement des séries…';
  const selectedTrace = trace;
  const selectedMessage = message;
  const range = interval;
  const colors = ['#0072b2', '#b34b00', '#009e73', '#a946a6', '#827000'];
  const dark = matchMedia('(prefers-color-scheme: dark)').matches;
  if (dark) colors.splice(0, colors.length, '#56b4e9', '#ffb46b', '#56d6af', '#ed95dc', '#efdf60');
  const series = [{ label: 'Temps (s)' }];
  const requests = [];
  let color = 0;
  for (const signal of plotted) {
    const stroke = colors[color++ % colors.length];
    const ids = selectedTrace.origin == null ? [selectedTrace.trace] : [selectedTrace.origin, selectedTrace.trace];
    ids.forEach((id, index) => {
      const variant = ids.length === 2 && index === 1;
      series.push({ label: `${signal} · ${variant ? 'variante' : 'origine'}`, stroke, width: variant ? 2 : 1.5, dash: variant ? [7, 4] : [], spanGaps: false });
      requests.push(connection.request('series', { trace: id, key: selectedMessage.key, signal, points: Math.max(100, Math.round($('graph').clientWidth * 2)), ...(range || {}) }).then(data => [Array.from(data.x), Array.from(data.y)]));
    });
  }
  try {
    const data = await Promise.all(requests);
    if (version !== graphGeneration) return;
    if (!data.some(item => item[0].length)) { $('graph-status').textContent = 'Aucune donnée sur cet intervalle.'; return; }
    let mounted = false;
    plot = new uPlot({
      width: Math.max(280, $('graph').clientWidth), height: 330, series,
      scales: { x: { time: false } },
      axes: [{ stroke: dark ? '#becbd9' : '#465666' }, { stroke: dark ? '#becbd9' : '#465666' }],
      cursor: { drag: { x: true, y: false } },
      hooks: { setScale: [(chart, scale) => {
        if (!mounted || scale !== 'x') return;
        const { min, max } = chart.scales.x;
        if (!Number.isFinite(min) || !Number.isFinite(max) || min >= max) return;
        if (interval?.from === min && interval?.to === max) return;
        interval = { from: min, to: max };
        queueMicrotask(drawGraph);
      }] },
    }, uPlot.join(data), $('graph'));
    if (range) plot.setScale('x', { min: range.from, max: range.to });
    mounted = true;
    $('graph-status').textContent = range ? `Intervalle : ${range.from.toFixed(3)} à ${range.to.toFixed(3)} s` : 'Trace entière';
  } catch (reason) { if (version === graphGeneration) $('graph-status').textContent = String(reason); }
}

function field(parent, title, input) {
  const label = element('label', title);
  label.append(input);
  parent.append(label);
  return input;
}
function select(options, value) {
  const input = document.createElement('select');
  for (const [id, label] of options) {
    const option = element('option', label);
    option.value = id;
    input.append(option);
  }
  input.value = value;
  return input;
}
function number(value, min, max, integer = false) {
  const input = document.createElement('input');
  input.type = 'number';
  input.step = integer ? '1' : 'any';
  input.value = value ?? '';
  if (min !== undefined) input.min = min;
  if (max !== undefined) input.max = max;
  return input;
}
function update(input, callback) {
  input.addEventListener('change', () => { callback(); invalidate(); });
}
function signalOptions(pattern) { return [['', 'Désactivé'], ...message.signals.map(signal => [signal.name, `${signal.name}${pattern.test(signal.name) ? ' · à examiner' : ''}`])]; }
function suggestion(pattern) { return message.signals.filter(signal => pattern.test(signal.name)).map(signal => signal.name).join(', '); }

function renderRules() {
  const editor = $('rule-editor');
  editor.replaceChildren();
  if (!message) { editor.textContent = 'Choisir un message pour définir ses règles.'; return; }
  const map = ruleMap();
  const id = keyId(message.key);
  if (!map.has(id)) map.set(id, { key: message.key, length: message.length, edits: [], counterSignal: '', maximum: '', checksumSignal: '', algorithm: '', first: 0, last: Math.max(0, message.length - 1) });
  const draft = map.get(id);
  const edits = element('fieldset');
  edits.append(element('legend', 'Modifications'));
  draft.edits.forEach((edit, index) => {
    const row = element('div', undefined, 'edit-row');
    const target = field(row, 'Cible', select([['byte', 'Octet'], ...message.signals.map(signal => [`signal:${signal.name}`, signal.name])], edit.target));
    target.id = `edit-target-${index}`;
    update(target, () => { edit.target = target.value; renderRules(); });
    if (edit.target === 'byte') {
      const byte = field(row, 'Octet (à partir de 0)', number(edit.byte, 0, message.length - 1, true));
      byte.id = `edit-byte-${index}`;
      update(byte, () => { edit.byte = byte.value; });
    }
    const operation = field(row, 'Opération', select([['set', 'Valeur fixe'], ['add', 'Décalage'], ['scale', 'Facteur']], edit.operation));
    operation.id = `edit-operation-${index}`;
    update(operation, () => { edit.operation = operation.value; });
    const value = field(row, 'Valeur', number(edit.value));
    value.id = `edit-value-${index}`;
    update(value, () => { edit.value = value.value; });
    const remove = element('button', 'Supprimer');
    remove.id = `remove-edit-${index}`;
    remove.addEventListener('click', () => { draft.edits.splice(index, 1); invalidate(); renderRules(); });
    row.append(remove);
    edits.append(row);
  });
  const add = element('button', 'Ajouter une modification');
  add.id = 'add-edit';
  add.addEventListener('click', () => { draft.edits.push({ target: 'byte', byte: 0, operation: 'set', value: 0 }); invalidate(); renderRules(); });
  edits.append(add);
  editor.append(edits);
  const counter = element('fieldset');
  counter.append(element('legend', 'Compteur'));
  const counterSignal = field(counter, 'Signal compteur', select(signalOptions(/counter|count|sequence|alive|compteur|rolling/i), draft.counterSignal));
  counterSignal.id = 'counter-signal';
  update(counterSignal, () => { draft.counterSignal = counterSignal.value; });
  const maximum = field(counter, 'Maximum facultatif (vide ou 0 : maximum du signal)', number(draft.maximum, 0, undefined, true));
  maximum.id = 'counter-maximum';
  update(maximum, () => { draft.maximum = maximum.value; });
  const counterHint = suggestion(/counter|count|sequence|alive|compteur|rolling/i);
  if (counterHint) counter.append(element('p', `À examiner : ${counterHint}. Proposition fondée sur le nom uniquement.`, 'hint'));
  editor.append(counter);
  const checksum = element('fieldset');
  checksum.append(element('legend', 'Checksum'));
  const checksumSignal = field(checksum, 'Signal checksum', select(signalOptions(/checksum|crc|check_sum/i), draft.checksumSignal));
  checksumSignal.id = 'checksum-signal';
  update(checksumSignal, () => { draft.checksumSignal = checksumSignal.value; });
  const algorithm = field(checksum, 'Algorithme', select([['', 'Choisir un algorithme'], ...algorithms.map(item => [item.name, `${item.label} (${item.bits} bits)`])], draft.algorithm));
  algorithm.id = 'checksum-algorithm';
  update(algorithm, () => { draft.algorithm = algorithm.value; });
  for (const [property, title] of [['first', 'Premier octet (à partir de 0)'], ['last', 'Dernier octet inclus']]) {
    const input = field(checksum, title, number(draft[property], 0, message.length - 1, true));
    input.id = `checksum-${property}-byte`;
    update(input, () => { draft[property] = input.value; });
  }
  const checksumHint = suggestion(/checksum|crc|check_sum/i);
  if (checksumHint) checksum.append(element('p', `À examiner : ${checksumHint}. Vérifier le choix sur la trace d’origine.`, 'hint'));
  editor.append(checksum);
  controls();
}

function numeric(value, title, min = -Infinity, max = Infinity, integer = false) {
  const result = Number(value);
  if (value === '' || !Number.isFinite(result) || result < min || result > max || (integer && !Number.isSafeInteger(result))) throw new Error(`${title} : valeur invalide.`);
  return result;
}
function allRules() {
  const result = [];
  for (const draft of ruleMap().values()) {
    const rule = { key: draft.key, edits: draft.edits.map(edit => ({
      ...(edit.target === 'byte' ? { byte: numeric(edit.byte, 'Octet', 0, draft.length - 1, true) } : { signal: edit.target.slice(7) }),
      operation: edit.operation, value: numeric(edit.value, 'Modification'),
    })) };
    if (draft.counterSignal) rule.counter = { signal: draft.counterSignal, maximum: draft.maximum === '' ? 0 : numeric(draft.maximum, 'Maximum du compteur', 0, Infinity, true) };
    if (draft.checksumSignal) {
      if (!draft.algorithm) throw new Error('Choisir un algorithme de checksum.');
      rule.checksum = { signal: draft.checksumSignal, algorithm: draft.algorithm, first_byte: numeric(draft.first, 'Premier octet', 0, draft.length - 1, true), last_byte: numeric(draft.last, 'Dernier octet', 0, draft.length - 1, true) };
      if (rule.checksum.first_byte > rule.checksum.last_byte) throw new Error('Le premier octet doit précéder le dernier.');
    }
    if (rule.edits.length || rule.counter || rule.checksum) result.push(rule);
  }
  return result;
}
function displayChecks(checks) {
  $('check-results').replaceChildren();
  if (!checks.length) $('check-results').append(element('p', 'Aucun contrôle configuré.'));
  for (const item of checks) {
    for (const [name, title] of [['counter', 'Compteur'], ['checksum', 'Checksum']]) {
      const check = item[name];
      if (check) $('check-results').append(element('p', `${hex(item.key)} / canal ${item.key.channel} · ${title} : ${check.checked} contrôlées / ${check.mismatches} écarts${check.first_mismatch == null ? '' : ` · premier écart à ${check.first_mismatch} s`}${check.checked === 0 ? ' · rien à contrôler' : ''}`));
    }
  }
}
async function runRules(command, force = false) {
  if (!trace || working) return;
  const version = generation;
  working = true;
  controls();
  error();
  try {
    const params = force ? forced : { trace: originId(), rules: allRules(), ...(command === 'prepare' ? { name: $('variant-name').value.trim() || 'Variante' } : {}) };
    if (!params) return;
    const result = await connection.request(command, { ...params, ...(force ? { force: true } : {}) });
    if (version !== generation) return;
    displayChecks(command === 'verify' ? result : result.checks);
    if (command === 'prepare') {
      if (result.trace) {
        traces.push(result.trace);
        await selectTrace(result.trace);
      } else {
        forced = params;
        $('force-variant').hidden = false;
        $('check-results').append(element('p', 'Contrôle insuffisant ou en échec. Examiner les résultats avant de créer quand même.'));
      }
    }
  } catch (reason) { if (version === generation) error(reason.message || reason); }
  finally { working = false; controls(); }
}

async function loadState() {
  const version = generation;
  const [state, available] = await Promise.all([connection.request('state'), connection.request('algorithms')]);
  if (!ready || version !== generation) return;
  traces = state.traces;
  algorithms = available;
  $('dbc-details').textContent = state.dbc ? `DBC : ${state.dbc.name} · ${state.dbc.messages} messages${state.dbc.warnings.length ? `\n${state.dbc.warnings.join('\n')}` : ''}` : 'Aucun DBC chargé.';
  const next = traces.find(item => item.trace === currentTrace()) || traces[0];
  if (next) await selectTrace(next);
  else {
    trace = null;
    messages = [];
    message = null;
    generation++;
    clearPlot();
    renderTraces();
    renderMessages();
    renderMessage();
    $('trace-details').textContent = '';
    announceTrace();
    controls();
  }
}

for (const kind of ['trace', 'dbc']) {
  $(`${kind}-file`).addEventListener('change', async event => {
    const file = event.target.files[0];
    if (!file || working) return;
    working = true;
    controls();
    error();
    $('upload-status').textContent = `Transfert de ${file.name}…`;
    $('upload-progress').value = 0;
    try {
      const result = await connection.upload(file, kind, (received, size) => {
        $('upload-progress').value = size ? received / size * 100 : 100;
        $('upload-status').textContent = `${received} / ${size} octets`;
      });
      $('upload-progress').value = 100;
      $('upload-status').textContent = `${file.name} chargé.`;
      await loadState();
      if (kind === 'trace') {
        const imported = traces.find(item => item.trace === result.trace);
        if (imported && imported.trace !== currentTrace()) await selectTrace(imported);
      }
    } catch (reason) { error(reason); $('upload-status').textContent = 'Échec du transfert.'; }
    finally { working = false; event.target.value = ''; controls(); }
  });
}
$('message-filter').addEventListener('input', renderMessages);
$('verify-rules').addEventListener('click', () => runRules('verify'));
$('prepare-variant').addEventListener('click', () => runRules('prepare'));
$('force-variant').addEventListener('click', () => runRules('prepare', true));
$('variant-name').addEventListener('input', invalidate);
function resetZoom() { interval = null; drawGraph(); }
$('reset-zoom').addEventListener('click', resetZoom);
$('graph').addEventListener('dblclick', event => { event.preventDefault(); event.stopPropagation(); resetZoom(); }, true);
new ResizeObserver(() => { if (plot) plot.setSize({ width: Math.max(280, $('graph').clientWidth), height: 330 }); }).observe($('graph'));
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', drawGraph);
$('retry-connection').addEventListener('click', () => { $('retry-connection').hidden = true; $('connection-status').textContent = 'Connexion…'; connection.retry(); });
connection.on('open', () => {
  ready = true;
  error();
  $('connection-status').textContent = 'Connecté';
  $('retry-connection').hidden = true;
  controls();
  loadState().catch(error);
});
connection.on('closed', () => {
  ready = false;
  generation++;
  graphGeneration++;
  invalidate();
  controls();
  $('connection-status').textContent = 'Déconnecté · reconnexion…';
});
connection.on('busy', () => { $('connection-status').textContent = 'Un autre client pilote le service.'; $('retry-connection').hidden = false; });
connection.on('silent', () => { $('connection-status').textContent = 'Service silencieux depuis plus de 1 s'; });
connection.on('status', () => { $('connection-status').textContent = 'Connecté'; });
connection.on('error', error);
controls();
