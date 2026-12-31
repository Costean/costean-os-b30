// Executes the actual Logs tab parser from main/web_ui.html.
const fs = require('fs');
const vm = require('vm');
const assert = require('assert');
const path = require('path');

const html = fs.readFileSync(path.join(__dirname, '..', 'main', 'web_ui.html'), 'utf8');
function section(start, end) {
  const a = html.indexOf(start), b = html.indexOf(end, a + start.length);
  assert(a >= 0 && b > a, 'Missing UI section: ' + start);
  return html.slice(a, b);
}
const top = [...html.matchAll(/^(?:async\s+)?function\s+(\w+)\s*\(/gm)].map(m => m[1]);
const dup = top.filter((n, i) => top.indexOf(n) !== i);
assert.deepStrictEqual(dup, [], 'Duplicate top-level UI functions');

const ctx = { console };
vm.createContext(ctx);
vm.runInContext(
  section('function stripAnsi(value){', 'const esc =') +
  section('const CosteanLogs = (() => {', 'let logsRaw =') +
  '\nthis.L = CosteanLogs;', ctx);
const L = ctx.L;
const plain = x => JSON.parse(JSON.stringify(x));

const epoch = Date.UTC(2026, 11, 30, 3, 0, 0) / 1000; // Dec 29, 10:00 PM Toronto
const meta = { clock_valid: true, now_utc: epoch + 120, uptime_ms: 120000, boot_epoch_s: epoch };
const raw = [
  '[02:58:00] I (1000) net_mgr: previous connection',
  '--- SYSTEM RESTART ---',
  '[+00001.0] \x1b[0;32mI (1000) costean_b30: Starting at host:3336\x1b[0m',
  '[03:00:02] \x1b[0;33mW (2000) safety: Board temperature high\x1b[0m',
  '[03:00:03] [0;31mE (3000) stratum: Primary connection lost[0m',
  '[03:00:04] D (4000) radio: debug detail',
  '[03:00:05] V (5000) radio: verbose detail',
  '[03:00:06] I (6000) stratum: Share accepted by public-pool.io (total 1)',
  '[03:00:07] W (7000) stratum: Share rejected by public-pool.io',
  '[03:00:08] I (8000) asic_result: nonce found',
  'plain unstructured line',
  ''
].join('\r\n');

const rows = L.parseLogText(raw, meta);
assert.strictEqual(rows.length, 11);
assert.strictEqual(rows[0].prevBoot, true);
assert.strictEqual(rows[0].timeText, '21:58:00');
assert.strictEqual(rows[1].kind, 'restart');
assert.deepStrictEqual(plain(rows.slice(2, 6).map(r => [r.level, r.tag, r.message])), [
  ['info', 'costean_b30', 'Starting at host:3336'],
  ['warn', 'safety', 'Board temperature high'],
  ['error', 'stratum', 'Primary connection lost'],
  ['debug', 'radio', 'debug detail']
]);
assert.strictEqual(rows[2].timeText, 'Dec 29 22:00:01');
assert.strictEqual(rows[2].uptimeMs, 1000);
assert.strictEqual(rows[2].prevBoot, false);
assert.strictEqual(rows[6].level, 'debug');
assert.strictEqual(rows[10].kind, 'raw');
assert.strictEqual(rows[10].message, 'plain unstructured line');
assert(!JSON.stringify(rows).includes('\\u001b'));
assert.strictEqual(JSON.stringify(rows).includes('[0;'), false);

const noClock = L.parseLogText('I (65000) net_mgr: no clock\n[03:00:00] E (1) x: no metadata\n', {});
assert.strictEqual(noClock[0].timeText, 'up +00:01:05');
assert.strictEqual(noClock[1].level, 'error');
assert.strictEqual(L.parseLogText('', meta).length, 0);
assert.strictEqual(L.fmtUptime(90061000), '+1d 01:01:01');

const msgs = f => Array.from(f.visible, r => r.kind === 'restart' ? '<restart>' : r.message);
let f = L.filterLogs(rows, {});
assert.strictEqual(f.totalLogLines, 10);
assert.strictEqual(f.hiddenShares, 3);
assert.strictEqual(f.visible.filter(r => r.kind !== 'restart').length, 7);
f = L.filterLogs(rows, { showShares: true });
assert.strictEqual(f.hiddenShares, 0);
assert.strictEqual(f.visible.length, 11);
f = L.filterLogs(rows, { level: 'warn' });
assert.deepStrictEqual(msgs(f), ['Board temperature high', 'Primary connection lost']);
f = L.filterLogs(rows, { level: 'warn', showShares: true });
assert.strictEqual(f.visible.length, 3);
f = L.filterLogs(rows, { level: 'error' });
assert.deepStrictEqual(msgs(f), ['Primary connection lost']);
f = L.filterLogs(rows, { search: '  BOARD  ' });
assert.deepStrictEqual(msgs(f), ['Board temperature high']);
f = L.filterLogs(rows, { search: 'STRATUM' });
assert.deepStrictEqual(msgs(f), ['Primary connection lost']);
f = L.filterLogs(rows, { search: 'stratum', showShares: true });
assert.strictEqual(f.visible.length, 3);
f = L.filterLogs(rows, { search: 'stratum', level: 'error', showShares: true });
assert.deepStrictEqual(msgs(f), ['Primary connection lost']);
assert.strictEqual(L.filterLogs(rows, { search: '[.*' }).visible.length, 0);

const events = [
  { seq: 1, category: 'network', severity: 'warn', message: 'Ethernet down', prev_boot: true, epoch_s: 0, uptime_ms: 2000 },
  { seq: 2, category: 'pool', severity: 'info', message: 'V2 connected', prev_boot: false, epoch_s: epoch + 3, uptime_ms: 3000 },
  { seq: 3, category: 'failover', severity: 'warn', message: 'Switched to backup', prev_boot: false, epoch_s: 0, uptime_ms: 4000 },
  { seq: 4, category: 'safety', severity: 'error', message: 'Overheat', prev_boot: false, epoch_s: epoch + 5, uptime_ms: 5000 },
  { seq: 5, category: 'tuning', severity: 'info', message: 'Settings saved', prev_boot: false, epoch_s: epoch + 6, uptime_ms: 6000 },
  { seq: 6, category: 'system', severity: 'info', message: 'Started', prev_boot: false, epoch_s: epoch + 7, uptime_ms: 7000 }
];
const seqs = c => Array.from(L.filterEvents(events, c), e => e.seq);
assert.deepStrictEqual(seqs('all'), [1,2,3,4,5,6]);
assert.deepStrictEqual(seqs('pool'), [2,3]);
assert.deepStrictEqual(seqs('safety'), [4]);
assert.deepStrictEqual(seqs('tuning'), [5]);
assert.deepStrictEqual(seqs('system'), [1,6]);
assert.deepStrictEqual(Array.from(L.filterEvents(null, 'all')), []);

const expRows = L.parseLogText(
  '[02:58:00] W (1000) net_mgr: old warning\n--- SYSTEM RESTART ---\n' +
  '\x1b[0;32mI (1000) stratum: Share accepted by public-pool.io (total 1)\x1b[0m\nraw note\n', meta);
const diag = {
  fw_version: '1.0.0', free_heap: 180000, min_free_heap: 150000,
  reset_reason: 'Power-on', reset_unexpected: false, boot_count: 4, quick_resets: 0,
  uptime_s: 120, network: { eth_up: true, eth_ip: '192.168.1.50', wifi_up: false, ap_active: false },
  nvs_write_errors: 0, nvs_free_entries: 400, esp_temp_c: 44.25, fault_active: false
};
const expected = [
  'Costean OS B30 Diagnostics Log (1.0.0)',
  'Exported: Dec 29 22:02:00 (browser local time)',
  '',
  '=== DIAGNOSTICS ===',
  'Free heap: 180000 (min 150000)',
  'Last restart reason: Power-on',
  'Boots: 4, quick resets: 0',
  'Uptime: +00:02:00',
  'Network: Ethernet up 192.168.1.50, Wi-Fi not connected',
  'Settings storage: 0 write errors, 400 free entries',
  'ESP32 temperature: 44.5 C',
  'Safety: no active fault',
  '',
  '=== EVENT TIMELINE ===',
  '[up +00:00:02] [prev boot] [WARN] [network] Ethernet down',
  '[Dec 29 22:00:03] [INFO] [pool] V2 connected',
  '[Dec 29 22:00:04] [WARN] [failover] Switched to backup',
  '',
  '=== SYSTEM LOGS ===',
  '[21:58:00] [prev boot] [WARN] net_mgr: old warning',
  '--- SYSTEM RESTART ---',
  '[Dec 29 22:00:01] [INFO] stratum: Share accepted by public-pool.io (total 1)',
  'raw note',
  ''
].join('\n');
diag.esp_temp_c = 44.5;
assert.strictEqual(L.buildExport(events.slice(0,3), expRows, meta, diag), expected);

assert.strictEqual(L.buildExport([], [], { uptime_ms: 3000 }, null),
  'Costean OS B30 Diagnostics Log\nExported at uptime +00:00:03 (clock not synced)\n\n' +
  '=== EVENT TIMELINE ===\n(no events recorded)\n\n=== SYSTEM LOGS ===\n');
assert.strictEqual(L.exportFilename(new Date(2026, 0, 2, 3, 4, 5)), 'costean-b30-logs-2026-01-02-030405.txt');
console.log('ALL LOG PARSING, FILTERING & EXPORT TESTS PASSED!');
