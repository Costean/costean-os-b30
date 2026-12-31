// Costean OS B30: dashboard and Chip Health rendering during safe start.
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'main', 'web_ui.html'), 'utf8');
function between(a, b) {
  const i = html.indexOf(a);
  assert(i >= 0, 'missing ' + a);
  const j = html.indexOf(b, i + a.length);
  assert(j >= 0, 'missing ' + b);
  return html.slice(i, j);
}
const els = {};
const $ = id => (els[id] || (els[id] = { textContent: '', innerHTML: '', className: '', style: {}, hidden: false }));
const stale = {
  mode_freq_mhz: 600, weak_count: 1, pending: false,
  chips: [{ index: 0, board: 0, chip: 0, state: 'weak', weak: true, reasons: ['low hashrate'],
            hashrate_ths: 1.2, hash_ratio: 0.4, set_freq_mhz: 600, temp_valid: true, temp_c: 58 }]
};
let status;
const ctx = {
  $, lastStatus: null, chBusy: false, chLast: null,
  num: (v, d) => Number(v || 0).toFixed(d),
  fmtInt: v => String(v || 0),
  fetch: async url => ({ ok: true, json: async () => url === '/api/status' ? status : stale }),
};
for (const f of ['ssRender','healthPill','bf8Render','sb9Render','renderPool','renderBoards','renderChips','renderFans','renderSystem','renderEvents','drawChart']) ctx[f] = () => {};
vm.createContext(ctx);
vm.runInContext(
  between('async function pollStatus(){', '/* ===== Logs tab') +
  between('function chEsc(t){', 'async function chTune(body)') +
  '\nglobalThis.runPoll = pollStatus; globalThis.runCh = chRender;', ctx);

(async () => {
  status = {
    model: 'B30', fw_version: 'test', safe_start: { active: true, hashing_allowed: false },
    hashrate_ths: 0, power_w: 0, hashrate_1h_ths: null, expected_ths: 0, efficiency_jth: 0,
    work_mode_name: 'Normal', chains: [{ set_freq_mhz: 600, set_volt_mv: 3240 }]
  };
  await ctx.runPoll();
  assert.strictEqual($('d_exp').textContent, '--');
  assert.strictEqual($('d_eff').textContent, '--');
  assert.strictEqual($('d_hr1h').textContent, '1h average: --');
  assert.strictEqual($('d_wm').textContent, 'Safe start');
  assert.strictEqual($('d_wms').textContent, 'Eco on Start hashing');
  assert.strictEqual($('d_mode').textContent, 'Mode: Safe start');

  ctx.runCh(stale);
  assert($('chBody').innerHTML.includes('>Off<'));
  assert(!$('chBody').innerHTML.includes('Weak'));
  assert.strictEqual($('chSummary').textContent, 'All chips off');

  ctx.lastStatus = status = Object.assign({}, status, {
    safe_start: { active: false, hashing_allowed: true },
    hashrate_ths: 17, power_w: 255, hashrate_1h_ths: 16.5, expected_ths: 17.5, efficiency_jth: 15,
    work_mode_name: 'Eco', chains: [{ set_freq_mhz: 460, set_volt_mv: 3060 }]
  });
  await ctx.runPoll();
  assert.strictEqual($('d_exp').innerHTML, '17.50<small>TH/s</small>');
  assert.strictEqual($('d_eff').innerHTML, '15.0<small>J/TH</small>');
  assert.strictEqual($('d_hr1h').textContent, '1h average: 16.50 TH/s');
  assert.strictEqual($('d_wm').textContent, 'Eco');
  assert.strictEqual($('d_wms').textContent, '460 MHz / 3.06 V');
  ctx.runCh(stale);
  assert($('chBody').innerHTML.includes('Weak: low hashrate'), 'normal mining still flags weak chips');
  console.log('ALL SAFE START WEB UI TESTS PASSED!');
})().catch(e => { console.error(e); process.exit(1); });
