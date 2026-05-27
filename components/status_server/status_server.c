#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "mqtt_bridge.h"
#include "server_bridge.h"
#include "status_server.h"
#include "whitelist.h"
#include "cJSON.h"

extern void trigger_factory_reset(void);

static const char *TAG = "STATUS";
static httpd_handle_t s_httpd = NULL;
static bool s_auth_required = false;
static char s_auth_expected[160];

#define CFG_NS           "ikcfg"
#define KEY_WIFI_SSID    "wifi_ssid"
#define KEY_WIFI_PASS    "wifi_pass"
#define KEY_APP_USER     "app_user"
#define KEY_APP_PASS     "app_upass"
#define KEY_BASE_NAME    "base_name"
#define KEY_MQTT_URI     "mqtt_uri"
#define KEY_MQTT_USER    "mqtt_user"
#define KEY_MQTT_PASS    "mqtt_pass"
#define KEY_SERVER_URL   "srv_url"
#define KEY_API_KEY      "srv_key"

static const char ROOT_HTML[] =
    "<!doctype html>\n"
    "<html lang=\"en\">\n"
    "<head>\n"
    "  <meta charset=\"utf-8\">\n"
    "  <meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
    "  <title>IntelliKeep Base Station</title>\n"
    "  <style>\n"
    "    :root{--navy:#0b1b2b;--navy-2:#0f253a;--gold:#ffd34d;--text:#e6edf3;--muted:#9fb1c3;--card:#12263b;--btn:#20364f;--shadow:0 12px 32px rgba(0,0,0,.35)}\n"
    "    *{box-sizing:border-box;font-family:Inter,system-ui,-apple-system,Segoe UI,Roboto,Arial,sans-serif}body{margin:0;background:linear-gradient(180deg,var(--navy),var(--navy-2));color:var(--text);min-height:100vh;display:flex;flex-direction:column}a{color:inherit}\n"
    "    .container{max-width:1100px;margin:0 auto;padding:0 20px}header.site-header{position:sticky;top:0;background:rgba(11,27,43,.78);backdrop-filter:blur(10px);border-bottom:1px solid rgba(255,255,255,.08);z-index:20}header .container{display:flex;align-items:center;justify-content:space-between;height:70px}\n"
    "    .brand{display:flex;align-items:center;gap:14px;font-weight:700;letter-spacing:.3px}.brand .logo{width:42px;height:42px;border-radius:12px;background:rgba(255,255,255,.08);display:flex;align-items:center;justify-content:center;font-weight:800;color:var(--gold)}.subtitle{display:block;font-size:.8rem;font-weight:500;color:var(--muted)}\n"
    "    .alert-banner{background:rgba(255,83,83,.15);border:2px solid rgba(255,83,83,.6);border-radius:16px;padding:20px 24px;margin:0 auto 24px;max-width:960px;color:#ff7d7d;font-size:1.3rem;font-weight:700;text-align:center;display:none}.alert-banner.show{display:block}.alert-list{margin-top:12px;font-size:1.05rem;font-weight:600}\n"
    "    tr.missing{background:rgba(255,83,83,.12)!important;border-left:3px solid #ff7d7d}tr.missing td{color:#ff9d9d}\n"
    "    main{flex:1} .hero{position:relative;padding:84px 0 64px} .hero-inner{max-width:780px} .hero h1{margin:0;font-size:2.75rem;line-height:1.1} .hero .accent{color:var(--gold)} .lead{color:var(--muted);margin:18px 0 0;font-size:1.1rem} .cta-group{margin-top:28px;display:flex;flex-wrap:wrap;gap:12px} .btn{padding:12px 20px;border-radius:14px;border:1px solid transparent;background:var(--btn);color:var(--text);text-decoration:none;font-weight:600;cursor:pointer;transition:transform .08s ease,box-shadow .08s ease} .btn:hover{transform:translateY(-1px);box-shadow:0 8px 18px rgba(0,0,0,.25)} .btn-primary{background:var(--gold);color:#1a1300} .btn-outline{background:transparent;border-color:rgba(255,255,255,.2)} .btn-small{padding:6px 12px;font-size:.82rem;border-radius:8px;border:1px solid transparent;cursor:pointer;transition:all .08s ease} .btn-danger{background:#dc3545;color:#fff;border-color:#dc3545} .btn-danger:hover{background:#bb2d3b}\n"
    "    .glow{position:absolute;inset:auto 0 0 0;height:200px;background:radial-gradient(70% 70% at 50% 0%,rgba(255,211,77,.28),transparent 60%);filter:blur(38px);pointer-events:none} .panels{padding:0 0 80px} .panel{background:var(--card);border-radius:20px;padding:28px;margin:0 auto 28px;max-width:960px;border:1px solid rgba(255,255,255,.07);box-shadow:var(--shadow)} .panel h2{margin-top:0;font-size:1.6rem} .panel.hidden{display:none} .panel form{display:grid;gap:14px;margin-top:14px} label{font-size:.9rem;color:var(--muted)} input,select,textarea{padding:10px 14px;border-radius:12px;border:1px solid rgba(255,255,255,.14);background:rgba(12,26,40,.75);color:var(--text)} input::placeholder{color:rgba(255,255,255,.3)}\n"
    "    table{width:100%;border-collapse:collapse;margin-top:14px} th,td{padding:10px 12px;text-align:left;font-size:.92rem} th{color:var(--muted);font-weight:600;border-bottom:1px solid rgba(255,255,255,.08)} tr:nth-child(even){background:rgba(255,255,255,.02)} .badge{display:inline-block;padding:4px 10px;border-radius:999px;font-size:.75rem;font-weight:600;background:rgba(255,255,255,.08);color:var(--muted)} .status-good{color:#5fe3a1} .status-warn{color:#ffd34d} .status-bad{color:#ff7d7d}\n"
    "    .settings-grid{display:grid;gap:22px;grid-template-columns:repeat(auto-fit,minmax(260px,1fr))} .danger-zone{margin-top:18px;padding:18px;border-radius:16px;border:1px solid rgba(255,83,83,.6);background:rgba(255,83,83,.08)} .danger-zone h3{margin:0 0 6px;color:#ff7d7d} .note{font-size:.82rem;color:var(--muted)} .hint{font-size:.85rem;color:var(--muted);margin-top:6px} .toast{position:fixed;left:50%;bottom:24px;transform:translateX(-50%);background:rgba(12,26,40,.95);padding:14px 20px;border-radius:14px;border:1px solid rgba(255,255,255,.12);min-width:220px;max-width:420px;text-align:center;opacity:0;pointer-events:none;transition:opacity .2s ease;z-index:200} .toast.show{opacity:1} .toast.error{border-color:rgba(255,83,83,.6);color:#ff7d7d}\n"
    "    footer{border-top:1px solid rgba(255,255,255,.06);padding:22px 0;color:var(--muted);font-size:.85rem} footer .container{display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:10px}\n"
    "    @media(max-width:720px){.hero h1{font-size:2.2rem}.settings-grid{grid-template-columns:1fr}.cta-group{gap:10px}}\n"
    "  </style>\n"
    "</head>\n"
    "<body>\n"
    "  <header class=\"site-header\">\n"
    "    <div class=\"container\">\n"
    "      <div class=\"brand\">\n"
    "        <div class=\"logo\">IK</div>\n"
    "        <div>IntelliKeep<span class=\"subtitle\">Base Station</span></div>\n"
    "      </div>\n"
    "      <div class=\"badge\" id=\"cloud-status\">Cloud sync -</div>\n"
    "      <div class=\"badge\" id=\"status-uptime\">Uptime -</div>\n"
    "    </div>\n"
    "  </header>\n"
    "  <main>\n"
    "    <section class=\"hero\">\n"
    "      <div class=\"container hero-inner\">\n"
    "        <h1><span class=\"accent\" id=\"base-name\">IntelliKeep</span> Hub</h1>\n"
    "        <p class=\"lead\" id=\"status-summary\">Loading status...</p>\n"
    "        <div class=\"cta-group\">\n"
    "          <button class=\"btn btn-primary\" data-panel=\"add\">Add a Tag</button>\n"
    "          <button class=\"btn btn-outline\" data-panel=\"devices\">Tracked Devices</button>\n"
    "          <button class=\"btn btn-outline\" data-panel=\"settings\">Settings</button>\n"
    "        </div>\n"
    "      </div>\n"
    "      <div class=\"glow\"></div>\n"
    "    </section>\n"
    "    <div class=\"container panels\">\n"
    "      <div class=\"alert-banner\" id=\"missing-alert\">\n"
    "        <div>MISSING TAGS DETECTED</div>\n"
    "        <div class=\"alert-list\" id=\"missing-list\"></div>\n"
    "      </div>\n"
    "      <section class=\"panel\" id=\"panel-add\">\n"
    "        <h2>Add a Tag</h2>\n"
    "        <p class=\"note\">Manually enroll a BLE tag by MAC address. Names help you recognise devices in the dashboard.</p>\n"
    "        <form id=\"add-tag-form\">\n"
    "          <div>\n"
    "            <label for=\"mac\">Mac Address</label>\n"
    "            <input id=\"mac\" name=\"mac\" placeholder=\"AA:BB:CC:DD:EE:FF\" required pattern=\"^([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}$\">\n"
    "          </div>\n"
    "          <div>\n"
    "            <label for=\"tag-name\">Name</label>\n"
    "            <input id=\"tag-name\" name=\"name\" placeholder=\"Front Door\" maxlength=\"31\">\n"
    "          </div>\n"
    "          <button class=\"btn btn-primary\" type=\"submit\">Save Tag</button>\n"
    "        </form>\n"
    "        <p class=\"hint\">Tags broadcast their status regularly - they'll appear in the list once seen.</p>\n"
    "      </section>\n"
    "      <section class=\"panel hidden\" id=\"panel-devices\">\n"
    "        <h2>Tracked Devices</h2>\n"
    "        <p class=\"note\">Latest telemetry from registered tags. Data refreshes every few seconds.</p>\n"
    "        <div id=\"devices-empty\">No tags have reported in yet.</div>\n"
    "        <table id=\"devices-table\" class=\"hidden\">\n"
    "          <thead>\n"
    "            <tr><th>Name</th><th>MAC</th><th>Status</th><th>Last Seen</th><th>Battery</th><th>Signal</th></tr>\n"
    "          </thead>\n"
    "          <tbody></tbody>\n"
    "        </table>\n"
    "      </section>\n"
    "      <section class=\"panel hidden\" id=\"panel-settings\">\n"
    "        <h2>Settings</h2>\n"
    "        <div class=\"settings-grid\">\n"
    "          <form id=\"mqtt-form\">\n"
    "            <h3>MQTT Bridge</h3>\n"
    "            <div>\n"
    "              <label for=\"mqtt-uri\">Broker URI</label>\n"
    "              <input id=\"mqtt-uri\" name=\"uri\" placeholder=\"mqtts://broker.example.com\">\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"mqtt-user\">Username</label>\n"
    "              <input id=\"mqtt-user\" name=\"user\">\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"mqtt-pass\">Password <span class=\"note\" id=\"mqtt-pass-note\"></span></label>\n"
    "              <input id=\"mqtt-pass\" name=\"pass\" type=\"password\" autocomplete=\"new-password\">\n"
    "            </div>\n"
    "            <div class=\"cta-group\">\n"
    "              <button class=\"btn btn-primary\" type=\"submit\">Save MQTT</button>\n"
    "              <button class=\"btn btn-outline\" type=\"button\" id=\"mqtt-clear\">Clear</button>\n"
    "            </div>\n"
    "          </form>\n"
    "          <form id=\"server-form\">\n"
    "            <h3>Server Integration</h3>\n"
    "            <div>\n"
    "              <label>Server URL (hardcoded)</label>\n"
    "              <input value=\"https://intellikeep.net\" disabled style=\"opacity:0.6\">\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"api-key\">API Key <span class=\"note\" id=\"server-status-note\">-</span></label>\n"
    "              <input id=\"api-key\" name=\"key\" type=\"password\" autocomplete=\"new-password\" required>\n"
    "            </div>\n"
    "            <div class=\"cta-group\">\n"
    "              <button class=\"btn btn-primary\" type=\"submit\">Save API Key</button>\n"
    "              <button class=\"btn btn-outline\" type=\"button\" id=\"server-clear\">Clear</button>\n"
    "            </div>\n"
    "          </form>\n"
    "          <form id=\"wifi-form\">\n"
    "            <h3>Wi-Fi &amp; Access</h3>\n"
    "            <div>\n"
    "              <label for=\"wifi-ssid\">Wi-Fi SSID</label>\n"
    "              <input id=\"wifi-ssid\" name=\"ssid\" required>\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"wifi-pass\">Wi-Fi Password</label>\n"
    "              <input id=\"wifi-pass\" name=\"pass\" type=\"password\" autocomplete=\"new-password\">\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"base-friendly\">Base Name</label>\n"
    "              <input id=\"base-friendly\" name=\"bname\" maxlength=\"31\">\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"app-user\">Dashboard Username</label>\n"
    "              <input id=\"app-user\" name=\"user\" maxlength=\"63\">\n"
    "            </div>\n"
    "            <div>\n"
    "              <label for=\"app-pass\">Dashboard Password</label>\n"
    "              <input id=\"app-pass\" name=\"upass\" type=\"password\" autocomplete=\"new-password\">\n"
    "            </div>\n"
    "            <div class=\"cta-group\">\n"
    "              <button class=\"btn btn-primary\" type=\"submit\">Save &amp; Restart</button>\n"
    "            </div>\n"
    "            <p class=\"hint\">Saving Wi-Fi credentials will reboot the base station to reconnect.</p>\n"
    "          </form>\n"
    "        </div>\n"
    "        <div class=\"danger-zone\">\n"
    "          <h3>Danger Zone</h3>\n"
    "          <p class=\"note\">Erase &amp; Restart wipes Wi-Fi, cloud keys, tag list, and local settings.</p>\n"
    "          <div class=\"cta-group\">\n"
    "            <button class=\"btn btn-danger\" type=\"button\" id=\"factory-reset\">Erase &amp; Restart</button>\n"
    "          </div>\n"
    "        </div>\n"
    "      </section>\n"
    "    </div>\n"
    "  </main>\n"
    "  <footer>\n"
    "    <div class=\"container\">\n"
    "      <span>(c) 2025 IntelliKeep by Intellidwell</span>\n"
    "      <span id=\"tags-count\">0 tags registered</span>\n"
    "    </div>\n"
    "  </footer>\n"
    "  <div class=\"toast\" id=\"toast\"></div>\n"
    "  <script>\n"
    "  (function(){\n"
    "    const panels = {add: document.getElementById('panel-add'), devices: document.getElementById('panel-devices'), settings: document.getElementById('panel-settings')};\n"
    "    const buttons = document.querySelectorAll('[data-panel]');\n"
    "    const toast = document.getElementById('toast');\n"
    "\n"
    "    function notify(msg, isError) {\n"
    "      toast.textContent = msg;\n"
    "      toast.className = 'toast' + (isError ? ' error' : '') + ' show';\n"
    "      setTimeout(() => toast.classList.remove('show'), 3500);\n"
    "    }\n"
    "\n"
    "    function showPanel(name) {\n"
    "      Object.entries(panels).forEach(([key, el]) => {\n"
    "        if (el) {\n"
    "          el.classList.toggle('hidden', key !== name);\n"
    "        }\n"
    "      });\n"
    "      buttons.forEach(btn => btn.classList.toggle('btn-primary', btn.dataset.panel === name));\n"
    "    }\n"
    "\n"
    "    buttons.forEach(btn => btn.addEventListener('click', () => showPanel(btn.dataset.panel)));\n"
    "\n"
    "    function prettyAge(ms) {\n"
    "      if (!ms || ms < 0) return '-';\n"
    "      const sec = Math.floor(ms / 1000);\n"
    "      if (sec < 60) return sec + 's ago';\n"
    "      const min = Math.floor(sec / 60);\n"
    "      if (min < 60) return min + 'm ago';\n"
    "      const hr = Math.floor(min / 60);\n"
    "      if (hr < 24) return hr + 'h ago';\n"
    "      const day = Math.floor(hr / 24);\n"
    "      return day + 'd ago';\n"
    "    }\n"
    "\n"
    "    function reasonText(reason) {\n"
    "      const map = {0: 'Timer check-in', 1: 'Tamper', 2: 'NFC Scan', 3: 'Alert'};\n"
    "      return map[reason] || ('Event ' + reason);\n"
    "    }\n"
    "\n"
    "    async function loadInfo() {\n"
    "      try {\n"
    "        const res = await fetch('/api/info');\n"
    "        if (!res.ok) throw new Error('HTTP ' + res.status);\n"
    "        const data = await res.json();\n"
    "        updateInfo(data);\n"
    "      } catch (err) {\n"
    "        notify('Failed to load status: ' + err.message, true);\n"
    "      }\n"
    "    }\n"
    "\n"
    "    function updateInfo(data) {\n"
    "      const summary = [];\n"
    "      if (data.base && data.base.name) {\n"
    "        document.getElementById('base-name').textContent = data.base.name;\n"
    "        summary.push(data.base.name);\n"
    "      } else {\n"
    "        document.getElementById('base-name').textContent = 'IntelliKeep';\n"
    "      }\n"
    "      if (data.network && data.network.ip) {\n"
    "        summary.push('IP ' + data.network.ip);\n"
    "      }\n"
    "      if (data.wifi && data.wifi.ssid) {\n"
    "        summary.push('Wi-Fi ' + data.wifi.ssid);\n"
    "      }\n"
    "      if (data.mqtt) {\n"
    "        const mqttState = data.mqtt.connected ? 'MQTT connected' : (data.mqtt.configured ? 'MQTT offline' : 'MQTT not configured');\n"
    "        summary.push(mqttState);\n"
    "        document.getElementById('mqtt-uri').value = data.mqtt.uri || '';\n"
    "        document.getElementById('mqtt-user').value = data.mqtt.user || '';\n"
    "        document.getElementById('mqtt-pass').value = '';\n"
    "        document.getElementById('mqtt-pass-note').textContent = data.mqtt.has_password ? 'stored - leave blank to keep' : 'optional';\n"
    "      }\n"
    "      const serverNote = document.getElementById('server-status-note');\n"
    "      const serverChip = document.getElementById('cloud-status');\n"
    "      if (data.server) {\n"
    "        let serverState;\n"
    "        if (data.server.connected) {\n"
    "          serverState = 'Cloud connected';\n"
    "        } else if (data.server.configured) {\n"
    "          serverState = 'Cloud offline';\n"
    "        } else {\n"
    "          serverState = 'Cloud not configured';\n"
    "        }\n"
    "        summary.push(serverState);\n"
    "        if (serverNote) serverNote.textContent = serverState;\n"
    "        if (serverChip) {\n"
    "          serverChip.textContent = serverState;\n"
    "          serverChip.classList.remove('status-good', 'status-warn', 'status-bad');\n"
    "          serverChip.classList.add(\n"
    "            data.server.connected ? 'status-good' : (data.server.configured ? 'status-warn' : 'status-bad')\n"
    "          );\n"
    "        }\n"
    "      } else {\n"
    "        if (serverNote) serverNote.textContent = '-';\n"
    "        if (serverChip) {\n"
    "          serverChip.textContent = 'Cloud unknown';\n"
    "          serverChip.classList.remove('status-good', 'status-warn', 'status-bad');\n"
    "        }\n"
    "      }\n"
    "      if (data.base) {\n"
    "        document.getElementById('wifi-ssid').value = data.wifi && data.wifi.ssid ? data.wifi.ssid : '';\n"
    "        document.getElementById('base-friendly').value = data.base.name || '';\n"
    "        document.getElementById('app-user').value = data.base.app_user || '';\n"
    "        document.getElementById('app-pass').value = '';\n"
    "      }\n"
    "      const uptime = document.getElementById('status-uptime');\n"
    "      if (typeof data.uptime_ms === 'number') {\n"
    "        uptime.textContent = 'Uptime ' + prettyAge(data.uptime_ms);\n"
    "      }\n"
    "      document.getElementById('status-summary').textContent = summary.join(' | ') || 'Awaiting data';\n"
    "      if (data.tags) {\n"
    "        document.getElementById('tags-count').textContent = (data.tags.total || 0) + ' tags registered';\n"
    "      }\n"
    "    }\n"
    "\n"
    "    async function loadTags() {\n"
    "      try {\n"
    "        const res = await fetch('/api/tags');\n"
    "        if (!res.ok) throw new Error('HTTP ' + res.status);\n"
    "        const data = await res.json();\n"
    "        renderTags(data.tags || []);\n"
    "      } catch (err) {\n"
    "        notify('Failed to load tags: ' + err.message, true);\n"
    "      }\n"
    "    }\n"
    "\n"
    "    function renderTags(tags) {\n"
    "      const emptyState = document.getElementById('devices-empty');\n"
    "      const table = document.getElementById('devices-table');\n"
    "      const tbody = table.querySelector('tbody');\n"
    "      const alertBanner = document.getElementById('missing-alert');\n"
    "      const missingList = document.getElementById('missing-list');\n"
    "      tbody.innerHTML = '';\n"
    "      if (!tags.length) {\n"
    "        emptyState.classList.remove('hidden');\n"
    "        table.classList.add('hidden');\n"
    "        alertBanner.classList.remove('show');\n"
    "        return;\n"
    "      }\n"
    "      emptyState.classList.add('hidden');\n"
    "      table.classList.remove('hidden');\n"
    "      const missingTags = [];\n"
    "      const MISSING_THRESHOLD_MS = 12.5 * 60 * 1000;\n"
    "      tags.forEach(tag => {\n"
    "        const tr = document.createElement('tr');\n"
    "        const isMissing = tag.seen && tag.age_ms > MISSING_THRESHOLD_MS;\n"
    "        if (isMissing) {\n"
    "          tr.classList.add('missing');\n"
    "          missingTags.push(tag.name || tag.mac);\n"
    "        }\n"
    "        const status = tag.seen ? reasonText(tag.reason) : 'Waiting for data';\n"
    "        const ageText = tag.seen ? prettyAge(tag.age_ms) : 'Never';\n"
    "        const batteryText = tag.seen ? (tag.battery + '%' + (tag.tamper ? ' !' : '')) : '-';\n"
    "        const rssiText = tag.seen ? (tag.rssi + ' dBm') : '-';\n"
    "        tr.innerHTML =\n"
    "          '<td>' + (tag.name || '-') + '</td>' +\n"
    "          '<td>' + tag.mac + '</td>' +\n"
    "          '<td>' + status + '</td>' +\n"
    "          '<td>' + ageText + '</td>' +\n"
    "          '<td>' + batteryText + '</td>' +\n"
    "          '<td>' + rssiText + '</td>';\n"
    "        tbody.appendChild(tr);\n"
    "      });\n"
    "      if (missingTags.length > 0) {\n"
    "        missingList.textContent = missingTags.join(', ');\n"
    "        alertBanner.classList.add('show');\n"
    "      } else {\n"
    "        alertBanner.classList.remove('show');\n"
    "      }\n"
    "    }\n"
    "\n"
    "    document.getElementById('add-tag-form').addEventListener('submit', async ev => {\n"
    "      ev.preventDefault();\n"
    "      const form = new FormData(ev.target);\n"
    "      const res = await fetch('/api/tags', {\n"
    "        method: 'POST',\n"
    "        body: new URLSearchParams(form),\n"
    "        headers: {'Content-Type': 'application/x-www-form-urlencoded'}\n"
    "      });\n"
    "      if (res.ok) {\n"
    "        notify('Tag saved');\n"
    "        ev.target.reset();\n"
    "        loadTags();\n"
    "      } else {\n"
    "        notify('Failed to save tag', true);\n"
    "      }\n"
    "    });\n"
    "\n"
    "    document.getElementById('mqtt-form').addEventListener('submit', async ev => {\n"
    "      ev.preventDefault();\n"
    "      const form = new FormData(ev.target);\n"
    "      const res = await fetch('/api/mqtt', {\n"
    "        method: 'POST',\n"
    "        body: new URLSearchParams(form),\n"
    "        headers: {'Content-Type': 'application/x-www-form-urlencoded'}\n"
    "      });\n"
    "      if (res.ok) {\n"
    "        notify('MQTT settings updated');\n"
    "        loadInfo();\n"
    "      } else {\n"
    "        notify('Failed to update MQTT', true);\n"
    "      }\n"
    "    });\n"
    "\n"
    "    document.getElementById('mqtt-clear').addEventListener('click', async () => {\n"
    "      const params = new URLSearchParams({action: 'clear'});\n"
    "      const res = await fetch('/api/mqtt', {\n"
    "        method: 'POST',\n"
    "        body: params,\n"
    "        headers: {'Content-Type': 'application/x-www-form-urlencoded'}\n"
    "      });\n"
    "      if (res.ok) {\n"
    "        notify('MQTT configuration cleared');\n"
    "        loadInfo();\n"
    "      } else {\n"
    "        notify('Failed to clear MQTT', true);\n"
    "      }\n"
    "    });\n"
    "\n"
    "    document.getElementById('server-form').addEventListener('submit', async ev => {\n"
    "      ev.preventDefault();\n"
    "      const form = new FormData(ev.target);\n"
    "      form.set('url', 'https://intellikeep.net');  // Hardcoded server URL\n"
    "      const res = await fetch('/api/server', {\n"
    "        method: 'POST',\n"
    "        body: new URLSearchParams(form),\n"
    "        headers: {'Content-Type': 'application/x-www-form-urlencoded'}\n"
    "      });\n"
    "      if (res.ok) {\n"
    "        notify('API Key saved successfully');\n"
    "        loadInfo();\n"
    "      } else {\n"
    "        notify('Failed to save API key', true);\n"
    "      }\n"
    "    });\n"
    "\n"
    "    document.getElementById('server-clear').addEventListener('click', async () => {\n"
    "      const params = new URLSearchParams({action: 'clear'});\n"
    "      const res = await fetch('/api/server', {\n"
    "        method: 'POST',\n"
    "        body: params,\n"
    "        headers: {'Content-Type': 'application/x-www-form-urlencoded'}\n"
    "      });\n"
    "      if (res.ok) {\n"
    "        notify('Server configuration cleared');\n"
    "        loadInfo();\n"
    "      } else {\n"
    "        notify('Failed to clear server', true);\n"
    "      }\n"
    "    });\n"
    "\n"
    "    document.getElementById('wifi-form').addEventListener('submit', async ev => {\n"
    "      ev.preventDefault();\n"
    "      const form = new FormData(ev.target);\n"
    "      const res = await fetch('/api/wifi', {\n"
    "        method: 'POST',\n"
    "        body: new URLSearchParams(form),\n"
    "        headers: {'Content-Type': 'application/x-www-form-urlencoded'}\n"
    "      });\n"
    "      if (res.ok) {\n"
    "        notify('Settings saved. Rebooting...');\n"
    "        setTimeout(() => location.reload(), 4000);\n"
    "      } else {\n"
    "        notify('Failed to update Wi-Fi', true);\n"
    "      }\n"
    "    });\n"
    "\n"
    "    const factoryResetBtn = document.getElementById('factory-reset');\n"
    "    if (factoryResetBtn) {\n"
    "      factoryResetBtn.addEventListener('click', async () => {\n"
    "        if (!confirm('Erase all settings and restart the base station?')) return;\n"
    "        if (!confirm('This cannot be undone. Continue with factory reset?')) return;\n"
    "        const res = await fetch('/api/factory_reset', { method: 'POST' });\n"
    "        if (res.ok) {\n"
    "          notify('Factory reset started. Rebooting...');\n"
    "        } else {\n"
    "          notify('Failed to start factory reset', true);\n"
    "        }\n"
    "      });\n"
    "    }\n"
    "\n"
    "    showPanel('devices');\n"
    "    loadInfo();\n"
    "    loadTags();\n"
    "    setInterval(loadTags, 10000);\n"
    "  })();\n"
    "  </script>\n"
    "</body>\n"
    "</html>\n";

static int hex_to_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static esp_err_t nvs_getstr(nvs_handle_t nvs, const char *key, char *out, size_t max) {
    size_t len = max;
    esp_err_t err = nvs_get_str(nvs, key, out, &len);
    if (err == ESP_OK && len < max) {
        out[len] = '\0';
    } else if (err != ESP_OK && max) {
        out[0] = '\0';
    }
    return err;
}

static void json_escape(const char *src, char *dst, size_t dst_len) {
    size_t di = 0;
    if (!dst || dst_len == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (*src && di + 1 < dst_len) {
        unsigned char c = (unsigned char)*src++;
        if (c == '"' || c == '\\') {
            if (di + 2 >= dst_len) break;
            dst[di++] = '\\';
            dst[di++] = (char)c;
        } else if (c == '\n' || c == '\r' || c == '\t') {
            if (di + 2 >= dst_len) break;
            dst[di++] = '\\';
            dst[di++] = (c == '\n') ? 'n' : (c == '\r') ? 'r' : 't';
        } else if (c < 0x20) {
            if (di + 6 >= dst_len) break;
            int written = snprintf(&dst[di], dst_len - di, "\\u%04x", c);
            if (written <= 0 || (size_t)written >= dst_len - di) break;
            di += (size_t)written;
        } else {
            dst[di++] = (char)c;
        }
    }
    dst[di] = '\0';
}

static void refresh_auth_credentials(void) {
    s_auth_required = false;
    memset(s_auth_expected, 0, sizeof(s_auth_expected));

    nvs_handle_t nvs;
    if (nvs_open(CFG_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }

    char user[64] = {0};
    char pass[64] = {0};
    if (nvs_getstr(nvs, KEY_APP_USER, user, sizeof(user)) != ESP_OK || user[0] == '\0') {
        nvs_close(nvs);
        return;
    }
    nvs_getstr(nvs, KEY_APP_PASS, pass, sizeof(pass));
    nvs_close(nvs);

    char combo[128];
    snprintf(combo, sizeof(combo), "%s:%s", user, pass);
    size_t out_len = 0;
    unsigned char out[sizeof(s_auth_expected)];
    if (mbedtls_base64_encode(out, sizeof(out), &out_len, (const unsigned char *)combo, strlen(combo)) == 0) {
        snprintf(s_auth_expected, sizeof(s_auth_expected), "Basic %.*s", (int)out_len, out);
        s_auth_required = true;
    }
}

static bool ensure_authed(httpd_req_t *req) {
    if (!s_auth_required) {
        return true;
    }
    char auth_hdr[160];
    size_t hdr_len = httpd_req_get_hdr_value_len(req, "Authorization");
    if (hdr_len > 0 && hdr_len < sizeof(auth_hdr)) {
        if (httpd_req_get_hdr_value_str(req, "Authorization", auth_hdr, sizeof(auth_hdr)) == ESP_OK) {
            if (strcmp(auth_hdr, s_auth_expected) == 0) {
                return true;
            }
        }
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"IntelliKeep\"");
    httpd_resp_send(req, NULL, 0);
    return false;
}

static void load_mqtt_config(char *uri, size_t uri_len, char *user, size_t user_len, bool *has_pass) {
    if (uri) uri[0] = '\0';
    if (user) user[0] = '\0';
    if (has_pass) *has_pass = false;

    nvs_handle_t nvs;
    if (nvs_open(CFG_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }

    if (uri) nvs_getstr(nvs, KEY_MQTT_URI, uri, uri_len);
    if (user) nvs_getstr(nvs, KEY_MQTT_USER, user, user_len);
    if (has_pass) {
        size_t len = 0;
        if (nvs_get_str(nvs, KEY_MQTT_PASS, NULL, &len) == ESP_OK && len > 1) {
            *has_pass = true;
        }
    }
    nvs_close(nvs);
}

static void load_wifi_config(char *ssid, size_t ssid_len, char *base_name, size_t base_len, char *app_user, size_t user_len) {
    if (ssid) ssid[0] = '\0';
    if (base_name) base_name[0] = '\0';
    if (app_user) app_user[0] = '\0';

    nvs_handle_t nvs;
    if (nvs_open(CFG_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    if (ssid) nvs_getstr(nvs, KEY_WIFI_SSID, ssid, ssid_len);
    if (base_name) nvs_getstr(nvs, KEY_BASE_NAME, base_name, base_len);
    if (app_user) nvs_getstr(nvs, KEY_APP_USER, app_user, user_len);
    nvs_close(nvs);
}

static void form_extract(const char *body, const char *key, char *out, size_t out_len) {
    if (!body || !key || !out || out_len == 0) {
        return;
    }
    size_t key_len = strlen(key);
    const char *segment = body;
    out[0] = '\0';
    while (segment && *segment) {
        if (strncmp(segment, key, key_len) == 0 && segment[key_len] == '=') {
            const char *value = segment + key_len + 1;
            const char *amp = strchr(value, '&');
            size_t value_len = amp ? (size_t)(amp - value) : strlen(value);
            size_t di = 0;
            for (size_t si = 0; si < value_len && di + 1 < out_len; ++si) {
                char c = value[si];
                if (c == '%') {
                    if (si + 2 < value_len) {
                        int hi = hex_to_val(value[si + 1]);
                        int lo = hex_to_val(value[si + 2]);
                        if (hi >= 0 && lo >= 0) {
                            out[di++] = (char)((hi << 4) | lo);
                            si += 2;
                            continue;
                        }
                    }
                } else if (c == '+') {
                    out[di++] = ' ';
                    continue;
                }
                out[di++] = c;
            }
            out[di] = '\0';
            return;
        }
        const char *next = strchr(segment, '&');
        if (!next) break;
        segment = next + 1;
    }
}

static esp_err_t favicon_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t root_get_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, ROOT_HTML, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t info_get_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    esp_netif_ip_info_t ip = {0};
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");

    char mqtt_uri[128] = {0};
    char mqtt_user[64] = {0};
    bool mqtt_has_pass = false;
    load_mqtt_config(mqtt_uri, sizeof(mqtt_uri), mqtt_user, sizeof(mqtt_user), &mqtt_has_pass);

    char wifi_ssid[33] = {0};
    char base_name[32] = {0};
    char app_user[64] = {0};
    load_wifi_config(wifi_ssid, sizeof(wifi_ssid), base_name, sizeof(base_name), app_user, sizeof(app_user));

    mqtt_bridge_status_t mqtt_stat = {0};
    mqtt_bridge_get_status(&mqtt_stat);
    server_bridge_status_t server_stat = {0};
    server_bridge_get_status(&server_stat);
    size_t tag_count = whitelist_count();
    uint64_t uptime_ms = esp_timer_get_time() / 1000ULL;

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
    }

    cJSON *network = cJSON_CreateObject();
    if (network) {
        if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK) {
            char ipbuf[16], maskbuf[16], gwbuf[16];
            snprintf(ipbuf, sizeof(ipbuf), "%d.%d.%d.%d", IP2STR(&ip.ip));
            snprintf(maskbuf, sizeof(maskbuf), "%d.%d.%d.%d", IP2STR(&ip.netmask));
            snprintf(gwbuf, sizeof(gwbuf), "%d.%d.%d.%d", IP2STR(&ip.gw));
            cJSON_AddStringToObject(network, "ip", ipbuf);
            cJSON_AddStringToObject(network, "mask", maskbuf);
            cJSON_AddStringToObject(network, "gw", gwbuf);
        } else {
            cJSON_AddNullToObject(network, "ip");
            cJSON_AddNullToObject(network, "mask");
            cJSON_AddNullToObject(network, "gw");
        }
        cJSON_AddItemToObject(root, "network", network);
    }

    cJSON_AddNumberToObject(root, "uptime_ms", (double)uptime_ms);

    cJSON *tags = cJSON_CreateObject();
    if (tags) {
        cJSON_AddNumberToObject(tags, "total", (double)tag_count);
        cJSON_AddItemToObject(root, "tags", tags);
    }

    cJSON *mqtt = cJSON_CreateObject();
    if (mqtt) {
        cJSON_AddBoolToObject(mqtt, "configured", mqtt_stat.configured);
        cJSON_AddBoolToObject(mqtt, "connected", mqtt_stat.connected);
        cJSON_AddStringToObject(mqtt, "uri", mqtt_uri[0] ? mqtt_uri : "");
        cJSON_AddStringToObject(mqtt, "user", mqtt_user[0] ? mqtt_user : "");
        cJSON_AddBoolToObject(mqtt, "has_password", mqtt_has_pass);
        cJSON_AddItemToObject(root, "mqtt", mqtt);
    }

    cJSON *server = cJSON_CreateObject();
    if (server) {
        cJSON_AddBoolToObject(server, "configured", server_stat.configured);
        cJSON_AddBoolToObject(server, "connected", server_stat.connected);
        cJSON_AddItemToObject(root, "server", server);
    }

    cJSON *wifi = cJSON_CreateObject();
    if (wifi) {
        cJSON_AddStringToObject(wifi, "ssid", wifi_ssid[0] ? wifi_ssid : "");
        cJSON_AddItemToObject(root, "wifi", wifi);
    }

    cJSON *base = cJSON_CreateObject();
    if (base) {
        cJSON_AddStringToObject(base, "name", base_name[0] ? base_name : "");
        cJSON_AddStringToObject(base, "app_user", app_user[0] ? app_user : "");
        cJSON_AddItemToObject(root, "base", base);
    }

    char *json = cJSON_PrintUnformatted(root);
    if (!json) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON encode failed");
    }

    ESP_LOGI(TAG, "info JSON: %s", json);

    esp_err_t res = httpd_resp_set_type(req, "application/json");
    if (res == ESP_OK) {
        res = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    }
    cJSON_Delete(root);
    free(json);
    return res;
}

static esp_err_t tags_get_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    size_t count = 0;
    const whitelist_entry_t *entries = whitelist_entries(&count);
    uint64_t now = esp_timer_get_time();

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "{\"tags\":[");

    for (size_t i = 0; i < count; ++i) {
        const whitelist_entry_t *e = &entries[i];
        char mac_str[18];
        snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 e->mac[0], e->mac[1], e->mac[2], e->mac[3], e->mac[4], e->mac[5]);

        char name_json[256];
        json_escape(e->name, name_json, sizeof(name_json));

        uint64_t last_ms = e->last_seen_us / 1000ULL;
        uint64_t age_ms = (e->seen && now >= e->last_seen_us) ? ((now - e->last_seen_us) / 1000ULL) : 0ULL;

        char chunk[512];
        int written = snprintf(chunk, sizeof(chunk),
                 "%s{\"mac\":\"%s\",\"name\":\"%s\",\"seen\":%s,\"last_seen_ms\":%llu,\"age_ms\":%llu,"
                 "\"battery\":%u,\"tamper\":%s,\"reason\":%u,\"rssi\":%d}",
                 (i > 0) ? "," : "",
                 mac_str,
                 name_json,
                 e->seen ? "true" : "false",
                 (unsigned long long)last_ms,
                 (unsigned long long)(e->seen ? age_ms : 0ULL),
                 e->last_battery,
                 e->last_tamper ? "true" : "false",
                 e->last_reason,
                 (int)e->last_rssi);

        // Only send if the chunk wasn't truncated
        if (written > 0 && (size_t)written < sizeof(chunk)) {
            httpd_resp_sendstr_chunk(req, chunk);
        } else {
            ESP_LOGW(TAG, "Tag entry too large, skipping");
        }
    }

    char tail[64];
    snprintf(tail, sizeof(tail), "],\"total\":%u}", (unsigned)count);
    httpd_resp_sendstr_chunk(req, tail);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t tags_post_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    char buf[256];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
    }
    buf[len] = '\0';

    char mac_str[32] = {0};
    char name[64] = {0};
    form_extract(buf, "mac", mac_str, sizeof(mac_str));
    form_extract(buf, "name", name, sizeof(name));

    uint8_t mac[6];
    if (!whitelist_parse_mac(mac_str, mac)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid MAC address");
    }

    esp_err_t err = whitelist_add_named(mac, name);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to store tag (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to store tag");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    return ESP_OK;
}

static esp_err_t tags_delete_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) {
        ESP_LOGW(TAG, "Delete tag request failed auth");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Delete tag request received");

    // Extract MAC from query string
    char query[128];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        ESP_LOGW(TAG, "No query string in delete request");
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "MAC address required in query string");
    }

    ESP_LOGI(TAG, "Query string: %s", query);

    char mac_str[32] = {0};
    if (httpd_query_key_value(query, "mac", mac_str, sizeof(mac_str)) != ESP_OK) {
        ESP_LOGW(TAG, "No 'mac' parameter in query");
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "MAC address required");
    }

    ESP_LOGI(TAG, "Deleting tag: %s", mac_str);

    uint8_t mac[6];
    if (!whitelist_parse_mac(mac_str, mac)) {
        ESP_LOGW(TAG, "Invalid MAC format: %s", mac_str);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid MAC address");
    }

    // Delete from local whitelist
    esp_err_t err = whitelist_remove(mac);
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Tag not found: %s", mac_str);
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Tag not found");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to remove tag %s (%s)", mac_str, esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to remove tag");
    }

    ESP_LOGI(TAG, "Tag %s removed from local whitelist", mac_str);

    // Notify server to delete the tag from database
    esp_err_t server_err = server_bridge_delete_tag(mac);
    if (server_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to notify server of tag deletion (will resync on heartbeat)");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    ESP_LOGI(TAG, "Delete tag successful: %s", mac_str);
    return ESP_OK;
}

static esp_err_t mqtt_post_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    char buf[256];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
    }
    buf[len] = '\0';

    char uri[128] = {0};
    char user[64] = {0};
    char pass[64] = {0};
    char action[16] = {0};
    form_extract(buf, "uri", uri, sizeof(uri));
    form_extract(buf, "user", user, sizeof(user));
    form_extract(buf, "pass", pass, sizeof(pass));
    form_extract(buf, "action", action, sizeof(action));

    if (strcmp(action, "clear") == 0) {
        uri[0] = '\0';
        user[0] = '\0';
        pass[0] = '\0';
    }

    esp_err_t err = mqtt_bridge_reconfigure(uri, user, pass);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to update MQTT config (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to update MQTT");
    }

    mqtt_bridge_status_t stat = {0};
    mqtt_bridge_get_status(&stat);

    char body[96];
    snprintf(body, sizeof(body),
             "{\"status\":\"ok\",\"configured\":%s,\"connected\":%s}",
             stat.configured ? "true" : "false",
             stat.connected ? "true" : "false");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

static esp_err_t server_post_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    char buf[512];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
    }
    buf[len] = '\0';

    char server_url[256] = {0};
    char api_key[128] = {0};
    char action[16] = {0};
    form_extract(buf, "url", server_url, sizeof(server_url));
    form_extract(buf, "key", api_key, sizeof(api_key));
    form_extract(buf, "action", action, sizeof(action));

    if (strcmp(action, "clear") == 0) {
        server_url[0] = '\0';
        api_key[0] = '\0';
    }

    esp_err_t err = server_bridge_configure(server_url, api_key);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to update server config (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to update server");
    }

    server_bridge_status_t stat = {0};
    server_bridge_get_status(&stat);

    char body[96];
    snprintf(body, sizeof(body),
             "{\"status\":\"ok\",\"configured\":%s,\"connected\":%s}",
             stat.configured ? "true" : "false",
             stat.connected ? "true" : "false");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

static esp_err_t wifi_post_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    char buf[512];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
    }
    buf[len] = '\0';

    char ssid[33] = {0};
    char pass[65] = {0};
    char user[64] = {0};
    char upass[64] = {0};
    char bname[32] = {0};
    form_extract(buf, "ssid", ssid, sizeof(ssid));
    form_extract(buf, "pass", pass, sizeof(pass));
    form_extract(buf, "user", user, sizeof(user));
    form_extract(buf, "upass", upass, sizeof(upass));
    form_extract(buf, "bname", bname, sizeof(bname));

    if (ssid[0] == '\0') {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID required");
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CFG_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS open failed");
    }

    err = nvs_set_str(nvs, KEY_WIFI_SSID, ssid);
    if (err == ESP_OK) err = nvs_set_str(nvs, KEY_WIFI_PASS, pass);
    if (err == ESP_OK) err = nvs_set_str(nvs, KEY_APP_USER, user);
    if (err == ESP_OK) err = nvs_set_str(nvs, KEY_APP_PASS, upass);
    if (err == ESP_OK) err = nvs_set_str(nvs, KEY_BASE_NAME, bname);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to store Wi-Fi config (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to store settings");
    }

    refresh_auth_credentials();

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\",\"restarting\":true}");
    vTaskDelay(pdMS_TO_TICKS(350));
    esp_restart();
    return ESP_OK;
}

static esp_err_t factory_reset_post_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\",\"restarting\":true}");
    trigger_factory_reset();
    return ESP_OK;
}

// PATCH /api/base_name - Update base station name (called by server when name changes in Settings)
static esp_err_t base_name_patch_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    char buf[128];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
    }
    buf[len] = '\0';

    char new_name[32] = {0};
    form_extract(buf, "name", new_name, sizeof(new_name));

    if (new_name[0] == '\0') {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Name required");
    }

    // Update base name in NVS
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(CFG_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS open failed");
    }

    err = nvs_set_str(nvs, KEY_BASE_NAME, new_name);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to update base name (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to store base name");
    }

    ESP_LOGI(TAG, "Base name updated to: %s", new_name);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    return ESP_OK;
}

// PATCH /api/tag_name - Update tag name (called by server when name changes in Settings)
static esp_err_t tag_name_patch_handler(httpd_req_t *req) {
    if (!ensure_authed(req)) return ESP_OK;

    char buf[256];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
    }
    buf[len] = '\0';

    char mac_str[32] = {0};
    char new_name[64] = {0};
    form_extract(buf, "mac", mac_str, sizeof(mac_str));
    form_extract(buf, "name", new_name, sizeof(new_name));

    if (mac_str[0] == '\0' || new_name[0] == '\0') {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "MAC and name required");
    }

    uint8_t mac[6];
    if (!whitelist_parse_mac(mac_str, mac)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid MAC address");
    }

    esp_err_t err = whitelist_rename(mac, new_name);
    if (err == ESP_ERR_NOT_FOUND) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Tag not found");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to rename tag (%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to rename tag");
    }

    ESP_LOGI(TAG, "Tag %s renamed to: %s", mac_str, new_name);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    return ESP_OK;
}

void status_server_start(void) {
    if (s_httpd) {
        return;
    }

    refresh_auth_credentials();
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 16;  // Increased from default (8) to support all URI handlers

    esp_err_t err = httpd_start(&s_httpd, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start status server (%s)", esp_err_to_name(err));
        s_httpd = NULL;
        return;
    }

    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/", .method = HTTP_GET, .handler = root_get_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/info", .method = HTTP_GET, .handler = info_get_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/tags", .method = HTTP_GET, .handler = tags_get_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/tags", .method = HTTP_POST, .handler = tags_post_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/tags", .method = HTTP_DELETE, .handler = tags_delete_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/mqtt", .method = HTTP_POST, .handler = mqtt_post_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/server", .method = HTTP_POST, .handler = server_post_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_post_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/factory_reset", .method = HTTP_POST, .handler = factory_reset_post_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/base_name", .method = HTTP_PATCH, .handler = base_name_patch_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/api/tag_name", .method = HTTP_PATCH, .handler = tag_name_patch_handler });
    httpd_register_uri_handler(s_httpd, &(httpd_uri_t){ .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_handler });

    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(sta, &ip) == ESP_OK) {
            ESP_LOGI(TAG, "Status server at http://%d.%d.%d.%d:%d", IP2STR(&ip.ip), config.server_port);
        } else {
            ESP_LOGI(TAG, "Status server listening on port %d (IP pending)", config.server_port);
        }
    } else {
        ESP_LOGI(TAG, "Status server listening on port %d (no STA interface)", config.server_port);
    }
}

void status_server_stop(void) {
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    s_auth_required = false;
    s_auth_expected[0] = '\0';
}
