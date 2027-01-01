// Parcours complet dans un navigateur : importer, décoder, modifier, rejouer, arrêter.
import assert from 'node:assert/strict';
import { after, before, test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { startServer } from './client.mjs';

let chromium;
try {
  ({ chromium } = await import('playwright-core'));
  (await chromium.launch({ args: ['--no-sandbox'] })).close();
} catch (error) {
  console.log(`Navigateur de test absent : test ignoré. Voir docs/developpement.md. (${error.message.split('\n')[0]})`);
  process.exit(77);
}

const file = name => fileURLToPath(new URL(`../data/${name}`, import.meta.url));
let server, browser, page;
let mute = false, holdLoad = false, held = null;  // perturbations entre la page et le service
const errors = [];
before(async () => {
  server = await startServer();
  browser = await chromium.launch({ args: ['--no-sandbox'] });
  page = await browser.newPage({ viewport: { width: 1440, height: 1000 }, locale: 'fr-FR' });
  page.setDefaultTimeout(10_000);
  page.on('pageerror', error => errors.push(String(error)));
  page.on('console', m => { if (m.type() === 'error') errors.push(m.text()); });
  await page.routeWebSocket('**/ws', socket => {
    const service = socket.connectToServer();
    socket.onMessage(message => {
      if (holdLoad && String(message).includes('"cmd":"load"')) held = () => service.send(message);
      else service.send(message);
    });
    service.onMessage(message => {
      if (!(mute && String(message).includes('"event":"status"'))) socket.send(message);
    });
  });
  await page.goto(`http://localhost:${server.port}/`);
});
after(async () => { await browser.close(); await server.stop(); });

const text = (selector, pattern) =>
  page.locator(selector).filter({ hasText: pattern }).first().waitFor();
const shot = name => process.env.SCREENSHOTS
  ? page.screenshot({ path: `${process.env.SCREENSHOTS}/${name}.png` }) : null;

test('importer, décoder, modifier, vérifier', async () => {
  await text('#connection-status', 'Connecté');
  await page.setInputFiles('#dbc-file', file('convoyeur.dbc'));
  await text('#dbc-details', '10 messages');
  await page.setInputFiles('#trace-file', file('convoyeur.asc'));
  await text('#message-list', 'SENS_BeltMotion');
  await page.click('[id="message-0:167838369:true"]');
  await page.getByLabel(/BeltSpeed/).first().check();
  await page.locator('#graph canvas').waitFor();

  await page.click('#add-edit');
  await page.selectOption('#edit-target-0', 'signal:BeltSpeed');
  await page.selectOption('#edit-operation-0', 'scale');
  await page.fill('#edit-value-0', '1.5');
  await page.selectOption('#counter-signal', 'SequenceNo');
  await page.selectOption('#checksum-signal', 'Crc');
  await page.selectOption('#checksum-algorithm', 'crc8_autosar');
  await page.fill('#checksum-last-byte', '6');
  await page.click('#prepare-variant');
  await page.locator('#force-variant').waitFor();  // mauvais algorithme : bloqué

  await page.selectOption('#checksum-algorithm', 'crc8_sae_j1850');
  await page.click('#verify-rules');
  await text('#check-results', /Checksum : \d+ contrôlées \/ 0 écarts/);
  await page.fill('#variant-name', 'Convoyeur plus rapide');
  await page.click('#prepare-variant');
  await text('#trace-list .selected', 'Convoyeur plus rapide');
  await page.getByLabel(/BeltSpeed/).first().check();
  await text('.u-legend', 'variante');
  await shot('1-variante');
});

test('armer, rejouer, arrêter avec Échap', async () => {
  await page.getByLabel(/Rejouer 0x0A0102A1/).check();
  await page.locator('#interface option[value="vcan0"]').waitFor({ state: 'attached' });
  await page.selectOption('#interface', 'vcan0');
  await page.click('#open-channel');
  await text('#channel-state', 'écoute seule');
  assert.ok(await page.locator('#state-armed').isDisabled());
  await page.click('#state-active');
  await text('#channel-state', 'actif sans émission');
  await page.click('#state-armed');
  await text('#channel-state', 'ARMÉ');
  await page.click('#start-replay');
  await text('#error', /écoute du bus en cours/);
  await page.waitForTimeout(5000);
  await page.click('#start-replay');
  await text('#channel-state', 'REJEU EN COURS');
  await page.waitForTimeout(1000);
  await shot('2-rejeu');
  await page.keyboard.press('Escape');
  await text('#replay-status', 'Arrêt d’urgence');
  await text('#channel-state', 'actif sans émission');
});

test('changer de choix pendant la préparation n\'émet rien', async () => {
  await page.click('#state-armed');
  await text('#channel-state', 'ARMÉ');
  holdLoad = true;
  await page.click('#start-replay');
  while (!held) await page.waitForTimeout(20);
  await page.getByLabel(/Rejouer 0x0A0102A1/).uncheck();
  await page.getByLabel(/Rejouer 0x0A0103A1/).check();
  holdLoad = false;
  held();
  await text('#error', 'Le choix a changé');
  await text('#channel-state', 'ARMÉ');
  await text('#replay-status', /^\s*0 \/ 501 trames/);
});

test('sans nouvelles du service, la page lâche la liaison et le rejeu s\'arrête', async () => {
  await page.getByLabel(/Rejouer 0x0A0102A1/).check();
  await page.click('#start-replay');
  await text('#channel-state', 'REJEU EN COURS');
  mute = true;
  await text('#channel-state', 'Liaison coupée');
  mute = false;
  await text('#replay-status', 'Liaison perdue');
  await text('#channel-state', 'actif sans émission');
});

test('aucune erreur JavaScript', () => assert.deepEqual(errors, []));
