// 使用说明书配图：本地模拟固件 + 无头 Chrome，仅用于生成演示截图。
// 只监听 127.0.0.1 随机端口，不访问网络、不接触串口或开发板。
import http from 'node:http';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WEB_DIR = path.resolve(__dirname, '../../../firmware/main/web');
const TOKEN = '0123456789abcdef0123456789abcdef';
const CSP = "default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'";
const ARTIFACTS = { indexHtml: fs.readFileSync(path.join(WEB_DIR, 'index.html'), 'utf8'), appJs: fs.readFileSync(path.join(WEB_DIR, 'app.js'), 'utf8'), styleCss: fs.readFileSync(path.join(WEB_DIR, 'style.css'), 'utf8') };
if (!ARTIFACTS.indexHtml.includes('__PM_TOKEN__')) throw new Error('index.html 缺少 __PM_TOKEN__ 占位');
if (!ARTIFACTS.appJs.includes('apiCall(response)') && ARTIFACTS.appJs.length < 1000) throw new Error('app.js 读取异常');

function findBrowser() {
  const list = [process.env.PM_CHROME, 'C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', 'C:/Program Files/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium', '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'];
  for (const p of list) { if (p && fs.existsSync(p)) return p; }
  throw new Error('未找到 Chrome 或 Edge；可通过环境变量 PM_CHROME 指定 chrome.exe 路径');
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
function padId(n) { return n.toString(16).padStart(32, '0'); }

// ======================= 模拟设备 =======================
const mock = {
  token: TOKEN, substituteToken: TOKEN, closed: false, failSaveOnce: false, forceLocked: false, clock: 1700000200, records: new Map(), calls: [], requestCount: 0,
  backup: Uint8Array.from({ length: 2000 }, (_, i) => (i * 37 + 11) & 255),
  restore: { stage: null, total: 0, received: 0, chunks: [], committed: [], aborts: 0, failAtOffset: null }
};
const demos = [
  ['GitHub', 'demo-user', 'Demo-Pass-A1!', 'https://github.com', '开发,代码', '合成演示数据', true],
  ['公司邮箱', 'demo@example.test', 'Demo-Mail-02', 'https://mail.example.test', '工作,邮箱', '合成演示数据', false],
  ['家庭路由器', 'admin', 'Demo-Router-03', 'http://192.168.1.1', '家庭,网络', '合成演示数据', false],
  ['云服务控制台', 'ops-demo', 'Demo-Cloud-05', 'https://console.example.test', '工作,云', '合成演示数据', true],
  ['论坛账号', 'tester', 'Demo-Forum-04', 'https://forum.example.test', '社区', '合成演示数据', false],
  ['视频会员', 'demo-viewer', 'Demo-Video-06', 'https://video.example.test', '娱乐', '合成演示数据', false],
  ['购物网站', 'demo-shopper', 'Demo-Shop-07', 'https://shop.example.test', '生活', '合成演示数据', false],
  ['开发测试环境', 'dev-user', 'Demo-Test-08', 'https://dev.example.test', '开发,测试', '合成演示数据', false],
];
demos.forEach((r, i) => {
  const id = padId(i + 1);
  mock.records.set(id, { id, title: r[0], username: r[1], password: r[2], url: r[3], tags: r[4], notes: r[5], favorite: r[6], created: 1700000000 + i * 10, updated: 1700000000 + i * 10, corrupt: false });
});
function capacity() {
  const used = 400000 + mock.records.size * 2000; const total = 4 * 1024 * 1024; return { capacity_used: used, capacity_total: total, capacity_free: total - used };
}
function summaryOf(r) { return { id: r.id, title: r.title, username: r.username, favorite: r.favorite, updated: r.updated, corrupt: r.corrupt === true }; }
function recordOut(r) { const o = { ...r }; delete o.corrupt; return o; }
function utf8Len(s) { return Buffer.byteLength(s, 'utf8'); }

function apiError(id, error, message) { return { id, ok: false, error, message }; }
function handleCmd(body) {
  const id = body.id, cmd = body.cmd;
  if (cmd === 'hello') return { id, ok: true, data: { protocol: 1, fw: '0.1.0-m3', device_id: '7F3A', mode: 'management', lock_timeout_s: 120, idle_remaining_s: 118, ...capacity() } };
  if (cmd === 'ping') return { id, ok: true, data: { pong: true } };
  if (cmd === 'list') {
    const offset = Number.isInteger(body.offset) ? body.offset : 0; const limit = Number.isInteger(body.limit) ? body.limit : 10;
    const all = Array.from(mock.records.values()).sort((a, b) => b.updated - a.updated).map(summaryOf);
    return { id, ok: true, data: { total: all.length, offset, limit, records: all.slice(offset, offset + limit), ...capacity() } };
  }
  if (cmd === 'get') { const r = mock.records.get(body.id); return r ? { id, ok: true, data: recordOut(r) } : apiError(id, 'not_found', '记录不存在'); }
  if (cmd === 'save') {
    const rec = body.record; if (!rec || typeof rec !== 'object') return apiError(id, 'invalid_argument', '缺少 record 对象');
    if (mock.failSaveOnce) { mock.failSaveOnce = false; return apiError(id, 'invalid_argument', '模拟设备拒绝保存（冒烟）'); }
    const strings = ['title', 'username', 'password', 'url', 'tags', 'notes'];
    for (const k of strings) { if (typeof rec[k] !== 'string') return apiError(id, 'invalid_argument', '字段必须是字符串：' + k); }
    if (rec.title.trim() === '' || utf8Len(rec.title) > 128) return apiError(id, 'invalid_argument', '标题必须为 1 到 128 字节的非空 UTF-8');
    if (utf8Len(rec.username) > 128 || utf8Len(rec.url) > 256 || utf8Len(rec.tags) > 128 || utf8Len(rec.notes) > 1024) return apiError(id, 'invalid_argument', '字段超过长度限制');
    if (rec.password.length > 64 || /[^\x20-\x7e]/.test(rec.password)) return apiError(id, 'invalid_argument', '密码只能包含 0 到 64 个可打印 ASCII 字符');
    if (typeof rec.favorite !== 'boolean') return apiError(id, 'invalid_argument', 'favorite 必须是布尔值');
    let existing = null;
    if (rec.id !== undefined) { if (typeof rec.id !== 'string' || rec.id.length !== 32) return apiError(id, 'invalid_argument', 'id 无效'); existing = mock.records.get(rec.id) || null; if (!existing) return apiError(id, 'not_found', '记录不存在'); if (existing.corrupt) return apiError(id, 'corrupt', '记录损坏'); }
    const newId = existing ? existing.id : padId(1000 + mock.records.size);
    const created = existing ? existing.created : mock.clock;
    const saved = { id: newId, title: rec.title, username: rec.username, password: rec.password, url: rec.url, tags: rec.tags, notes: rec.notes, favorite: rec.favorite, created, updated: ++mock.clock, corrupt: false };
    mock.records.set(newId, saved); return { id, ok: true, data: recordOut(saved) };
  }
  if (cmd === 'delete') { if (!mock.records.has(body.id)) return apiError(id, 'not_found', '记录不存在'); mock.records.delete(body.id); return { id, ok: true, data: { deleted: true } }; }
  if (cmd === 'backup_begin') return { id, ok: true, data: { total: mock.backup.length } };
  if (cmd === 'backup_chunk') {
    const offset = body.offset, len = body.len;
    if (!Number.isInteger(offset) || !Number.isInteger(len) || offset < 0 || len < 1 || len > 768 || offset + len > mock.backup.length) return apiError(id, 'invalid_argument', '备份分块参数无效');
    return { id, ok: true, data: { offset, len, b64: Buffer.from(mock.backup.subarray(offset, offset + len)).toString('base64') } };
  }
  if (cmd === 'restore_begin') {
    if (!Number.isInteger(body.total) || body.total < 192) return apiError(id, 'invalid_argument', '恢复长度无效');
    mock.restore.stage = 'receiving'; mock.restore.total = body.total; mock.restore.received = 0; mock.restore.chunks = [];
    return { id, ok: true, data: { total: body.total, receiving: true } };
  }
  if (cmd === 'restore_chunk') {
    const r = mock.restore; const offset = body.offset, len = body.len, b64 = body.b64;
    if (r.stage !== 'receiving') return apiError(id, 'invalid_argument', '没有待续的恢复');
    if (!Number.isInteger(offset) || offset !== r.received) return apiError(id, 'format', '恢复分块顺序错误');
    if (!Number.isInteger(len) || len < 1 || len > 768 || offset + len > r.total) return apiError(id, 'invalid_argument', '恢复分块长度无效');
    if (typeof b64 !== 'string') return apiError(id, 'invalid_argument', '缺少 b64');
    const bytes = Buffer.from(b64, 'base64'); if (bytes.toString('base64') !== b64 || bytes.length !== len) return apiError(id, 'format', '恢复分块 Base64 无效');
    if (r.failAtOffset === offset) return apiError(id, 'io', '模拟闪存写入失败（冒烟）');
    r.chunks.push({ offset, len }); r.received += len; return { id, ok: true, data: { received: r.received } };
  }
  if (cmd === 'restore_commit') {
    const r = mock.restore; if (r.stage !== 'receiving' || r.received !== r.total) return apiError(id, 'invalid_argument', '恢复数据未收齐');
    r.stage = 'committed'; r.committed.push({ total: r.total, chunks: r.chunks.slice() }); mock.closed = true;
    return { id, ok: true, data: { restored: true, locked: true } };
  }
  if (cmd === 'restore_abort') { mock.restore.aborts += 1; mock.restore.stage = 'aborted'; return { id, ok: true, data: { aborted: true } }; }
  return apiError(id, 'not_supported', '冒烟模拟设备不支持该命令');
}

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  if (req.method === 'GET' && url.pathname === '/favicon.ico') { res.writeHead(204); return res.end(); }
  if (req.method === 'POST' && url.pathname === '/api/cmd') {
    const chunks = []; req.on('data', (c) => chunks.push(c)); req.on('end', () => {
      const raw = Buffer.concat(chunks);
      const sendJson = (status, obj) => { res.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store' }); res.end(JSON.stringify(obj)); };
      if (mock.closed) return sendJson(409, { id: null, ok: false, error: 'management_closed', message: '管理会话已关闭' });
      if (req.headers['x-pm-token'] !== mock.token) return sendJson(403, { id: null, ok: false, error: 'forbidden', message: '令牌无效' });
      if (!String(req.headers['content-type'] || '').toLowerCase().startsWith('application/json')) return sendJson(415, { id: null, ok: false, error: 'invalid_argument', message: '需要 application/json' });
      if (raw.length > 16384) return sendJson(413, { id: null, ok: false, error: 'invalid_argument', message: '请求体过大' });
      let body; try { body = JSON.parse(raw.toString('utf8')); } catch (e) { return sendJson(400, { id: null, ok: false, error: 'invalid_argument', message: 'JSON 无法解析' }); }
      mock.calls.push({ cmd: body.cmd, body, contentType: req.headers['content-type'], token: req.headers['x-pm-token'] });
      // 与固件 command.c 一致：get/delete 用外层 id 承载 32 位记录 ID 字符串并原样回显；
      // 其余命令的外层 id 为自增整数。
      if (body.cmd === 'get' || body.cmd === 'delete') {
        if (typeof body.id !== 'string' || body.id.length !== 32) { return sendJson(400, { id: body.id, ok: false, error: 'invalid_argument', message: 'id 必须是 32 位十六进制字符串' }); }
      } else {
        if (!Number.isInteger(body.id) || body.id !== mock.requestCount + 1) { return sendJson(400, { id: body.id, ok: false, error: 'invalid_argument', message: '请求 id 必须严格自增（冒烟检查）：收到 ' + JSON.stringify(body.id) + '，期望 ' + (mock.requestCount + 1) }); }
        mock.requestCount = body.id;
      }
      if (mock.forceLocked) return sendJson(200, { id: body.id, ok: false, error: 'locked', message: '保险库已锁定' });
      return sendJson(200, handleCmd(body));
    });
    return;
  }
  if (req.method === 'GET' && (url.pathname === '/' || url.pathname === '/index.html')) {
    const html = ARTIFACTS.indexHtml.split('__PM_TOKEN__').join(mock.substituteToken);
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store', 'Content-Security-Policy': CSP });
    return res.end(html);
  }
  if (req.method === 'GET' && url.pathname === '/app.js') { res.writeHead(200, { 'Content-Type': 'text/javascript; charset=utf-8', 'Cache-Control': 'no-store', 'Content-Security-Policy': CSP }); return res.end(ARTIFACTS.appJs); }
  if (req.method === 'GET' && url.pathname === '/style.css') { res.writeHead(200, { 'Content-Type': 'text/css; charset=utf-8', 'Cache-Control': 'no-store', 'Content-Security-Policy': CSP }); return res.end(ARTIFACTS.styleCss); }
  res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' }); res.end('not found');
});
await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
const BASE = 'http://127.0.0.1:' + server.address().port + '/';



// ======================= 说明书截图 =======================
const OUT = path.resolve(__dirname);
const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-manual-'));
const profileDir = path.join(tmpRoot, 'profile'); fs.mkdirSync(profileDir);
const browserPath = findBrowser();
const browser = spawn(browserPath, ['--headless=new', '--remote-debugging-port=0', '--user-data-dir=' + profileDir, '--no-first-run', '--no-default-browser-check', '--disable-gpu', '--disable-extensions', '--disable-background-networking', '--disable-component-update', '--disable-sync', '--disable-default-apps', '--disable-features=Translate,MediaRouter', '--hide-scrollbars', 'about:blank'], { stdio: 'ignore' });
let ws = null; let seq = 0; const pending = new Map();
function cdp(method, params) { return new Promise((resolve, reject) => { const id = ++seq; pending.set(id, { resolve, reject, method }); ws.send(JSON.stringify({ id, method, params: params || {} })); }); }
async function ev(expression) { const r = await cdp('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true }); if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails)); return r.result.value; }
async function waitFor(expression, timeout = 8000) { const t = Date.now(); while (Date.now() - t < timeout) { try { if (await ev('!!(' + expression + ')')) return true; } catch (e) {} await sleep(100); } throw new Error('等待超时：' + expression); }
async function shot(name) { await sleep(250); const r = await cdp('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false }); fs.writeFileSync(path.join(OUT, name), Buffer.from(r.data, 'base64')); console.log('saved', name); }
try {
  const portFile = path.join(profileDir, 'DevToolsActivePort'); let info = null;
  for (let i = 0; i < 150 && !info; i++) { if (fs.existsSync(portFile)) { const lines = fs.readFileSync(portFile, 'utf8').trim().split(/\r?\n/); if (lines.length >= 2) info = { port: lines[0], wsPath: lines[1] }; } await sleep(100); }
  if (!info) throw new Error('未取得 DevTools 端口');
  const targets = await (await fetch('http://127.0.0.1:' + info.port + '/json/list')).json(); const target = targets.find((t) => t.type === 'page');
  ws = new WebSocket(target.webSocketDebuggerUrl); await new Promise((res, rej) => { ws.addEventListener('open', res); ws.addEventListener('error', rej); });
  ws.addEventListener('message', (e) => { const m = JSON.parse(e.data); if (m.id && pending.has(m.id)) { const p = pending.get(m.id); pending.delete(m.id); if (m.error) p.reject(new Error(m.method + ': ' + JSON.stringify(m.error))); else p.resolve(m.result); } });
  await cdp('Page.enable'); await cdp('Runtime.enable');
  await cdp('Emulation.setDeviceMetricsOverride', { width: 1000, height: 1180, deviceScaleFactor: 1, mobile: false });
  await cdp('Page.navigate', { url: BASE });
  await waitFor('document.querySelectorAll("#record-list .record-row").length === 8 && !document.getElementById("view-list").hidden');
  await sleep(300); await ev('window.scrollTo(0,0)'); await shot('web_list.png');
  await ev('(()=>{const b=Array.from(document.querySelectorAll("#record-list .record-open")).find(x=>x.querySelector(".record-title").textContent==="GitHub"); b.click(); return true;})()');
  await waitFor('!document.getElementById("detail-card").hidden && document.getElementById("detail-title").textContent==="GitHub"'); await sleep(250); await ev('window.scrollTo(0,0)'); await shot('web_detail.png');
  await ev('document.getElementById("btn-edit").click()');
  await waitFor('!document.getElementById("view-edit").hidden && document.getElementById("edit-title-input").value==="GitHub"'); await sleep(250); await ev('window.scrollTo(0,0)'); await shot('web_edit.png');
  await cdp('Emulation.setDeviceMetricsOverride', { width: 430, height: 932, deviceScaleFactor: 2, mobile: true });
  mock.requestCount = 0; mock.closed = false;
  await cdp('Page.navigate', { url: BASE });
  await waitFor('document.querySelectorAll("#record-list .record-row").length === 8 && !document.getElementById("view-list").hidden'); await sleep(300); await ev('window.scrollTo(0,0)'); await shot('web_list_mobile.png');
  await ev('window.scrollTo(0, 520)'); await sleep(250); await shot('web_list_mobile_records.png');
  await cdp('Emulation.setDeviceMetricsOverride', { width: 1000, height: 900, deviceScaleFactor: 1, mobile: false });
  mock.requestCount = 0; mock.closed = false;
  await cdp('Page.navigate', { url: BASE });
  await waitFor('document.querySelectorAll("#record-list .record-row").length === 8 && !document.getElementById("view-list").hidden'); await sleep(300);
  await ev('document.getElementById("maint-title").scrollIntoView({block:"start"})'); await sleep(300); await shot('web_backup.png');
} finally { try { await cdp('Browser.close'); } catch (e) {} try { ws && ws.close(); } catch (e) {} server.close(); try { fs.rmSync(tmpRoot, { recursive: true, force: true }); } catch (e) {} }
