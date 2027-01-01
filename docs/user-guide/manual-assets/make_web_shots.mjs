// -*- coding: utf-8 -*-
// 生成说明书用 Wi-Fi 网页界面截图（仅本机模拟设备，使用合成演示数据；不接触开发板）。
import http from 'node:http';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';
const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, '../../..');
const WEB = path.join(ROOT, 'firmware/main/web');
const OUT = HERE;
const TOKEN = '0123456789abcdef0123456789abcdef';
const CSP = "default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'";
const html = fs.readFileSync(path.join(WEB, 'index.html'), 'utf8').split('__PM_TOKEN__').join(TOKEN);
const appJs = fs.readFileSync(path.join(WEB, 'app.js'), 'utf8');
const styleCss = fs.readFileSync(path.join(WEB, 'style.css'), 'utf8');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const padId = (n) => n.toString(16).padStart(32, '0');
const synonyms = [
  ['开发测试环境', 'dev-user', 'Demo-Dev-01!', 'https://dev.example.test', '开发,测试', false],
  ['购物网站', 'demo-shopper', 'Demo-Shop-02!', 'https://shop.example.test', '购物', false],
  ['视频会员', 'demo-viewer', 'Demo-Video-03!', 'https://video.example.test', '影音', false],
  ['论坛账号', 'tester', 'Demo-Forum-04!', 'https://forum.example.test', '社区', false],
  ['云服务控制台', 'ops-demo', 'Demo-Cloud-05!', 'https://console.example.test', '工作,云', true],
  ['家庭路由器', 'admin', 'Demo-Router-06!', 'http://192.168.1.1', '家庭,网络', false],
  ['公司邮箱', 'demo@example.test', 'Demo-Mail-07!', 'https://mail.example.test', '工作,邮箱', false],
  ['GitHub', 'demo-user', 'Demo-Pass-A1!', 'https://github.com', '开发,代码', true],
];
const records = new Map();
synonyms.forEach((s, i) => { const id = padId(100 + i); records.set(id, { id, title: s[0], username: s[1], password: s[2], url: s[3], tags: s[4], notes: '合成演示数据', favorite: s[5], created: 1700000000, updated: 1700000001 + i, corrupt: false }); });
const capacity = () => { const used = 400000 + records.size * 2000; const total = 4 * 1024 * 1024; return { capacity_used: used, capacity_total: total, capacity_free: total - used }; };
function handle(body) {
  const id = body.id;
  if (body.cmd === 'hello') return { id, ok: true, data: { protocol: 1, fw: '0.1.0-m3', device_id: '7F3A', mode: 'management', lock_timeout_s: 120, idle_remaining_s: 120, ...capacity() } };
  if (body.cmd === 'list') {
    const offset = Number.isInteger(body.offset) ? body.offset : 0;
    const limit = Number.isInteger(body.limit) ? body.limit : 10;
    const all = [...records.values()].sort((a, b) => b.updated - a.updated).map((r) => ({ id: r.id, title: r.title, username: r.username, favorite: r.favorite, updated: r.updated, corrupt: false }));
    return { id, ok: true, data: { total: all.length, offset, limit, records: all.slice(offset, offset + limit), ...capacity() } };
  }
  if (body.cmd === 'get') { const r = records.get(body.id); if (!r) return { id, ok: false, error: 'not_found', message: '记录不存在' }; const o = { ...r }; delete o.corrupt; return { id, ok: true, data: o }; }
  return { id, ok: false, error: 'not_supported', message: '仅用于界面截图' };
}
const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  if (req.method === 'GET' && url.pathname === '/favicon.ico') { res.writeHead(204); return res.end(); }
  if (req.method === 'POST' && url.pathname === '/api/cmd') {
    const chunks = []; req.on('data', (c) => chunks.push(c)); req.on('end', () => {
      const send = (status, obj) => { res.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store' }); res.end(JSON.stringify(obj)); };
      if (req.headers['x-pm-token'] !== TOKEN) return send(403, { id: null, ok: false, error: 'forbidden', message: '令牌无效' });
      let body; try { body = JSON.parse(Buffer.concat(chunks).toString('utf8')); } catch (e) { return send(400, { id: null, ok: false, error: 'invalid_argument', message: 'JSON 无法解析' }); }
      send(200, handle(body));
    });
    return;
  }
  const hard = (type, text) => { res.writeHead(200, { 'Content-Type': type, 'Cache-Control': 'no-store', 'Content-Security-Policy': CSP }); res.end(text); };
  if (req.method === 'GET' && (url.pathname === '/' || url.pathname === '/index.html')) return hard('text/html; charset=utf-8', html);
  if (req.method === 'GET' && url.pathname === '/app.js') return hard('text/javascript; charset=utf-8', appJs);
  if (req.method === 'GET' && url.pathname === '/style.css') return hard('text/css; charset=utf-8', styleCss);
  res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' }); res.end('not found');
});
await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
const BASE = 'http://127.0.0.1:' + server.address().port + '/';
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-web-shots-'));
const profile = path.join(tmp, 'profile'); fs.mkdirSync(profile);
const browserPath = ['C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe'].find((p) => fs.existsSync(p));
if (!browserPath) throw new Error('未找到 Chrome 或 Edge');
const browser = spawn(browserPath, ['--headless=new', '--remote-debugging-port=0', '--user-data-dir=' + profile, '--no-first-run', '--no-default-browser-check', '--disable-gpu', '--disable-extensions', '--disable-background-networking', '--disable-component-update', '--disable-sync', '--disable-default-apps', '--disable-features=Translate,MediaRouter', '--force-device-scale-factor=1', '--window-size=1000,1400', 'about:blank'], { stdio: 'ignore' });
let ws; let seq = 0; const pending = new Map();
const cdp = (method, params) => new Promise((resolve, reject) => { const id = ++seq; pending.set(id, { resolve, reject, method }); ws.send(JSON.stringify({ id, method, params: params || {} })); });
const ev = async (expression) => { const r = await cdp('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true }); if (r.exceptionDetails) throw new Error('页面脚本异常：' + JSON.stringify(r.exceptionDetails)); return r.result.value; };
async function waitFor(expr, label, timeout = 10000) { const t = Date.now(); while (Date.now() - t < timeout) { try { if (await ev('!!(' + expr + ')')) return; } catch (e) {} await sleep(80); } throw new Error('等待超时：' + label); }
try {
  const portFile = path.join(profile, 'DevToolsActivePort');
  let info = null; const t0 = Date.now();
  while (Date.now() - t0 < 15000) { if (fs.existsSync(portFile)) { const a = fs.readFileSync(portFile, 'utf8').trim().split(/\r?\n/); if (a.length >= 2) { info = { port: a[0], wsPath: a[1] }; break; } } await sleep(100); }
  if (!info) throw new Error('浏览器未写出 DevToolsActivePort');
  const targets = await (await fetch('http://127.0.0.1:' + info.port + '/json/list')).json();
  const target = targets.find((t) => t.type === 'page'); if (!target) throw new Error('找不到页面目标');
  ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => { const t = setTimeout(() => reject(new Error('CDP 连接超时')), 8000); ws.addEventListener('open', () => { clearTimeout(t); resolve(); }); ws.addEventListener('error', () => { clearTimeout(t); reject(new Error('CDP 连接失败')); }); });
  ws.addEventListener('message', (m) => { const msg = JSON.parse(m.data); if (msg.id) { const p = pending.get(msg.id); if (!p) return; pending.delete(msg.id); if (msg.error) p.reject(new Error(p.method + ' 失败：' + JSON.stringify(msg.error))); else p.resolve(msg.result); } });
  await cdp('Runtime.enable'); await cdp('Page.enable');
  await cdp('Emulation.setDeviceMetricsOverride', { width: 1000, height: 1400, deviceScaleFactor: 1, mobile: false });
  await cdp('Page.navigate', { url: BASE });
  await waitFor('document.getElementById("list-summary") && document.getElementById("list-summary").textContent.includes("共 8 条") && document.querySelectorAll("#record-list .record-row").length === 8', '8 条摘要加载');
  await waitFor('document.getElementById("fact-device").textContent === "7F3A"', '会话信息');
  await sleep(300);
  const capture = async (name, clip) => {
    const params = { format: 'png', captureBeyondViewport: true, fromSurface: true };
    if (clip) params.clip = { x: clip.x || 0, y: clip.y, width: clip.width || 1000, height: clip.height, scale: 1 };
    const r = await cdp('Page.captureScreenshot', params);
    fs.writeFileSync(path.join(OUT, name), Buffer.from(r.data, 'base64'));
    console.log('saved', name, clip ? JSON.stringify(clip) : 'viewport');
  };
  await capture('web_list.png', { y: 0, height: 1090 });
  await capture('web_backup.png', await ev('(() => { const rows = [...document.querySelectorAll("#record-list .record-row")]; const row = rows.find((r) => r.textContent.includes("视频会员")); const maint = document.querySelector(".maintenance"); const y1 = row.getBoundingClientRect().top + window.scrollY - 12; const y2 = maint.getBoundingClientRect().bottom + window.scrollY + 18; return { y: Math.round(y1), height: Math.round(y2 - y1) }; })()'));
  // 打开 GitHub 详情
  const opened = await ev('(() => { const b = [...document.querySelectorAll("#record-list .record-open")].find((x) => x.querySelector(".record-title")?.textContent === "GitHub"); if (!b) return false; b.click(); return true; })()');
  if (!opened) throw new Error('找不到 GitHub 记录');
  await waitFor('!document.getElementById("view-detail").hidden && document.getElementById("detail-title").textContent === "GitHub"', 'GitHub 详情加载');
  await sleep(250);
  await capture('web_detail.png', { y: 0, height: 950 });
  await ev('document.getElementById("btn-edit").click()');
  await waitFor('!document.getElementById("view-edit").hidden && document.getElementById("edit-title-input").value === "GitHub"', '编辑表单加载');
  await ev('document.getElementById("btn-gen-generate").click()');
  await waitFor('document.getElementById("gen-output").value.length >= 8', '生成密码');
  await ev('document.getElementById("btn-gen-toggle").click()');
  await sleep(250);
  const box = await ev('(() => { const el = document.getElementById("view-edit"); const r = el.getBoundingClientRect(); return { y: Math.round(r.top + window.scrollY - 16), height: Math.round(r.height + 32) }; })()');
  await capture('web_edit.png', { y: box.y, height: box.height });
  console.log('edit box', JSON.stringify(box));
} finally {
  try { ws && ws.close(); } catch (e) {}
  try { browser.kill(); } catch (e) {}
  server.close();
}
process.exit(0);
