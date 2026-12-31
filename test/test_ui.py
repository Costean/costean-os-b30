import base64
import re, pathlib

html = (pathlib.Path(__file__).resolve().parent.parent / "main" / "web_ui.html").read_text()

required = [
    "COSTEAN OS",
    "/api/status",
    "/api/config",
    "/api/logs",
    "/api/ota",
    "/api/reboot",
    "/api/factory-reset",
    "public-pool.io",
    "costean-b30",
    "Ethernet (W5500)",
    "Wi-Fi",
    "Eco (460 MHz / 3.06 V)",
    "Normal (600 MHz / 3.24 V)",
    "Turbo (740 MHz / 3.50 V)",
    "BLOCK FOUND",
    # dashboard
    "/api/history",
    "hrChart",
    "Hashrate history",
    "1h average",
    "Expected",
    "Best difficulty (all-time)",
    "Last share",
    "Recent events",
    "Last restart",
    "Warming up",
    "Safety shutdown",
    "Pool down",
    "setInterval(pollStatus, 5000)",
    # per-board tuning
    "Synchronized (both boards)",
    "Independent per board",
    "chain_freq_mhz",
    "chain_volt_mv",
    "tune_independent",
]
required += [
    # multi-protocol, 4 saved slots, split pool & failover
    "Primary Pool", "Backup Pool", "Split Pool", "Single Pool",
    "Stratum V1 + TLS", "Stratum V2", "Allow self-signed / skip verification",
    "Connect without authority key", "Authority public key (base58check)",
    "Use as Primary", "Use as Backup", "Use in Split",
    "active_pool", "On backup", "failover_count",
    "last_switch_unix", "saveSlotEditor()", "applyRouting()",
]
for r in required:
    assert r in html, f"Missing required UI string: {r}"
assert "cdn" not in html and "https://" not in html, "UI must not load external resources"
for r in required:
    assert r in html, f"Missing required UI string: {r}"

assert html.count("<section ") == html.count("</section>"), "Unbalanced <section> tags"
assert html.count("<script>") == 1 and html.count("</script>") == 1, "Script tag mismatch"

# Case-insensitive patterns, stored as base64 of their lowercase form.
encoded_patterns = [
    "aGFybG8=",
    "XGJ0aG9yXGI=",
    "aGFtbWVy",
    "azNiYXo=",
    "enNvbG8=",
    "NDQ6YjE6NzY6YTY6Mjg6NWM=",
    "em5nbG9kcDY=",
    "NXRyYXR1bQ==",
    "YXhlZm9yZ2U=",
    "enlrb3Ju",
    "MTkyXC4xNjhcLjBcLjcz",
    "ZmxfYjMw",
]
banned_patterns = [base64.b64decode(x).decode("utf-8") for x in encoded_patterns]
root = pathlib.Path(__file__).resolve().parent.parent
for p in root.rglob("*"):
    if p.is_file() and "build-b30" not in p.parts and "managed_components" not in p.parts and ".git" not in p.parts and "libsecp256k1" not in p.parts and p.name != "test_ui.py":
        txt = p.read_text(errors="ignore")
        for pat in banned_patterns:
            assert not re.search(pat, txt, re.I), f"Banned pattern {pat!r} found in {p}"

src = root / "main"
ws = (src / "web_server.c").read_text()
for r in ["/api/history", "hashrate_1h_ths", "expected_ths", "best_diff_alltime", "last_share_age_s",
          "reset_reason", "chip_stats", "hw_error_pct", "set_volt_mv", "tune_independent", "events"]:
    assert r in ws, f"Missing API field in web_server.c: {r}"
cs = (src / "config_store.c").read_text()
for k in ["tune_ind", "freq_c0", "freq_c1", "volt_c0", "volt_c1"]:
    assert k in cs, f"Missing NVS key {k}"

for k in ["active_pool", "failover_count", "last_switch_unix", "last_switch_age_s",
          "backup_enabled", "backup_host", "backup_port", "backup_wallet", "backup_pass", "pools"]:
    assert k in ws, f"Missing failover API field in web_server.c: {k}"
for k in ["bk_en", "bk_host", "bk_port", "bk_wallet", "bk_pass"]:
    assert k in cs, f"Missing NVS key {k}"
ids = re.findall(r'\bid="([^"]+)"', html)
assert len(ids) == len(set(ids)), "Duplicate HTML ids"
for ident in re.findall(r"\$\('([^']+)'\)", html):
    assert ident in ids, f"Script references missing element {ident}"
board = (src / "board_b30.h").read_text()
assert '#define COSTEAN_DEFAULT_POOL_HOST "public-pool.io"' in board
assert '#define COSTEAN_DEFAULT_POOL_PORT 21496' in board
assert '#define COSTEAN_DEFAULT_WALLET    ""' in board
import shutil, subprocess, tempfile
if shutil.which("node"):
    script = html.split("<script>")[1].split("</script>")[0]
    with tempfile.NamedTemporaryFile("w", suffix=".js") as t:
        t.write(script); t.flush()
        subprocess.run(["node", "--check", t.name], check=True)

assert '"1.0.0"' in board, "Version is not 1.0.0"
assert 'set(PROJECT_VER "1.0.0")' in (src.parent / "CMakeLists.txt").read_text()


for k in ["pool_slots", "pool_mode", "primary_slot", "backup_slot", "split_slot_a", "split_slot_b",
          "split_pct_a", "protocol_badge", "encryption", "tls_skip_verify", "sv2_pubkey", "sv2_allow_nokey"]:
    assert k in ws, f"Missing API field in web_server.c: {k}"
for k in ["p_ver", "p_mode", "p_prim", "p_bkp", "p_spa", "p_spb", "p_spct"]:
    assert k in cs, f"Missing NVS key {k}"
for el in ["pm_single", "pm_split", "slotGrid", "sp_slider", "ed_proto", "ed_tls_skip", "ed_v2_key", "ed_v2_nokey"]:
    assert el in ids, f"Missing UI element {el}"

# Network tab
net = html.split('<section id="net"', 1)[1].split("</section>", 1)[0]
for el in ["ndLive", "ndEth", "ndWifi", "ndScanBtn", "ndScanList", "ndTestActive", "ndTestRows",
           "ndLatency", "ndIfTraffic", "ndPoolTraffic", "ndEvents", "ndRssiChart", "ndLatChart",
           "ndNtp1", "ndNtp2", "ndZone", "ndCustom", "ndSync", "ndLastSync", "ndNow",
           "c_host", "c_ssid", "c_wpass", "e_dhcp", "e_ip", "e_mask", "e_gw", "e_dns",
           "w_dhcp", "w_ip", "w_mask", "w_gw", "w_dns"]:
    assert ('id="' + el + '"') in net, "Missing Network tab element " + el
for k in ["/api/net/status", "/api/net/history", "/api/wifi/scan", "/api/pool/test", "/api/time", "/api/events"]:
    assert ("ndFetch('" + k + "'") in html, "Network UI does not request " + k
    assert ('"' + k + '"') in ws, "Missing network API " + k
for k in ["America/Toronto", "EST5EDT,M3.2.0,M11.1.0", "Custom POSIX time zone", "Save Network (Reboot to Apply)",
          "el.disabled=dhcp", "ndValidateSettings()", "$('c_wpass').focus()", "last_is_probe", "probe_mask",
          "Number(b.rssi)-Number(a.rssi)", "ndRefresh();"]:
    assert k in html, "Missing UI behavior " + k
assert "Pool latency" in html and 'id="p_latency"' in html
assert '<canvas class="nd-spark"' in html and '<canvas class="nd-chart"' in html
assert "CosteanLogs.setZone(t.tz,t.zone)" in html

# Block Found, Discord alerts and restart reports
for el in ["blockBanner", "bfDismiss", "bfDiff", "bfNet", "bfPool", "bfTime", "p_bl", "p_bl_session",
           "bfTestCard", "bfTestSeconds", "bfTestBtn", "bfTestMsg", "dcCard", "dcWebhook", "dcEnabled",
           "dcBlock", "dcBest", "dcOffline", "dcHot", "dcStatus", "dcSave", "dcTest", "dcMsg", "rrCard", "rrBody"]:
    assert ('id="' + el + '"') in html, "Missing UI element " + el
for k in ["/api/block/dismiss", "/api/block/test", "/api/discord", "/api/discord/test", "/api/restart",
          "status", "b.pending", "s.last_restart", "webhook_preview"]:
    assert k in html, "Missing UI reference " + k
for k in ["/api/block/dismiss", "/api/block/test", "/api/discord", "/api/discord/test", "/api/restart"]:
    assert ('"' + k + '"') in ws, "Missing API " + k
sys_html = html.split('<section id="sys"', 1)[1].split("</section>", 1)[0]
for el in ["bfTestCard", "dcCard"]:
    assert ('id="' + el + '"') in sys_html
logs_html = html.split('<section id="logs"', 1)[1].split("</section>", 1)[0]
assert logs_html.index('id="rrCard"') < logs_html.index('class="card diagcard"')
assert html.index('id="blockBanner"') < html.index('<section id="dash"')
assert 'id="bfTestSeconds" type="number" min="5" max="120" step="1" value="30"' in html
assert 'id="dcWebhook" type="password"' in html
assert "c.webhook_preview" in html and "c.webhook)" not in html
assert "Blocks found (lifetime)" in html
assert '#dash .failovertable{table-layout:fixed;width:100%;max-width:100%}' in html

# schedule and standby
dash9 = html.split('<section id="dash"', 1)[1].split("</section>", 1)[0]
tune9 = html.split('<section id="tune"', 1)[1].split("</section>", 1)[0]
for el in ["standbyBanner", "standbyText", "standbyPhase", "standbyResume", "standbyWarnings",
           "dashScheduleBar", "dashSchedule", "standbyStart", "standbyMsg", "dashStandbyTimeout"]:
    assert ('id="' + el + '"') in dash9, "Missing dashboard element " + el
for el in ["scheduleCard", "schClock", "schClockWarn", "schFields", "schEnabled", "schFan", "schFanVal",
           "schCount", "schWindows", "schAdd", "schReload", "schSave", "schMsg"]:
    assert ('id="' + el + '"') in tune9, "Missing schedule element " + el
assert html.index('id="blockBanner"') < html.index('id="standbyBanner"')
assert 'type="range" id="schFan" min="15" max="100" step="1" value="20"' in tune9
for k in ["/api/schedule", "/api/standby", "/api/resume"]:
    assert ("'" + k + "'") in html, "UI does not request " + k
    assert ('"' + k + '"') in ws, "Missing API " + k
for k in ["sb.mode!=='run'", "sb.shutdown_failed", "sb.hold_timed_out", "Stopping jobs", "Lowering clocks",
          "Lowering voltage", "Power stages off", "Cooling (fans ", "In standby", "Starting up",
          "confirm('Put the miner into standby?", "e.status===409", "setTimeout", "},1500)",
          "'Sun','Mon','Tue','Wed','Thu','Fri','Sat'", "['saved','Saved profile']", "overnight",
          "windows:windows"]:
    assert k in html, "Missing UI behavior " + k
assert "sb9Render(s);" in html and "if(id==='tune') sch9Load(false);" in html
dismiss9 = html.split("async function bf8Dismiss()", 1)[1].split("async function bf8Test()", 1)[0]
assert "/api/standby" not in dismiss9 and "/api/resume" not in dismiss9

# Wi-Fi setup by QR code or broadcast setup network
net10 = html.split('<section id="net"', 1)[1].split("</section>", 1)[0]
assert 'id="su10Card"' in net10 and "<h2>Setup Wi-Fi" in net10, "Missing Setup Wi-Fi card on Network tab"
card10 = net10.split('id="su10Card"', 1)[1].split("<h2 class=\"nd-settings-title\"", 1)[0]
for el in ["su10State", "su10On", "su10Ssid", "su10Clients", "su10Left", "su10Start", "su10Stop", "su10QrJoin", "su10QrPage"]:
    assert ('id="' + el + '"') in card10, "Missing setup card element " + el
for k in ["/api/setup/status", "/api/setup/start", "/api/setup/stop", "/api/setup/qr"]:
    assert ("'" + k + "'") in html, "UI does not request " + k
    assert ('"' + k + '"') in ws, "Missing API " + k
assert "su10Refresh();" in html
setup10 = (src / "setup_page.html").read_text()
for k in ['name="viewport"', 'id="nets"', 'id="ssid"', 'id="pass"', 'id="showBtn"', 'id="hidden"',
          "Save &amp; Connect", "/api/wifi/scan", "/api/setup/wifi", "/api/setup/status", "Connected: ", "id=\"ipmode\""]:
    assert k in setup10, "Missing setup page feature " + k
assert '"setup_page.html"' in (src / "CMakeLists.txt").read_text()
for k in ['"/setup"', '"/api/setup/wifi"', "Finish Wi-Fi setup first", "HTTP/"]:
    if k != "HTTP/":
        assert k in ws, "Missing web server behavior " + k
assert "AF_INET6" in ws, "Setup AP detection must handle dual-stack sockets"
assert (src.parent / "components" / "qrcodegen" / "LICENSE").is_file()
with tempfile.NamedTemporaryFile("w", suffix=".js") as t:
    t.write(setup10.split("<script>")[1].split("</" + "script>")[0]); t.flush()
    subprocess.run(["node", "--check", t.name], check=True)
mgr10 = (src / "setup_mgr.c").read_text()
assert "B30_BTN_RST_GPIO" in mgr10
for k in ["tps546", "emc2302", "bm1373", "tune_mgr_on", "factory_reset"]:
    assert k not in mgr10, "Setup/button task must not touch " + k

assert "IP_EVENT_AP_STAIPASSIGNED" in mgr10 and "WIFI_EVENT_AP_STADISCONNECTED" in mgr10
assert "WIFI_EVENT_AP_STACONNECTED" not in mgr10, "Association alone must not advance the LCD setup screen"
assert "esp_wifi_ap_get_sta_list" in mgr10 and "setup_mgr_lcd_step2" in (src / "main.c").read_text()
lcd12 = (src / "lcd_ui_lvgl.c").read_text()
for k in ["Join setup Wi-Fi", "Open setup page", "Hold 2 s to dismiss", "Scan to open dashboard"]:
    assert k in lcd12, "Missing LVGL LCD text: " + k
assert "lv_init()" in (src / "lcd_st7789.c").read_text(), "lcd_st7789.c must initialize LVGL"
assert "one large QR code at a time" in card10, "Setup card must describe the two-step LCD flow"

# touch UI, auto-rotate & RGB lighting
for k in ["/api/lighting", "/api/display"]:
    assert ("'" + k + "'") in html, "UI does not request " + k
    assert ('"' + k + '"') in ws, "Missing API " + k
for k in ["lcd_dim", "lcd_rot", "led0_on", "led0_fx", "led0_rgb", "led0_br", "led_stby", "led_qon", "led_qs", "led_qe"]:
    assert ('"' + k + '"') in cs, "Missing NVS key " + k
for el in ["lightingCard", "ltEnabled", "ltEffect", "ltColor", "ltBright", "ltStandbyOff", "ltQuietOn",
           "ltQuietStart", "ltQuietEnd", "ltSave", "displayCard", "dspBright", "dspDim", "dspRot", "dspSave"]:
    assert ('id="' + el + '"') in sys_html, "Missing System tab element " + el

# schedule quick day selection
sch13 = html.split("function sch9Draw()")[1].split("function sch9Show(")[0]
assert "const SCH9_DAYS=['Sun','Mon','Tue','Wed','Thu','Fri','Sat'];" in html
assert "const SCH9_QUICK=[['Every day',127],['Weekdays',62],['Weekends',65],['Clear',0]];" in html
assert sch13.index(">Days</div>") < sch13.index('class="sch-quick"') < sch13.index('class="sch-days"')
for k in ['data-day=', 'data-quick-days=', 'aria-pressed=', "w.days=Number(b.dataset.quickDays)",
          "w.days^=bit", "(w.days&127)===Number(b.dataset.quickDays)", "syncDays();"]:
    assert k in sch13, "Missing schedule quick day selection: " + k
assert sch13.count("syncDays();") == 2
assert ".sch-quick button.on{" in html

print("ALL WEB UI SMOKE & BANNED-STRING SOURCE CHECKS PASSED!")
