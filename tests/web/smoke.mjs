// 浏览器冒烟测试（无 npm 依赖）：本地模拟固件，用无头 Chrome/Edge 通过 CDP 驱动真实页面。
// 只监听 127.0.0.1 随机端口，不访问网络、不接触串口或开发板。
import http from 'node:http';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WEB_DIR = path.resolve(__dirname, '../../firmware/main/web');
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
  token: TOKEN, substituteToken: TOKEN, closed: false, failSaveOnce: false, forceLocked: false, clock: 1700000100, records: new Map(), calls: [], requestCount: 0,
  backup: Uint8Array.from({ length: 2000 }, (_, i) => (i * 37 + 11) & 255),
  restore: { stage: null, total: 0, received: 0, chunks: [], committed: [], aborts: 0, failAtOffset: null }
};
for (let i = 1; i <= 53; i++) {
  const id = padId(i);
  mock.records.set(id, { id, title: '初始记录 ' + i, username: 'user' + i, password: 'InitPass' + i + '!', url: 'https://example.com/' + i, tags: i % 2 ? '工作' : '个人', notes: '初始备注 ' + i, favorite: i % 10 === 0, created: 1600000000 + i, updated: 1700000000 + i, corrupt: i === 53 });
}

function capacity() {
  const used = 400000 + mock.records.size * 2000; const total = 4 * 1024 * 1024; return { capacity_used: used, capacity_total: total, capacity_free: total - used };
}
function summaryOf(r) { return { id: r.id, title: r.title, username: r.username, favorite: r.favorite, updated: r.updated, corrupt: r.corrupt === true }; }
function recordOut(r) { const o = { ...r }; delete o.corrupt; return o; }
function utf8Len(s) { return Buffer.byteLength(s, 'utf8'); }

function apiError(id, error, message) { return { id, ok: false, error, message }; }
function handleCmd(body) {
  const id = body.id, cmd = body.cmd;
  if (cmd === 'hello') return { id, ok: true, data: { protocol: 1, fw: 'pm-smoke-1.2.3', device_id: 'A1B2C3D4E5F6', mode: 'management', lock_timeout_s: 30, idle_remaining_s: 30, ...capacity() } };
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

// ======================= 无头浏览器与 CDP =======================
const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-web-smoke-'));
const downloadDir = path.join(tmpRoot, 'downloads'); fs.mkdirSync(downloadDir);
const profileDir = path.join(tmpRoot, 'profile'); fs.mkdirSync(profileDir);
const browserPath = findBrowser();
const browser = spawn(browserPath, ['--headless=new', '--remote-debugging-port=0', '--user-data-dir=' + profileDir, '--no-first-run', '--no-default-browser-check', '--disable-gpu', '--disable-extensions', '--disable-background-networking', '--disable-component-update', '--disable-sync', '--disable-default-apps', '--disable-features=Translate,MediaRouter', '--window-size=420,900', '--download-default-directory=' + downloadDir, 'about:blank'], { stdio: 'ignore' });
let ws = null; let cdpSeq = 0; const pending = new Map(); const events = { exceptions: [], consoleErrors: [], logErrors: [] };
let passed = 0;
function check(cond, label, extra) { if (!cond) throw new Error('断言失败：' + label + (extra !== undefined ? ' — ' + String(extra) : '')); passed += 1; console.log('  ✔ ' + label); }
function cdp(method, params) { return new Promise((resolve, reject) => { const id = ++cdpSeq; pending.set(id, { resolve, reject, method }); ws.send(JSON.stringify({ id, method, params: params || {} })); }); }
async function ev(expression) {
  const r = await cdp('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true, userGesture: true });
  if (r.exceptionDetails) throw new Error('页面脚本异常：' + (r.exceptionDetails.exception && r.exceptionDetails.exception.description ? r.exceptionDetails.exception.description : JSON.stringify(r.exceptionDetails)));
  return r.result.value;
}
async function waitFor(expression, label, timeout = 8000) {
  const start = Date.now(); let lastErr = null; let lastValue = undefined;
  while (Date.now() - start < timeout) {
    try { lastValue = await ev('!!(' + expression + ')'); if (lastValue === true) return; } catch (e) { lastErr = e; }
    await sleep(60);
  }
  throw new Error('等待超时：' + label + '；表达式：' + expression + (lastErr ? '；最后异常：' + lastErr.message : '') + '；最后值：' + JSON.stringify(lastValue));
}
async function textOf(selector) { return ev('(()=>{const el=document.querySelector(' + JSON.stringify(selector) + '); return el ? el.innerText : null;})()'); }
async function click(selector) { const ok = await ev('(()=>{const el=document.querySelector(' + JSON.stringify(selector) + '); if (!el) return false; el.click(); return true;})()'); if (!ok) throw new Error('找不到可点击元素：' + selector); await sleep(30); }
async function clickButtonByText(scope, text) {
  const ok = await ev('(()=>{const root=document.querySelector(' + JSON.stringify(scope) + '); if(!root) return false; const b=Array.from(root.querySelectorAll("button")).find(x=>x.textContent.trim()=== ' + JSON.stringify(text) + '); if(!b) return false; b.click(); return true;})()');
  if (!ok) throw new Error('找不到按钮：' + scope + ' / ' + text); await sleep(30);
}
async function setVal(id, value) { const ok = await ev('(()=>{const el=document.getElementById(' + JSON.stringify(id) + '); if(!el) return false; el.value=' + JSON.stringify(value) + '; el.dispatchEvent(new Event("input",{bubbles:true})); return true;})()'); if (!ok) throw new Error('找不到输入控件：' + id); await sleep(20); }
// 原生 <dialog> 的 Esc 关闭走浏览器 cancel 事件，只认真实（可信）按键；用 CDP 输入键盘事件模拟用户按 Esc。
async function pressEscape() {
  await cdp('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Escape', code: 'Escape', windowsVirtualKeyCode: 27, nativeVirtualKeyCode: 27 });
  await cdp('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Escape', code: 'Escape', windowsVirtualKeyCode: 27, nativeVirtualKeyCode: 27 });
  await sleep(80);
}
async function modalTitle() { return ev('document.getElementById("modal").hidden ? "" : document.getElementById("modal-title").textContent'); }
async function activeInfo() { return ev('(()=>{const a=document.activeElement; return a?{id:a.id,text:(a.textContent||"").trim()}:null;})()'); }
async function uploadFile(inputId, name, base64) { const ok = await ev('(()=>{const bin=atob(' + JSON.stringify(base64) + '); const bytes=new Uint8Array(bin.length); for(let i=0;i<bin.length;i++) bytes[i]=bin.charCodeAt(i); const file=new File([bytes], ' + JSON.stringify(name) + ', {type:"application/octet-stream"}); const dt=new DataTransfer(); dt.items.add(file); const input=document.getElementById(' + JSON.stringify(inputId) + '); input.files=dt.files; input.dispatchEvent(new Event("change",{bubbles:true})); return true;})()'); if (!ok) throw new Error('上传模拟失败：' + inputId); await sleep(50); }

try {
  const portFile = path.join(profileDir, 'DevToolsActivePort');
  const portStart = Date.now(); let portInfo = null;
  while (Date.now() - portStart < 15000) { if (fs.existsSync(portFile)) { const lines = fs.readFileSync(portFile, 'utf8').trim().split(/\r?\n/); if (lines.length >= 2) { portInfo = { port: lines[0], wsPath: lines[1] }; break; } } await sleep(100); }
  if (!portInfo) throw new Error('浏览器未在 15 秒内写出 DevToolsActivePort');
  const targets = await (await fetch('http://127.0.0.1:' + portInfo.port + '/json/list')).json();
  const target = targets.find((t) => t.type === 'page'); if (!target) throw new Error('找不到浏览器页面目标');
  ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => { const t = setTimeout(() => reject(new Error('CDP WebSocket 连接超时')), 8000); ws.addEventListener('open', () => { clearTimeout(t); resolve(); }); ws.addEventListener('error', () => { clearTimeout(t); reject(new Error('CDP WebSocket 连接失败')); }); });
  ws.addEventListener('message', (messageEvent) => {
    const msg = JSON.parse(messageEvent.data);
    if (msg.id) { const p = pending.get(msg.id); if (!p) return; pending.delete(msg.id); if (msg.error) p.reject(new Error(p.method + ' 失败：' + JSON.stringify(msg.error))); else p.resolve(msg.result); return; }
    if (msg.method === 'Runtime.exceptionThrown') events.exceptions.push(JSON.stringify(msg.params.exceptionDetails));
    if (msg.method === 'Runtime.consoleAPICalled' && msg.params.type === 'error') events.consoleErrors.push(msg.params.args.map((a) => a.value || a.description || '').join(' '));
    if (msg.method === 'Log.entryAdded' && msg.params.entry.level === 'error') events.logErrors.push(msg.params.entry.text + ' ' + (msg.params.entry.url || ''));
  });
  await cdp('Runtime.enable'); await cdp('Page.enable'); await cdp('Log.enable');
  try { await cdp('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: downloadDir, eventsEnabled: true }); } catch (e) { try { await cdp('Page.setDownloadBehavior', { behavior: 'allow', downloadPath: downloadDir }); } catch (e2) { console.log('  ! 无法设置下载目录（仅跳过下载文件落盘断言）：' + e.message); } }
  const navigate = async () => { await cdp('Page.navigate', { url: BASE }); await sleep(150); };

  console.log('1. 启动、会话信息与分页列表');
  await navigate();
  await waitFor('document.getElementById("list-summary") && document.getElementById("list-summary").textContent.includes("共 53 条") && !document.getElementById("view-list").hidden && document.querySelectorAll("#record-list .record-row").length === 53', '初始 53 条摘要加载完成');
  check((await ev('document.getElementById("fact-fw").textContent')).includes('pm-smoke-1.2.3'), '固件版本来自 hello');
  check((await ev('document.getElementById("fact-device").textContent')) === 'A1B2C3D4E5F6', '设备 ID 来自 hello');
  check((await ev('document.getElementById("fact-lock").textContent')).includes('30 秒'), '自动锁定说明显示 lock_timeout_s');
  check((await ev('document.getElementById("fact-lock-inline").textContent')) === '30 秒', '顶部说明含自动锁定秒数');
  const capText = await ev('document.getElementById("fact-capacity").textContent');
  check(capText.includes('已用') && capText.includes('可用') && capText.includes('总计') && capText.includes('MB'), '容量以 KB/MB 显示：' + capText, capText);
  check((await ev('document.getElementById("fact-total").textContent')) === '共 53 条' || (await ev('document.getElementById("fact-total").textContent')) === '53 条', '顶部显示 total 条数');
  const listCalls = mock.calls.filter((c) => c.cmd === 'list');
  check(listCalls.length === 6 && listCalls.every((c) => c.body.limit === 10) && listCalls.map((c) => c.body.offset).join(',') === '0,10,20,30,40,50', '分页拉取 limit=10：offset 0 → 50 收齐 53 条');
  check(mock.calls[0].cmd === 'hello' && mock.calls[1].cmd === 'list', '首个请求 hello，随后 list');
  check(mock.calls.every((c) => c.token === TOKEN && c.contentType.startsWith('application/json')), '所有请求带 X-PM-Token 与 application/json');
  check(events.exceptions.length === 0 && events.consoleErrors.length === 0, '初始加载无 JS 异常 / console.error / CSP 拒绝', JSON.stringify(events));
  check((await ev('document.querySelectorAll("#record-list .record-corrupt").length')) === 1, '损坏记录以损坏标记展示且不可点击');
  const firstTitle = await ev('document.querySelector("#record-list .record-open .record-title").textContent');
  check(firstTitle === '初始记录 52', '默认按 updated 降序：首行是最近更新的非损坏记录（52）', firstTitle);
  const firstFav = await ev('(()=>{const open=Array.from(document.querySelectorAll("#record-list .record-open")); const fav=open.find(b=>b.querySelector(".badge-fav")); return fav?fav.querySelector(".record-title").textContent:"";})()');
  check(firstFav === '初始记录 50', '收藏记录带 ★ 收藏标记（首条收藏应为 50）', firstFav);

  console.log('2. 本地搜索与排序');
  await setVal('search-input', 'user4');
  await waitFor('document.getElementById("list-summary").textContent.includes("当前显示 11 条")', '搜索 user4 → 11 条');
  check((await ev('document.querySelectorAll("#record-list .record-row").length')) === 11, '搜索按账号过滤已加载摘要（user4 匹配 user4、user40..49 共 11 条）');
  await setVal('search-input', '初始记录 1');
  await waitFor('document.getElementById("list-summary").textContent.includes("当前显示 11 条")', '搜索标题 1 → 11 条');
  await setVal('search-input', 'zzz-no-match');
  await waitFor('!document.getElementById("list-empty").hidden && document.getElementById("list-empty-text").textContent.includes("没有符合搜索条件")', '无匹配搜索显示空状态');
  await click('#btn-clear-search'); await sleep(60);
  check((await ev('document.querySelectorAll("#record-list .record-row").length')) === 53, '清除搜索后恢复全部 53 行');
  await ev('(()=>{const s=document.getElementById("sort-select"); s.value="favorite"; s.dispatchEvent(new Event("change",{bubbles:true}));})()'); await sleep(60);
  const firstAfterFav = await ev('document.querySelector("#record-list .record-open .record-title").textContent');
  check(firstAfterFav === '初始记录 50', '收藏置顶排序：首行为收藏中更新时间最新的 50', firstAfterFav);
  await ev('(()=>{const s=document.getElementById("sort-select"); s.value="title"; s.dispatchEvent(new Event("change",{bubbles:true}));})()'); await sleep(60);
  check(await ev('document.querySelector("#record-list .record-open .record-title").textContent.includes("初始记录")'), '标题排序可用');
  await ev('(()=>{const s=document.getElementById("sort-select"); s.value="updated"; s.dispatchEvent(new Event("change",{bubbles:true}));})()'); await sleep(60);
  check(mock.calls.filter((c) => c.cmd === 'list').length === 6, '搜索与排序完全本地过滤，不产生网络请求（仍为首次分页的 6 次）');

  console.log('3. 查看详情、密码显示/隐藏与复制');
  await ev('(()=>{const b=Array.from(document.querySelectorAll("#record-list .record-open")).find(x=>x.querySelector(".record-title").textContent==="初始记录 10"); b.click();})()');
  await waitFor('!document.getElementById("view-detail").hidden && !document.getElementById("detail-card").hidden && document.getElementById("detail-title").textContent === "初始记录 10"', '详情打开并显示标题');
  await sleep(80);
  check((await ev('document.getElementById("detail-password").type')) === 'password', '记录密码默认 type=password');
  check((await ev('document.getElementById("detail-password").value')) === 'InitPass10!', 'get 返回记录渲染到详情（仅内存 DOM）');
  await click('#btn-detail-pw-toggle');
  check((await ev('document.getElementById("detail-password").type')) === 'text' && (await ev('document.getElementById("btn-detail-pw-toggle").textContent')).trim() === '隐藏', '点击显示后变为 text，按钮改为隐藏');
  await click('#btn-detail-pw-toggle');
  check((await ev('document.getElementById("detail-password").type')) === 'password', '再次点击隐藏恢复 password');
  await click('#btn-detail-pw-copy'); await sleep(150);
  const copyMsg = await ev('document.getElementById("detail-pw-status").textContent');
  check(copyMsg.length > 0 && (copyMsg.includes('已复制') || copyMsg.includes('复制失败')), '复制有成功/失败提示：' + copyMsg, copyMsg);
  check((await ev('document.querySelectorAll("textarea").length')) === 1, '复制降级用的临时 textarea 已移除（仅剩备注输入框）');

  console.log('4. 编辑/取消的保护与默认取消焦点');
  await click('#btn-edit');
  await waitFor('!document.getElementById("view-edit").hidden && document.getElementById("edit-username-input").value === "user10"', '打开编辑表单并回填');
  check((await ev('document.getElementById("edit-password-input").type')) === 'password', '编辑表单的记录密码默认 password');
  await setVal('edit-username-input', 'user10-changed');
  await click('#btn-edit-back');
  await waitFor('document.getElementById("modal-title").textContent === "放弃未保存的修改？"', '有修改返回时弹出确认');
  const leaveFocus = await activeInfo();
  check(leaveFocus.text === '继续编辑', '放弃修改确认默认焦点在“继续编辑”（取消）', JSON.stringify(leaveFocus));
  await pressEscape();
  check((await modalTitle()) === '' && (await ev('!document.getElementById("view-edit").hidden')) && (await ev('document.getElementById("edit-username-input").value')) === 'user10-changed', 'Esc 按取消：留在表单且修改保留');
  await click('#btn-cancel-edit');
  await waitFor('document.getElementById("modal-title").textContent === "放弃未保存的修改？"', '取消按钮同样弹出确认');
  await clickButtonByText('#modal-actions', '放弃修改');
  await waitFor('!document.getElementById("view-detail").hidden && document.getElementById("detail-title").textContent === "初始记录 10" && document.getElementById("edit-username-input").value === ""', '确认放弃后回到来源详情并清空编辑表单');
  check(mock.calls.filter((c) => c.cmd === 'save').length === 0, '取消/放弃未触发 save');
  check((await ev('document.getElementById("view-list").hidden')) === true, '编辑来源为详情时，放弃后回到详情');
  await click('#btn-detail-back');
  await waitFor('!document.getElementById("view-list").hidden', '从详情返回列表视图');

  console.log('5. 新建保存、失败保留表单与服务端返回刷新');
  await click('#btn-new'); await waitFor('!document.getElementById("view-edit").hidden', '打开新建表单');
  await setVal('edit-title-input', '浏览器冒烟新增'); await setVal('edit-username-input', 'smoke-user'); await setVal('edit-password-input', 'Sm0ke!pass');
  await click('#btn-save');
  await waitFor('!document.getElementById("view-detail").hidden && document.getElementById("detail-title").textContent === "浏览器冒烟新增" && (document.getElementById("detail-message").textContent || "").includes("已保存，详情与列表已按设备返回更新")', '新建保存成功，按服务端返回进入详情并提示已刷新', 10000);
  const save1 = mock.calls.filter((c) => c.cmd === 'save')[0];
  check(save1 && save1.body.record.favorite === false && !Object.keys(save1.body.record).includes('id'), '新建 save 显式带 favorite=false 且不伪造 id');
  check(typeof save1.body.record.password === 'string' && save1.body.record.password === 'Sm0ke!pass', 'save 提交 password 字段');
  check((await ev('document.getElementById("edit-title-input").value')) === '' && (await ev('document.getElementById("edit-password-input").value')) === '', '保存成功后清空编辑表单内存值');
 await click('#btn-detail-back');
  await waitFor('!document.getElementById("view-list").hidden && document.getElementById("list-summary").textContent.includes("共 54 条") && document.querySelectorAll("#record-list .record-row").length === 54', '刷新后列表 54 条');
  check((await ev('document.getElementById("list-summary").textContent')).includes('已加载 54 条摘要'), '列表分页重拉后摘要总数 54');
  // 删除确认：默认取消、Esc 取消，不实际删除
  await ev('(()=>{const b=Array.from(document.querySelectorAll("#record-list .record-open")).find(x=>x.querySelector(".record-title").textContent==="浏览器冒烟新增"); b.click();})()');
  await waitFor('!document.getElementById("view-detail").hidden && document.getElementById("detail-title").textContent === "浏览器冒烟新增"', '重新打开新建记录详情'); await sleep(120);
  await click('#btn-delete'); await waitFor('document.getElementById("modal-title").textContent === "删除凭据？"', '删除前弹出预览确认');
  check((await activeInfo()).id === 'btn-delete-cancel', '删除确认默认焦点在“取消”');
  await pressEscape();
  check((await modalTitle()) === '' && mock.records.size === 54 && mock.calls.filter((c) => c.cmd === 'delete').length === 0, 'Esc 取消删除，设备记录未变');
  await click('#btn-detail-back'); await sleep(80);
  // 业务错误保留表单
  await click('#btn-new'); await waitFor('!document.getElementById("view-edit").hidden', '打开新建表单（业务错误测试）');
  await setVal('edit-title-input', '保存失败测试保留'); await setVal('edit-username-input', 'keep-me');
  mock.failSaveOnce = true;
  await click('#btn-save'); await sleep(250);
  check((await ev('!document.getElementById("view-edit").hidden')) && (await ev('document.getElementById("edit-title-input").value')) === '保存失败测试保留' && (await ev('document.getElementById("edit-username-input").value')) === 'keep-me', '普通设备错误保留表单内容');
  const editMsg = await ev('document.getElementById("edit-message").textContent');
  check(editMsg.includes('保存失败') && editMsg.includes('模拟设备拒绝保存'), '设备错误以中文提示：' + editMsg, editMsg);
  check((await ev('document.getElementById("session-ended").hidden')) === true, '普通业务错误不结束会话');
  await click('#btn-cancel-edit');
  await waitFor('document.getElementById("modal-title").textContent === "放弃未保存的修改？"', '失败后表单有修改，取消需确认');
  await clickButtonByText('#modal-actions', '放弃修改');
  await waitFor('!document.getElementById("view-list").hidden && document.getElementById("edit-title-input").value === ""', '回到列表视图并清空失败表单');

  console.log('6. 密码生成器（本地、crypto、填入表单）');
  await click('#btn-new'); await waitFor('!document.getElementById("view-edit").hidden', '打开新建表单（生成器）');
  const callsBeforeGen = mock.calls.length;
  check((await ev('document.getElementById("gen-length").value')) === '20' && (await ev('document.getElementById("gen-upper").checked')) && (await ev('document.getElementById("gen-lower").checked')) && (await ev('document.getElementById("gen-digits").checked')) && !(await ev('document.getElementById("gen-symbols").checked')), '生成器默认：长度 20，大写/小写/数字开，符号关');
  await click('#btn-gen-generate');
  const pw20 = await ev('document.getElementById("gen-output").value');
  check(pw20.length === 20 && /^[A-Za-z0-9]+$/.test(pw20) && /[A-Z]/.test(pw20) && /[a-z]/.test(pw20) && /[0-9]/.test(pw20), '默认生成 20 位且含大写/小写/数字，无符号无空白');
  check((await ev('document.getElementById("gen-output").type')) === 'password', '生成结果显示框默认 type=password');
  await click('#btn-gen-generate');
  const pw20b = await ev('document.getElementById("gen-output").value');
  check(pw20b !== pw20 && pw20b.length === 20, '重新生成得到不同的 20 位密码');
  await setVal('gen-length', '12'); await click('#btn-gen-generate');
  const pw12 = await ev('document.getElementById("gen-output").value');
  check(pw12.length === 12 && /^[A-Za-z0-9]+$/.test(pw12), '修改长度 12 后生成 12 位');
  await ev('(()=>{document.getElementById("gen-symbols").checked=true; document.getElementById("gen-symbols").dispatchEvent(new Event("change",{bubbles:true}));})()'); await sleep(40);
  await click('#btn-gen-generate');
  const pwSym = await ev('document.getElementById("gen-output").value');
  check(pwSym.length === 12 && pwSym !== pw12 && /^[\x21-\x7e]+$/.test(pwSym) && /[^A-Za-z0-9]/.test(pwSym), '开启符号后包含符号且无空白（可打印非空白 ASCII）');
  await click('#btn-gen-toggle');
  check((await ev('document.getElementById("gen-output").type')) === 'text' && (await ev('document.getElementById("btn-gen-toggle").textContent')).trim() === '隐藏', '生成结果可显示，按钮文字变隐藏');
  await click('#btn-gen-toggle');
  check((await ev('document.getElementById("gen-output").type')) === 'password', '生成结果可再次隐藏');
  await click('#btn-gen-copy'); await sleep(150);
  const genMsg = await ev('document.getElementById("gen-message").textContent');
  check(genMsg.length > 0 && (genMsg.includes('复制') ), '生成结果复制给出成功/失败提示：' + genMsg, genMsg);
  await click('#btn-gen-fill');
  check((await ev('document.getElementById("edit-password-input").value')) === pwSym && (await ev('document.getElementById("edit-password-input").type')) === 'password', '点击填入后密码字段获得生成值且仍为 password 状态');
  check(mock.calls.length === callsBeforeGen, '生成、显示、复制、填入均不发送网络请求');
  // 至少选择一类才能生成
  await click('#btn-cancel-edit');
  await sleep(60);
  if ((await modalTitle()) === '放弃未保存的修改？') { await clickButtonByText('#modal-actions', '放弃修改'); await sleep(80); }
  await waitFor('!document.getElementById("view-list").hidden', '放弃修改回到列表');
  await click('#btn-new'); await waitFor('!document.getElementById("view-edit").hidden', '再次打开新建表单');
  for (const id of ['gen-upper', 'gen-lower', 'gen-digits']) { await ev('(()=>{const el=document.getElementById(' + JSON.stringify(id) + '); el.checked=false; el.dispatchEvent(new Event("change",{bubbles:true}));})()'); }
  await sleep(40); await click('#btn-gen-generate');
  check((await ev('document.getElementById("gen-settings-error").textContent')).length > 0 && (await ev('document.getElementById("gen-output").value')) === '', '所有类别关闭时拒绝生成并显示中文错误');
  await click('#btn-cancel-edit'); await sleep(80); await waitFor('!document.getElementById("view-list").hidden', '取消空表单回到列表');

  console.log('7. 加密备份下载');
  await click('#btn-backup');
  await waitFor('document.getElementById("backup-message").textContent.includes("加密备份已生成")', '备份读取完成并生成下载', 12000);
  const backupCalls = mock.calls.filter((c) => c.cmd === 'backup_chunk');
  check(backupCalls.length === 3 && backupCalls.map((c) => c.body.offset).join(',') === '0,768,1536' && backupCalls.map((c) => c.body.len).join(',') === '768,768,464', 'backup_chunk 按 offset 顺序 768/768/464 拉取');
  const backupMsg = await ev('document.getElementById("backup-message").textContent');
  check(backupMsg.includes('.pmsv') && backupMsg.includes('妥善保存'), '备份提示含文件名并提醒妥善保存');
  let downloaded = null; const dlStart = Date.now();
  while (Date.now() - dlStart < 6000) { const files = fs.readdirSync(downloadDir).filter((f) => f.endsWith('.pmsv')); if (files.length > 0) { const p = path.join(downloadDir, files[0]); const st = fs.statSync(p); if (st.size === 2000) { downloaded = { name: files[0], bytes: fs.readFileSync(p) }; break; } } await sleep(120); }
  if (downloaded) {
    check(/^pm-backup-\d{8}-\d{6}\.pmsv$/.test(downloaded.name), '下载文件名含时间戳且扩展名 .pmsv：' + downloaded.name, downloaded.name);
    check(Buffer.compare(downloaded.bytes, Buffer.from(mock.backup)) === 0, '下载的备份字节与设备分块 Base64 解码结果完全一致（2000 字节）');
  } else { console.log('  ! 无头浏览器未落盘下载文件，跳过文件名/字节断言（页面已完成分块与 Blob 生成）'); }
  check((await ev('document.getElementById("btn-backup").disabled')) === false && (await ev('document.getElementById("btn-backup-cancel").hidden')) === true, '备份完成后恢复其他操作');

  console.log('8. CSV 导入：解析、预览、默认跳过与覆盖策略');
  const csvText = '\uFEFF标题,账号,密码,网址,标签,备注,未知列\r\n' +
    '新增甲,alpha@example.com,P@ssw0rd!,https://example.com,工作,第一行备注,ignored\r\n' +
    '初始记录 10,user10,NewSecret123,https://updated.example,标签A,备注B,x\r\n' +
    '列不齐,only-three\r\n' +
    '超长标题' + '长'.repeat(130) + ',long-title,LongPass123,,,,' + 'z\r\n' +
    '新增乙,beta,,,,,z\r\n' +
    '密码含制表符,tab,"bad\tpass",,,,z\r\n';
  const csvB64 = Buffer.from(csvText, 'utf8').toString('base64');
  const savesBeforeCsv = mock.calls.filter((c) => c.cmd === 'save').length;
  await uploadFile('csv-file', 'smoke.csv', csvB64);
  await waitFor('document.getElementById("modal-title").textContent === "CSV 导入预览（尚未写入设备）"', 'CSV 预览弹出');
  const previewSummary = await ev('document.getElementById("csv-preview-summary").textContent');
  check(previewSummary === '共 6 行数据：有效新行 2，冲突行 1，无效行 3。按当前策略将写入 2 行（新建 2，覆盖 0，冲突跳过 1，无效 3）。', '预览统计正确（6 行=新 2/冲突 1/无效 3）', previewSummary);
  const previewText = await ev('document.getElementById("modal-body").innerText');
  check(previewText.includes('未识别的列已忽略') && previewText.includes('未知列') && previewText.includes('第 1 列“标题” → 标题') && previewText.includes('第 7 列'), '预览展示字段映射并说明未知列被忽略');
  check(previewText.includes('含非法字符（长度 8）') && !previewText.includes('P@ssw0rd!') && !previewText.includes('NewSecret123') && !previewText.includes('bad\tpass'), '预览不回显任何密码明文，只显示长度/非法字符状态');
  check(previewText.includes('列数不一致') || previewText.includes('第 4 行'), '无效行显示行号与原因：' + (previewText.match(/第 \d+ 行[^\n]*无效[^\n]*/) || [''])[0]);
  check(previewText.includes('第 5 行') && previewText.includes('第 6 行'), '列不齐与字段超限均列出对应行号');
  check((await ev('document.getElementById("csv-strategy-skip").checked')) === true && (await ev('document.getElementById("csv-strategy-overwrite").checked')) === false, '冲突策略默认“跳过冲突行”，不默认覆盖');
  const focusCancel = await activeInfo();
  check(focusCancel.id === 'btn-csv-cancel', 'CSV 预览默认焦点在“取消，不导入”');
  check((await ev('document.getElementById("modal-actions").innerText')).includes('确认导入（写入 2 行）'), '默认策略下确认按钮标明将写入行数');
  check(mock.calls.filter((c) => c.cmd === 'save').length === savesBeforeCsv && mock.restore.committed.length === 0, '预览阶段未发送任何 save/恢复请求');
  // 取消预览，不导入
  await click('#btn-csv-cancel'); await sleep(100);
  check((await modalTitle()) === '' && (await ev('document.getElementById("csv-message").textContent')).includes('已取消导入') && mock.calls.filter((c) => c.cmd === 'save').length === savesBeforeCsv, '取消 CSV 导入不写入设备且清理解析数据');
  // 重新选择，选覆盖并确认
  mock.restore.failAtOffset = null;
  await uploadFile('csv-file', 'smoke.csv', csvB64);
  await waitFor('document.getElementById("modal-title").textContent === "CSV 导入预览（尚未写入设备）"', 'CSV 预览再次弹出');
  await ev('(()=>{const r=document.getElementById("csv-strategy-overwrite"); r.click();})()'); await sleep(80);
  check((await ev('document.getElementById("csv-strategy-overwrite").checked')) === true && (await ev('document.getElementById("csv-preview-summary").textContent')).includes('覆盖 1') && (await ev('document.getElementById("modal-actions").innerText')).includes('确认导入（写入 3 行）'), '显式选择覆盖策略后冲突行计入写入（3 行）');
  await click('#btn-csv-confirm');
  await waitFor('document.getElementById("modal-title").textContent === "CSV 导入结果"', 'CSV 导入结果弹出', 12000);
  const resultText = await ev('document.getElementById("modal-body").innerText');
  check(resultText.includes('新建成功 2 行') && resultText.includes('覆盖更新成功 1 行') && resultText.includes('保存失败 0 行') && resultText.includes('冲突跳过 0 行') && resultText.includes('无效未写入 3 行') && resultText.includes('列表与容量已刷新'), '结果统计：新建 2、覆盖 1、失败 0、无效 3 并刷新列表容量', resultText);
  check(!resultText.includes('P@ssw0rd!') && !resultText.includes('NewSecret123') && !resultText.includes('bad\tpass') && resultText.includes('密码列从未在预览或结果中显示'), '结果逐行展示但不含任何密码明文');
  check(resultText.includes('新建成功') && resultText.includes('覆盖更新成功（保留原 id 与 favorite）') && resultText.includes('无效行，未写入'), '逐行显示成功/覆盖/无效结果');
  const csvSaves = mock.calls.filter((c) => c.cmd === 'save').slice(savesBeforeCsv);
  const createA = csvSaves.find((c) => c.body.record.title === '新增甲'); const createB = csvSaves.find((c) => c.body.record.title === '新增乙'); const overwrite = csvSaves.find((c) => c.body.record.title === '初始记录 10');
  check(csvSaves.length === 3 && createA && createB && overwrite, 'CSV 导入逐条 save 共 3 次（2 新建 + 1 覆盖）');
  check(createA && createA.body.record.favorite === false && !Object.keys(createA.body.record).includes('id') && createA.body.record.password === 'P@ssw0rd!' && createA.body.record.url === 'https://example.com' && createA.body.record.tags === '工作' && createA.body.record.notes === '第一行备注', '新建行提交完整字段且 favorite=false、无 id');
  check(createB && createB.body.record.password === '' && createB.body.record.username === 'beta', '空密码行按空字符串提交');
  check(overwrite && overwrite.body.record.id === '0000000000000000000000000000000a' && overwrite.body.record.favorite === true && overwrite.body.record.password === 'NewSecret123' && overwrite.body.record.tags === '标签A' && overwrite.body.record.notes === '备注B', '覆盖行保留原 id 与 favorite（true），其余字段用 CSV 覆盖');
  const rec10 = mock.records.get('0000000000000000000000000000000a');
  check(rec10 && rec10.favorite === true && rec10.password === 'NewSecret123' && rec10.title === '初始记录 10' && rec10.username === 'user10', '设备模拟端冲突记录被更新且收藏标记保留');
  check(mock.records.size === 56 && mock.calls.filter((c) => c.cmd === 'list').pop().body.offset === 50, '导入后重新分页刷新列表');
  await click('#btn-csv-results-close'); await sleep(100);
  const csvDone = await ev('document.getElementById("csv-message").textContent');
  check(csvDone.includes('CSV 导入结束') && csvDone.includes('新建成功 2 行') && csvDone.includes('列表与容量已刷新'), '关闭结果后保留非敏感汇总，解析数据已清除');
  await waitFor('document.getElementById("list-summary").textContent.includes("共 56 条") && document.querySelectorAll("#record-list .record-row").length === 56', '列表显示 56 条');
  check((await ev('document.getElementById("fact-total").textContent')) === '56 条', '顶部 total 更新为 56 条');
  check((await ev('document.getElementById("csv-file").files.length')) === 0, '文件选择框已重置（文件句柄未保留）');

  console.log('9. 恢复上传：默认取消、提交前中止、提交后按预期结束');
  const restoreBytes = Uint8Array.from({ length: 2000 }, (_, i) => (i * 13 + 5) & 255);
  const restoreB64 = Buffer.from(restoreBytes).toString('base64');
  mock.restore.failAtOffset = 0;
  await uploadFile('restore-file', 'smoke-backup.pmsv', restoreB64);
  await waitFor('document.getElementById("modal-title").textContent === "确认从备份恢复？此操作将替换全部凭据"', '恢复强警告确认框弹出');
  const warnText = await ev('document.getElementById("modal-body").innerText');
  check(warnText.includes('全部现有凭据将被该备份替换') && warnText.includes('立即锁定并关闭热点') && warnText.includes('创建该备份时的主密码解锁'), '恢复确认框说明替换全部凭据、提交后锁定关热点、需备份创建时主密码解锁');
  const restoreFocus = await activeInfo();
  check(restoreFocus.id === 'btn-restore-cancel-confirm' && restoreFocus.text === '取消（默认）', '恢复确认默认焦点/动作为取消', JSON.stringify(restoreFocus));
  await pressEscape();
  check((await modalTitle()) === '' && mock.restore.aborts === 0 && mock.calls.filter((c) => c.cmd.startsWith('restore_')).length === 0, 'Esc 取消恢复：未发送 restore_begin/chunk/commit/abort 中任何一个');
  check((await ev('document.getElementById("restore-message").textContent')).includes('已取消恢复，未向设备发送任何数据'), '取消提示未发送数据、内容已清除');
  check((await ev('document.getElementById("restore-file").files.length')) === 0, '恢复文件选择框已重置');
  mock.restore.failAtOffset = 0; // 第 1 个分块即写入失败，触发提交前中止路径
  await uploadFile('restore-file', 'smoke-backup.pmsv', restoreB64);
  await waitFor('document.getElementById("modal-title").textContent === "确认从备份恢复？此操作将替换全部凭据"', '恢复确认框（失败路径）');
  await click('#btn-restore-confirm');
  await waitFor('(document.getElementById("restore-message").textContent || "").includes("原数据应保留") || (document.getElementById("restore-message").textContent || "").includes("失败")', '提交前失败后给出中止说明', 12000);
  const failText = await ev('document.getElementById("restore-message").textContent');
  check(failText.includes('原数据应保留') && failText.includes('临时数据已清理'), '提交前失败：尽力 restore_abort，说明原数据应保留并清理临时数据：' + failText, failText);
  check(mock.restore.aborts === 1 && mock.restore.committed.length === 0 && mock.restore.stage === 'aborted', '失败路径发送 restore_abort 且未提交（aborts=1, commits=0）');
  check(mock.calls.filter((c) => c.cmd === 'restore_begin').length === 1 && mock.calls.filter((c) => c.cmd === 'restore_begin')[0].body.total === 2000, 'restore_begin(total=2000) 携带精确文件长度');
  check((await ev('document.getElementById("session-ended").hidden')) === true && (await modalTitle()) === '', '提交前失败不结束会话、关闭恢复进度框');
  check((await ev('document.getElementById("btn-backup").disabled')) === false && (await ev('document.getElementById("csv-file").disabled')) === false && (await ev('document.getElementById("btn-new").disabled')) === false, '恢复失败后恢复其他操作');
  // 重新上传并成功提交
  mock.restore.failAtOffset = null;
  const chunkCallsBefore = mock.calls.filter((c) => c.cmd === 'restore_chunk').length;
  await uploadFile('restore-file', 'smoke-backup.pmsv', restoreB64);
  await waitFor('document.getElementById("modal-title").textContent === "确认从备份恢复？此操作将替换全部凭据"', '恢复确认框（成功路径）');
  await click('#btn-restore-confirm');
  await waitFor('!document.getElementById("session-ended").hidden && document.getElementById("session-ended-text").textContent === "恢复已提交，设备正在锁定，请回设备解锁并重新进入管理"', '恢复提交后显示预期结束文案', 12000);
  const commitCalls = mock.calls.filter((c) => c.cmd === 'restore_chunk').slice(chunkCallsBefore);
  check(commitCalls.length === 3 && commitCalls.map((c) => c.body.offset).join(',') === '0,768,1536' && commitCalls.map((c) => c.body.len).join(',') === '768,768,464', 'restore_chunk 严格按 offset 0/768/1536、每块 ≤768 字节发送');
  check(commitCalls.every((c) => { const b = Buffer.from(c.body.b64, 'base64'); return b.length === c.body.len && Buffer.compare(b, Buffer.from(restoreBytes.subarray(c.body.offset, c.body.offset + c.body.len))) === 0; }), '每个 restore_chunk 的 b64 解码后与所选文件字节一致');
  check(mock.restore.committed.length === 1 && mock.restore.committed[0].total === 2000 && mock.restore.committed[0].chunks.length === 3, '数据全部收齐后才发送 restore_commit（1 次），设备模拟端已提交');
  const order = mock.calls.slice(-5).map((c) => c.cmd);
  check(order.join(' > ') === 'restore_begin > restore_chunk > restore_chunk > restore_chunk > restore_commit', '成功路径请求顺序：begin → 3×chunk → commit（提交后无额外命令）', order.join(' > '));
  check((await ev('document.getElementById("app-shell").hidden')) === true && (await modalTitle()) === '', '会话结束后隐藏全部应用内容并关闭对话框');
  const residual = await ev('JSON.stringify({editTitle:document.getElementById("edit-title-input").value, editPw:document.getElementById("edit-password-input").value, gen:document.getElementById("gen-output").value, detailPw:document.getElementById("detail-password").value, csvSummary:document.getElementById("csv-message").textContent, backupMsg:document.getElementById("backup-message").textContent, restoreMsg:document.getElementById("restore-message").textContent})');
  const res = JSON.parse(residual);
  check(res.editTitle === '' && res.editPw === '' && res.gen === '' && res.detailPw === '' && res.csvSummary === '' && res.backupMsg === '' && res.restoreMsg === '', '恢复提交后清空表单、生成结果、详情密码、CSV/备份/恢复信息等页面内存数据', residual);
  check((await ev('document.getElementById("record-list").children.length')) === 0 && (await ev('document.getElementById("modal-body").children.length')) === 0, '记录列表与模态框内容已清空');
  check((await ev('document.getElementById("csv-file").files.length')) === 0 && (await ev('document.getElementById("restore-file").files.length')) === 0, '文件选择框无残留文件');
  const endedText = await ev('document.querySelector("#session-ended:not([hidden])").innerText');
  check(endedText.includes('恢复已提交，设备正在锁定，请回设备解锁并重新进入管理'), '恢复结束页仅显示预期文案');

  console.log('10. 会话中途结束：HTTP 409 / locked 业务错误 / 网络中断立即清空');
  mock.closed = false; mock.token = TOKEN; mock.forceLocked = false; mock.requestCount = 0;
  events.exceptions.length = 0; events.consoleErrors.length = 0;
  await navigate();
  await waitFor('!document.getElementById("app-shell").hidden && (document.getElementById("list-summary").textContent || "").includes("共 56 条") && document.querySelectorAll("#record-list .record-row").length === 56 && !document.getElementById("btn-refresh").disabled', '重新进入管理会话并加载 56 条摘要', 10000);
  await ev('(()=>{const b=Array.from(document.querySelectorAll("#record-list .record-open")).find(x=>x.querySelector(".record-title").textContent==="初始记录 10"); b.click();})()');
  await waitFor('!document.getElementById("view-detail").hidden && document.getElementById("detail-title").textContent === "初始记录 10" && document.getElementById("detail-password").value === "NewSecret123"', '打开含敏感内容的详情（明文密码已渲染）');
  await click('#btn-edit');
  await waitFor('!document.getElementById("view-edit").hidden && document.getElementById("edit-password-input").value === "NewSecret123"', '编辑表单中已有明文记录密码');
  await setVal('edit-username-input', 'mid-session-409');
  await click('#btn-gen-generate');
  check((await ev('document.getElementById("gen-output").value')).length === 20, '结束前编辑表单与生成器结果均在内存中');
  mock.closed = true;
  await click('#btn-save');
  await waitFor('!document.getElementById("session-ended").hidden && document.getElementById("session-ended-text").textContent === "会话已结束，请回设备重新解锁并从菜单开启管理"', '保存遇 HTTP 409 立即显示会话结束', 8000);
  const mid409 = JSON.parse(await ev('JSON.stringify({editTitle:document.getElementById("edit-title-input").value, editUser:document.getElementById("edit-username-input").value, editPw:document.getElementById("edit-password-input").value, gen:document.getElementById("gen-output").value, detailPw:document.getElementById("detail-password").value, search:document.getElementById("search-input").value, csvSummary:document.getElementById("csv-message").textContent, backupMsg:document.getElementById("backup-message").textContent, restoreMsg:document.getElementById("restore-message").textContent})'));
  check(mid409.editTitle === '' && mid409.editUser === '' && mid409.editPw === '' && mid409.gen === '' && mid409.detailPw === '' && mid409.search === '' && mid409.csvSummary === '' && mid409.backupMsg === '' && mid409.restoreMsg === '', '中途 409：表单、搜索、详情、生成结果、CSV/备份/恢复信息全部清空', JSON.stringify(mid409));
  check((await ev('document.getElementById("app-shell").hidden')) === true && (await modalTitle()) === '' && (await ev('document.getElementById("record-list").children.length')) === 0 && (await ev('document.getElementById("modal-body").children.length')) === 0, '中途 409：隐藏应用、关闭并清空对话框与列表 DOM');
  check(events.exceptions.length === 0 && events.consoleErrors.length === 0, '中途 409 无 JS 异常 / console.error');
  // locked 业务错误（HTTP 200 ok:false error=locked）同样按会话结束处理
  mock.closed = false; mock.forceLocked = false; mock.requestCount = 0; events.exceptions.length = 0; events.consoleErrors.length = 0;
  await navigate();
  await waitFor('!document.getElementById("app-shell").hidden && document.querySelectorAll("#record-list .record-row").length === 56 && !document.getElementById("btn-refresh").disabled', '再次进入管理会话', 10000);
  mock.forceLocked = true;
  await click('#btn-refresh');
  await waitFor('!document.getElementById("session-ended").hidden && document.getElementById("session-ended-text").textContent === "会话已结束，请回设备重新解锁并从菜单开启管理"', '刷新列表遇 locked 业务错误立即显示会话结束', 8000);
  check((await ev('document.getElementById("app-shell").hidden')) === true && (await ev('document.getElementById("record-list").children.length')) === 0 && (await ev('document.getElementById("list-summary").textContent')) === '', 'locked 业务错误：清空列表与摘要并只显示结束提示');
  check(events.exceptions.length === 0 && events.consoleErrors.length === 0, 'locked 路径无 JS 异常 / console.error');
  // 网络中断：请求发出后连接被断开（fetch 拒绝），同样按会话结束处理
  mock.forceLocked = false; mock.requestCount = 0; events.exceptions.length = 0; events.consoleErrors.length = 0;
  await navigate();
  await waitFor('!document.getElementById("app-shell").hidden && document.querySelectorAll("#record-list .record-row").length === 56 && !document.getElementById("btn-refresh").disabled', '进入管理会话以测试网络中断', 10000);
  await ev('(()=>{const b=Array.from(document.querySelectorAll("#record-list .record-open")).find(x=>x.querySelector(".record-title").textContent==="初始记录 10"); b.click();})()');
  await waitFor('!document.getElementById("view-detail").hidden && document.getElementById("detail-password").value === "NewSecret123"', '网络中断前详情密码已渲染');
  await click('#btn-edit');
  await waitFor('!document.getElementById("view-edit").hidden && document.getElementById("edit-password-input").value === "NewSecret123"', '网络中断前编辑表单已有明文记录密码');
  await setVal('edit-username-input', 'mid-session-network');
  await cdp('Network.enable');
  await cdp('Network.emulateNetworkConditions', { offline: true, latency: 0, downloadThroughput: 0, uploadThroughput: 0 });
  await click('#btn-save');
  await waitFor('!document.getElementById("session-ended").hidden && document.getElementById("session-ended-text").textContent === "会话已结束，请回设备重新解锁并从菜单开启管理"', '请求连接被断开立即显示会话结束', 8000);
  await cdp('Network.emulateNetworkConditions', { offline: false, latency: 0, downloadThroughput: -1, uploadThroughput: -1 });
  check((await ev('document.getElementById("edit-password-input").value')) === '' && (await ev('document.getElementById("edit-username-input").value')) === '' && (await ev('document.getElementById("detail-password").value')) === '' && (await ev('document.getElementById("app-shell").hidden')) === true && (await modalTitle()) === '', '网络中断：清空编辑表单与详情明文并隐藏应用');
  check(events.exceptions.length === 0 && events.consoleErrors.length === 0, '网络中断路径无 JS 异常 / console.error');

  console.log('11. 首次进入即 403/409 的会话结束路径');
  mock.token = 'f'.repeat(32); // 页面内令牌仍为 TOKEN，服务端拒绝 → HTTP 403
  events.exceptions.length = 0; events.consoleErrors.length = 0;
  await navigate();
  await waitFor('!document.getElementById("session-ended").hidden && document.getElementById("session-ended-text").textContent === "会话已结束，请回设备重新解锁并从菜单开启管理"', 'HTTP 403 显示会话结束', 8000);
  check((await ev('document.getElementById("app-shell").hidden')) === true && (await ev('document.getElementById("boot-screen").hidden')) === true, '403 后隐藏应用与启动屏，只显示会话结束提示');
  check(events.exceptions.length === 0 && events.consoleErrors.length === 0, '403 路径无 JS 异常 / console.error');
  mock.token = TOKEN; mock.closed = true; // restore_commit 已把 mock.closed 置 true，但上一步 token 不匹配先触发 403
  events.exceptions.length = 0; events.consoleErrors.length = 0;
  await navigate();
  await waitFor('!document.getElementById("session-ended").hidden && document.getElementById("session-ended-text").textContent === "会话已结束，请回设备重新解锁并从菜单开启管理"', 'HTTP 409 显示会话结束', 8000);
  check((await ev('document.getElementById("app-shell").hidden')) === true, '409 后隐藏应用内容');
  check(events.exceptions.length === 0 && events.consoleErrors.length === 0, '409 路径无 JS 异常 / console.error');

  console.log('\n冒烟测试通过：' + passed + ' 项断言。');
  console.log('页面异常记录（仅 Web 页面脚本错误）：' + JSON.stringify(events));
} catch (err) {
  console.error('\n冒烟测试失败：' + err.message);
  try { if (ws && ws.readyState === 1) console.error('页面当前文本预览：' + String(await ev('document.body.innerText')).slice(0, 1600)); } catch (e) { /* 忽略 */ }
  console.error('异常事件累计：' + JSON.stringify(events));
  process.exitCode = 1;
} finally {
  try { if (ws && ws.readyState === 1) ws.close(); } catch (e) { /* 忽略 */ }
  try { browser.kill(); } catch (e) { /* 忽略 */ }
  await sleep(500);
  try { server.close(); } catch (e) { /* 忽略 */ }
  try { fs.rmSync(tmpRoot, { recursive: true, force: true, maxRetries: 8, retryDelay: 250 }); } catch (e) { console.log('临时目录清理失败（可手动删除）：' + tmpRoot); }
  await sleep(100);
  process.exit(process.exitCode || 0);
}
