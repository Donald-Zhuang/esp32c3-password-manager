/*
 * ESP32-C3硬件密码管理器 · M3 网页管理前端
 * 纯 HTML/CSS/JS，无构建、无外部依赖；所有凭据只保存在当前页面的内存中。
 * 协议：同源 POST /api/cmd（application/json），请求头 X-PM-Token 来自 meta[name=pm-token]。
 * 本文件前半部分是可在 Node 中直接测试的纯函数，后半部分是页面控制器。
 */
(function (root) {
  'use strict';

  // ======================= 常量 =======================
  const API_URL = '/api/cmd';
  // 每页 10 条：板端 cJSON 构造 50 条摘要会在可用堆上分配失败（internal）。
  const PAGE_LIMIT = 10;
  const CHUNK_SIZE = 768;
  const MIN_BACKUP_BYTES = 192;
  const MAX_BACKUP_BYTES = 16 * 1024 * 1024;
  const CSV_PREVIEW_LIMIT = 300;
  const CSV_RESULT_LIMIT = 500;
  const ENDED_TEXT = '会话已结束，请回设备重新解锁并从菜单开启管理';
  const RESTORE_COMMITTED_TEXT = '恢复已提交，设备正在锁定，请回设备解锁并重新进入管理';
  const FIELD_ORDER = Object.freeze(['title', 'username', 'password', 'url', 'tags', 'notes']);
  const FIELD_LABELS = Object.freeze({ title: '标题', username: '账号', password: '密码', url: '网址', tags: '标签', notes: '备注' });
  const LIMITS = Object.freeze({ title: 128, username: 128, password: 64, url: 256, tags: 128, notes: 1024 });
  const PASSWORD_PATTERN = /^[\x20-\x7e]*$/;
  const UTF8 = new TextEncoder();

  // ======================= 字段校验（表单与 CSV 共用） =======================
  function utf8ByteLength(text) {
    return UTF8.encode(String(text)).length;
  }

  function normalizeRecordValues(raw) {
    const src = (raw && typeof raw === 'object') ? raw : {};
    const out = {};
    for (const field of FIELD_ORDER) {
      out[field] = typeof src[field] === 'string' ? src[field] : '';
    }
    return out;
  }

  function validateRecordValues(raw) {
    const v = normalizeRecordValues(raw);
    const fields = {};
    if (v.title.trim() === '') {
      fields.title = '标题不能为空（仅空白不算有效标题）';
    } else {
      const n = utf8ByteLength(v.title);
      if (n > LIMITS.title) fields.title = '标题最多 ' + LIMITS.title + ' 字节（当前 ' + n + ' 字节）';
    }
    const byteFields = ['username', 'url', 'tags', 'notes'];
    for (const field of byteFields) {
      const n = utf8ByteLength(v[field]);
      if (n > LIMITS[field]) fields[field] = FIELD_LABELS[field] + '最多 ' + LIMITS[field] + ' 字节（当前 ' + n + ' 字节）';
    }
    const pwReasons = [];
    if (!PASSWORD_PATTERN.test(v.password)) pwReasons.push('密码含非法字符（仅允许 0x20–0x7E 的可打印 ASCII，空格允许，不能含换行、制表符或中文等）');
    if (v.password.length > LIMITS.password) pwReasons.push('密码最多 ' + LIMITS.password + ' 个字符（当前 ' + v.password.length + ' 个）');
    if (pwReasons.length) fields.password = pwReasons.join('；');
    const issues = [];
    for (const field of FIELD_ORDER) {
      if (fields[field]) issues.push({ field: field, label: FIELD_LABELS[field], message: fields[field] });
    }
    return { valid: issues.length === 0, fields: fields, issues: issues, values: v };
  }

  // 只描述密码的状态，不包含任何密码字符。
  function passwordDisplaySummary(password) {
    const pw = typeof password === 'string' ? password : '';
    if (pw === '') return '为空';
    if (!PASSWORD_PATTERN.test(pw)) return '含非法字符（长度 ' + pw.length + '）';
    return '长度 ' + pw.length;
  }

  // ======================= 显示格式化 =======================
  function formatBytes(bytes) {
    if (typeof bytes !== 'number' || !Number.isFinite(bytes) || bytes < 0) return null;
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
    return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
  }

  function normalizeCapacity(raw) {
    const src = (raw && typeof raw === 'object') ? raw : {};
    const pick = function (value) {
      return (typeof value === 'number' && Number.isFinite(value) && value >= 0) ? value : null;
    };
    return { used: pick(src.used), total: pick(src.total), free: pick(src.free) };
  }

  function formatCapacity(capacity) {
    const c = normalizeCapacity(capacity);
    if (c.used === null && c.total === null && c.free === null) return '未提供';
    const part = function (value) {
      const text = formatBytes(value);
      return text === null ? '未提供' : text;
    };
    return '已用 ' + part(c.used) + ' · 可用 ' + part(c.free) + ' · 总计 ' + part(c.total);
  }

  function formatLockTimeout(seconds) {
    if (typeof seconds !== 'number' || !Number.isFinite(seconds) || seconds <= 0) return '未提供';
    return (Number.isInteger(seconds) ? String(seconds) : String(Math.round(seconds * 10) / 10)) + ' 秒';
  }

  function formatBackupFilename(date) {
    const d = (date instanceof Date && !Number.isNaN(date.getTime())) ? date : new Date();
    const p = function (n) { return String(n).padStart(2, '0'); };
    return 'pm-backup-' + d.getFullYear() + p(d.getMonth() + 1) + p(d.getDate()) + '-' + p(d.getHours()) + p(d.getMinutes()) + p(d.getSeconds()) + '.pmsv';
  }

  function formatByteCount(bytes) {
    if (typeof bytes !== 'number' || !Number.isFinite(bytes) || bytes < 0) return '0 字节';
    return String(Math.round(bytes)) + ' 字节';
  }

  // ======================= 列表：本地过滤与排序 =======================
  let titleCollator = null;
  try {
    titleCollator = new Intl.Collator('zh-Hans-CN', { numeric: true, sensitivity: 'base' });
  } catch (e) {
    titleCollator = null;
  }

  function compareTitles(a, b) {
    const sa = typeof a === 'string' ? a : '';
    const sb = typeof b === 'string' ? b : '';
    if (titleCollator) return titleCollator.compare(sa, sb);
    return sa < sb ? -1 : (sa > sb ? 1 : 0);
  }

  function filterAndSortSummaries(summaries, query, mode) {
    const list = Array.isArray(summaries) ? summaries : [];
    const q = String(query === undefined || query === null ? '' : query).trim().toLowerCase();
    const indexed = [];
    for (let i = 0; i < list.length; i++) {
      const s = list[i];
      if (!s) continue;
      const title = typeof s.title === 'string' ? s.title : '';
      const username = typeof s.username === 'string' ? s.username : '';
      if (q !== '' && !(title.toLowerCase().includes(q) || username.toLowerCase().includes(q))) continue;
      indexed.push({ s: s, i: i });
    }
    const updatedDesc = function (a, b) {
      const ua = Number.isFinite(Number(a.s.updated)) ? Number(a.s.updated) : 0;
      const ub = Number.isFinite(Number(b.s.updated)) ? Number(b.s.updated) : 0;
      return ub - ua;
    };
    indexed.sort(function (a, b) {
      if (mode === 'title') {
        const byTitle = compareTitles(a.s.title, b.s.title);
        if (byTitle !== 0) return byTitle;
        const byUpdated = updatedDesc(a, b);
        if (byUpdated !== 0) return byUpdated;
        return a.i - b.i;
      }
      if (mode === 'favorite') {
        const fa = a.s.favorite === true ? 0 : 1;
        const fb = b.s.favorite === true ? 0 : 1;
        if (fa !== fb) return fa - fb;
        const byUpdated = updatedDesc(a, b);
        if (byUpdated !== 0) return byUpdated;
        return a.i - b.i;
      }
      const byUpdated = updatedDesc(a, b);
      if (byUpdated !== 0) return byUpdated;
      return a.i - b.i;
    });
    return indexed.map(function (it) { return it.s; });
  }

  // ======================= Base64（标准字母表、严格校验） =======================
  const B64_ALPHABET = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
  const B64_PATTERN = /^[A-Za-z0-9+/]*={0,2}$/;

  function encodeBase64(bytes) {
    if (!(bytes instanceof Uint8Array)) throw new Error('Base64 编码需要 Uint8Array');
    let out = '';
    const len = bytes.length;
    let i = 0;
    while (i + 2 < len) {
      const n = (bytes[i] << 16) | (bytes[i + 1] << 8) | bytes[i + 2];
      out += B64_ALPHABET[(n >> 18) & 63] + B64_ALPHABET[(n >> 12) & 63] + B64_ALPHABET[(n >> 6) & 63] + B64_ALPHABET[n & 63];
      i += 3;
    }
    const rest = len - i;
    if (rest === 1) {
      const n = bytes[i] << 16;
      out += B64_ALPHABET[(n >> 18) & 63] + B64_ALPHABET[(n >> 12) & 63] + '==';
    } else if (rest === 2) {
      const n = (bytes[i] << 16) | (bytes[i + 1] << 8);
      out += B64_ALPHABET[(n >> 18) & 63] + B64_ALPHABET[(n >> 12) & 63] + B64_ALPHABET[(n >> 6) & 63] + '=';
    }
    return out;
  }

  function b64Value(ch) {
    return B64_ALPHABET.indexOf(ch);
  }

  function decodeBase64Strict(text) {
    if (typeof text !== 'string') throw new Error('Base64 数据不是字符串');
    if (text.length % 4 !== 0) throw new Error('Base64 数据长度不是 4 的倍数');
    if (text.length === 0) return new Uint8Array(0);
    if (!B64_PATTERN.test(text)) throw new Error('Base64 数据含非法字符或填充位置不正确');
    const pad = text.endsWith('==') ? 2 : (text.endsWith('=') ? 1 : 0);
    const out = new Uint8Array((text.length / 4) * 3 - pad);
    let oi = 0;
    for (let i = 0; i < text.length; i += 4) {
      const c0 = b64Value(text[i]);
      const c1 = b64Value(text[i + 1]);
      const last = (i + 4 === text.length);
      const c2 = text[i + 2] === '=' ? null : b64Value(text[i + 2]);
      const c3 = text[i + 3] === '=' ? null : b64Value(text[i + 3]);
      if (c0 < 0 || c1 < 0) throw new Error('Base64 数据含非法字符');
      if ((c2 === null || c3 === null) && !last) throw new Error('Base64 填充只能出现在末尾');
      if (c2 === null && c3 !== null) throw new Error('Base64 填充位置不正确');
      out[oi++] = (c0 << 2) | (c1 >> 4);
      if (c2 === null) {
        if ((c1 & 15) !== 0) throw new Error('Base64 填充位不为零，不是规范编码');
      } else {
        if (c2 < 0) throw new Error('Base64 数据含非法字符');
        out[oi++] = ((c1 & 15) << 4) | (c2 >> 2);
        if (c3 === null) {
          if ((c2 & 3) !== 0) throw new Error('Base64 填充位不为零，不是规范编码');
        } else {
          if (c3 < 0) throw new Error('Base64 数据含非法字符');
          out[oi++] = ((c2 & 3) << 6) | c3;
        }
      }
    }
    return out;
  }

  // ======================= 密码生成器 =======================
  const GEN_CLASSES = Object.freeze({
    upper: 'ABCDEFGHIJKLMNOPQRSTUVWXYZ',
    lower: 'abcdefghijklmnopqrstuvwxyz',
    digits: '0123456789',
    symbols: '!@#$%^&*()-_=+[]{};:,.?/~'
  });
  const GEN_CLASS_ORDER = Object.freeze(['upper', 'lower', 'digits', 'symbols']);
  const GEN_DEFAULTS = Object.freeze({ length: 20, upper: true, lower: true, digits: true, symbols: false });

  // 未提供的字段取默认值：长度 20，大写/小写/数字开启、符号关闭。
  function normalizeGeneratorOptions(raw) {
    const src = (raw && typeof raw === 'object') ? raw : {};
    return {
      length: src.length === undefined ? GEN_DEFAULTS.length : Number(src.length),
      upper: src.upper === undefined ? GEN_DEFAULTS.upper : src.upper === true,
      lower: src.lower === undefined ? GEN_DEFAULTS.lower : src.lower === true,
      digits: src.digits === undefined ? GEN_DEFAULTS.digits : src.digits === true,
      symbols: src.symbols === undefined ? GEN_DEFAULTS.symbols : src.symbols === true
    };
  }

  function validateGeneratorOptions(raw) {
    const o = normalizeGeneratorOptions(raw);
    if (!Number.isInteger(o.length) || o.length < 8 || o.length > 64) return '长度必须是 8 到 64 之间的整数';
    const enabled = GEN_CLASS_ORDER.filter(function (k) { return o[k]; });
    if (enabled.length === 0) return '至少选择一类字符（大写、小写、数字、符号）';
    if (enabled.length > o.length) return '长度不能小于已选字符类别的数量';
    return null;
  }

  function generatorAlphabet(raw) {
    const o = normalizeGeneratorOptions(raw);
    return GEN_CLASS_ORDER.filter(function (k) { return o[k]; }).map(function (k) { return GEN_CLASSES[k]; }).join('');
  }

  // 拒绝采样：只接受 [0, limit) 内的随机字节，limit 是 256 内 max 的最大倍数。
  function randomIndexBounded(max, nextByte) {
    if (!Number.isInteger(max) || max < 1 || max > 256) throw new Error('随机范围无效');
    if (typeof nextByte !== 'function') throw new Error('缺少加密随机源');
    const limit = 256 - (256 % max);
    for (;;) {
      const b = nextByte();
      if (!Number.isInteger(b) || b < 0 || b > 255) throw new Error('随机字节无效');
      if (b < limit) return b % max;
    }
  }

  function createCryptoByteSource() {
    const c = root.crypto;
    if (!c || typeof c.getRandomValues !== 'function') return null;
    let buf = null;
    let idx = 0;
    return function () {
      if (!buf || idx >= buf.length) {
        buf = new Uint8Array(256);
        c.getRandomValues(buf);
        idx = 0;
      }
      return buf[idx++];
    };
  }

  function generatePassword(rawOptions, byteSource) {
    const opts = normalizeGeneratorOptions(rawOptions);
    const problem = validateGeneratorOptions(opts);
    if (problem) throw new Error(problem);
    const source = typeof byteSource === 'function' ? byteSource : createCryptoByteSource();
    if (!source) throw new Error('当前浏览器不支持加密随机源（crypto.getRandomValues），无法生成密码');
    const sets = GEN_CLASS_ORDER.filter(function (k) { return opts[k]; }).map(function (k) { return GEN_CLASSES[k]; });
    const pool = sets.join('');
    for (let attempt = 0; attempt < 10000; attempt++) {
      const chars = [];
      for (let i = 0; i < opts.length; i++) chars.push(pool[randomIndexBounded(pool.length, source)]);
      const allPresent = sets.every(function (set) {
        return chars.some(function (ch) { return set.indexOf(ch) !== -1; });
      });
      if (allPresent) return chars.join('');
    }
    throw new Error('未能生成满足类别要求的密码，请重试');
  }

  // ======================= CSV：RFC4180 解析与导入计划 =======================
  class CsvFormatError extends Error {
    constructor(line, message) {
      super(message);
      this.name = 'CsvFormatError';
      this.line = line;
    }
  }

  const CSV_ALIASES = Object.freeze({
    title: ['title', 'name', '标题', '名称', '标题名'],
    username: ['username', 'user', 'login', 'email', '账号', '用户名', '邮箱', '登录名'],
    password: ['password', 'pass', 'pwd', '密码'],
    url: ['url', 'website', 'site', '网址', '站点', '地址'],
    tags: ['tags', 'tag', '标签'],
    notes: ['notes', 'note', '备注', '说明']
  });
  const CSV_ALIAS_TO_FIELD = (function () {
    const map = new Map();
    for (const field of FIELD_ORDER) {
      for (const alias of CSV_ALIASES[field]) map.set(alias, field);
    }
    return map;
  })();

  function normalizeCsvHeader(name) {
    return String(name === undefined || name === null ? '' : name).replace(/^\uFEFF/, '').replace(/\s+/g, '').toLowerCase();
  }

  // 返回 [{ line, fields }]：line 为记录序号（表头是第 1 行，记录内的换行不另计行号）。
  function parseCsvText(text) {
    if (typeof text !== 'string') throw new CsvFormatError(0, 'CSV 内容无效');
    const records = [];
    let fields = [];
    let field = '';
    let inQuotes = false;
    let afterQuote = false;
    let fieldStart = true;
    let recordStarted = false;
    let recordLine = 1;
    let i = 0;
    const n = text.length;
    const endRecord = function () {
      fields.push(field);
      records.push({ line: recordLine, fields: fields });
      fields = [];
      field = '';
      inQuotes = false;
      afterQuote = false;
      fieldStart = true;
      recordStarted = false;
      recordLine += 1;
    };
    while (i < n) {
      const ch = text[i];
      if (inQuotes) {
        if (ch === '"') {
          if (text[i + 1] === '"') { field += '"'; i += 2; } else { inQuotes = false; afterQuote = true; i += 1; }
        } else {
          field += ch;
          i += 1;
        }
        continue;
      }
      if (afterQuote) {
        if (ch === ',') { fields.push(field); field = ''; afterQuote = false; fieldStart = true; recordStarted = true; i += 1; continue; }
        if (ch === '\r' || ch === '\n') {
          if (ch === '\r' && text[i + 1] === '\n') i += 1;
          i += 1;
          endRecord();
          continue;
        }
        throw new CsvFormatError(recordLine, '闭合引号后只能出现逗号、换行或文件结尾');
      }
      if (ch === '"') {
        if (fieldStart) { inQuotes = true; fieldStart = false; recordStarted = true; i += 1; continue; }
        throw new CsvFormatError(recordLine, '未加引号的字段中出现引号（含引号的字段必须用双引号包裹）');
      }
      if (ch === ',') { fields.push(field); field = ''; fieldStart = true; recordStarted = true; i += 1; continue; }
      if (ch === '\r' || ch === '\n') {
        if (ch === '\r' && text[i + 1] === '\n') i += 1;
        i += 1;
        endRecord();
        continue;
      }
      field += ch;
      fieldStart = false;
      recordStarted = true;
      i += 1;
    }
    if (inQuotes) throw new CsvFormatError(recordLine, '引号未闭合：字段的起始引号没有对应的结束引号');
    if (recordStarted) { fields.push(field); records.push({ line: recordLine, fields: fields }); }
    return records;
  }

  // 严格 UTF-8 解码并去掉 BOM；拒绝 UTF-16 BOM 与无效字节。
  function decodeCsvBytes(input) {
    let bytes = input;
    if (!(bytes instanceof Uint8Array)) {
      if (Array.isArray(bytes)) bytes = Uint8Array.from(bytes);
      else throw new CsvFormatError(0, 'CSV 文件内容无效');
    }
    if (bytes.length >= 2 && ((bytes[0] === 0xFF && bytes[1] === 0xFE) || (bytes[0] === 0xFE && bytes[1] === 0xFF))) {
      throw new CsvFormatError(0, '仅支持 UTF-8 编码的 CSV（检测到 UTF-16 字节序标记）');
    }
    let text;
    try {
      text = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
    } catch (e) {
      throw new CsvFormatError(0, '文件不是有效的 UTF-8 编码，无法导入');
    }
    if (text.charCodeAt(0) === 0xFEFF) text = text.slice(1);
    return text;
  }

  function buildCsvImportPlan(text, existingSummaries) {
    const records = parseCsvText(text);
    if (records.length === 0) throw new CsvFormatError(0, 'CSV 文件为空');
    const header = records[0];
    const headerFields = header.fields;
    const mapping = new Map();
    const seenNames = new Map();
    const unknownColumns = [];
    for (let idx = 0; idx < headerFields.length; idx++) {
      const raw = headerFields[idx];
      const norm = normalizeCsvHeader(raw);
      if (norm === '') {
        unknownColumns.push({ column: idx + 1, label: '（空列名）' });
        continue;
      }
      if (seenNames.has(norm)) {
        throw new CsvFormatError(1, '表头重复：第 ' + (seenNames.get(norm) + 1) + ' 列与第 ' + (idx + 1) + ' 列重复（“' + String(raw).trim() + '”）');
      }
      seenNames.set(norm, idx);
      const canonical = CSV_ALIAS_TO_FIELD.get(norm);
      if (!canonical) {
        unknownColumns.push({ column: idx + 1, label: String(raw).trim() });
        continue;
      }
      if (mapping.has(canonical)) {
        throw new CsvFormatError(1, '表头重复映射到“' + FIELD_LABELS[canonical] + '”字段：第 ' + (mapping.get(canonical) + 1) + ' 列与第 ' + (idx + 1) + ' 列（别名指向同一字段）');
      }
      mapping.set(canonical, idx);
    }
    if (!mapping.has('title')) {
      throw new CsvFormatError(1, '表头缺少标题列（可用列名：title、name、标题、名称、标题名）');
    }
    const mapped = FIELD_ORDER.filter(function (f) { return mapping.has(f); }).map(function (f) {
      const col = mapping.get(f);
      return { field: f, label: FIELD_LABELS[f], column: col + 1, header: String(headerFields[col]).trim() };
    });
    const existingByKey = new Map();
    const list = Array.isArray(existingSummaries) ? existingSummaries : [];
    for (const s of list) {
      if (!s || s.corrupt === true) continue;
      if (typeof s.id !== 'string' || typeof s.title !== 'string' || typeof s.username !== 'string') continue;
      const key = JSON.stringify([s.title, s.username]);
      const prev = existingByKey.get(key);
      if (!prev || (Number(s.updated) || 0) > (Number(prev.updated) || 0)) existingByKey.set(key, s);
    }
    const rows = [];
    let validNew = 0;
    let conflicts = 0;
    let invalid = 0;
    for (let r = 1; r < records.length; r++) {
      const rec = records[r];
      const values = { title: '', username: '', password: '', url: '', tags: '', notes: '' };
      for (const f of FIELD_ORDER) {
        if (mapping.has(f)) {
          const idx = mapping.get(f);
          values[f] = rec.fields[idx] !== undefined ? rec.fields[idx] : '';
        }
      }
      const issues = [];
      if (rec.fields.length !== headerFields.length) {
        issues.push('列数与表头不一致（本行 ' + rec.fields.length + ' 列，表头 ' + headerFields.length + ' 列）');
      } else {
        const check = validateRecordValues(values);
        for (const field of FIELD_ORDER) {
          if (check.fields[field]) issues.push(check.fields[field]);
        }
      }
      const valid = issues.length === 0;
      let conflict = null;
      if (valid) {
        const found = existingByKey.get(JSON.stringify([values.title, values.username]));
        if (found) conflict = { id: found.id, favorite: found.favorite === true, title: found.title, username: found.username };
      }
      if (!valid) invalid += 1;
      else if (conflict) conflicts += 1;
      else validNew += 1;
      rows.push({
        line: rec.line,
        values: values,
        valid: valid,
        issues: issues,
        conflict: conflict,
        passwordSummary: passwordDisplaySummary(values.password)
      });
    }
    return {
      headerCount: headerFields.length,
      mapped: mapped,
      unknownColumns: unknownColumns,
      rows: rows,
      totalRows: rows.length,
      validNew: validNew,
      conflicts: conflicts,
      invalid: invalid
    };
  }

  // 冲突策略：默认/缺省为 skip（跳过冲突行），overwrite 才覆盖更新。
  function classifyCsvPlan(plan, strategy) {
    const overwrite = strategy === 'overwrite';
    const counts = { create: 0, overwrite: 0, skip: 0, invalid: 0, plannedWrites: 0 };
    const actions = plan.rows.map(function (row) {
      if (!row.valid) {
        counts.invalid += 1;
        return { action: 'invalid', line: row.line, reason: row.issues.join('；'), title: row.values.title, username: row.values.username };
      }
      if (row.conflict) {
        if (overwrite) {
          counts.overwrite += 1;
          return { action: 'overwrite', line: row.line, recordId: row.conflict.id, favorite: row.conflict.favorite === true, title: row.values.title, username: row.values.username };
        }
        counts.skip += 1;
        return { action: 'skip', line: row.line, reason: '与已有记录同标题、同账号，按策略跳过（未覆盖）', title: row.values.title, username: row.values.username };
      }
      counts.create += 1;
      return { action: 'create', line: row.line, title: row.values.title, username: row.values.username };
    });
    counts.plannedWrites = counts.create + counts.overwrite;
    return { actions: actions, counts: counts };
  }

  function buildCsvSavePayload(row, action) {
    if (!row || !action) throw new Error('导入行无效');
    const src = row.values;
    if (action.action === 'create') {
      return { record: { title: src.title, username: src.username, password: src.password, url: src.url, tags: src.tags, notes: src.notes, favorite: false } };
    }
    if (action.action === 'overwrite') {
      return { record: { id: action.recordId, title: src.title, username: src.username, password: src.password, url: src.url, tags: src.tags, notes: src.notes, favorite: action.favorite === true } };
    }
    throw new Error('该行不需要写入');
  }

  // ======================= 错误文案 =======================
  const API_ERROR_TEXT = Object.freeze({
    invalid_argument: '请求参数无效或字段超出限制',
    not_found: '记录不存在',
    locked: '保险库已锁定，管理会话已结束',
    full: '保险库空间不足，请先备份并删除不需要的记录',
    invalid_password: '主密码不正确',
    corrupt: '记录或数据校验失败，内容可能已损坏',
    crypto: '设备加密操作失败',
    io: '设备 Flash 读写失败',
    format: '保险库结构或备份格式无效',
    management_closed: '管理会话已结束',
    not_supported: '设备不支持该操作',
    internal: '设备内部错误'
  });

  function describeApiError(code, message) {
    const map = API_ERROR_TEXT;
    const fallback = (typeof code === 'string' && map[code]) ? map[code] : '设备返回了错误，请重试';
    const text = typeof message === 'string' ? message.trim() : '';
    if (text && /[\u3400-\u9fff]/.test(text)) return text;
    return fallback;
  }

  // ======================= 页面控制器：状态 =======================
  let els = null;
  let requestCounter = 0;

  const state = {
    token: '',
    epoch: 0,
    active: false,
    endMode: null,
    bootBusy: false,
    sessionReady: false,
    session: null,
    capacity: null,
    total: null,
    summaries: [],
    listLoaded: false,
    listBusy: false,
    listError: '',
    listSeq: 0,
    searchQuery: '',
    sortMode: 'updated',
    view: 'list',
    selectedId: null,
    detail: null,
    detailLoading: false,
    detailError: '',
    detailNotice: '',
    detailNonce: 0,
    detailPopulated: null,
    edit: null,
    editToken: 0,
    editCounter: 0,
    saving: false,
    deleting: false,
    exclusive: null,
    backupOp: null,
    restoreOp: null,
    csv: null,
    csvUi: null,
    gen: { length: 20, upper: true, lower: true, digits: true, symbols: false, value: '', visible: false },
    objectUrls: new Set(),
    objectUrlTimers: new Set(),
    modalCancel: null,
    modalActions: [],
    modalReturnFocus: null
  };

  // ======================= 页面控制器：错误类型 =======================
  class SessionEndedError extends Error {
    constructor(kind) {
      super('session ended');
      this.name = 'SessionEndedError';
      this.kind = kind || 'network';
    }
  }

  class RequestCancelledError extends Error {
    constructor(reason) {
      super(reason || 'request cancelled');
      this.name = 'RequestCancelledError';
    }
  }

  class ApiCommandError extends Error {
    constructor(code, message, status) {
      super(describeApiError(code, message));
      this.name = 'ApiCommandError';
      this.code = typeof code === 'string' && code ? code : 'internal';
      this.status = status || 0;
    }
  }

  class DataFormatError extends Error {
    constructor(message) {
      super(message);
      this.name = 'DataFormatError';
    }
  }

  function isExplicitCloseError(err) {
    return err instanceof SessionEndedError && (err.kind === 'closed' || err.kind === 'locked' || err.kind === 'http403' || err.kind === 'http409');
  }

  // ======================= 页面控制器：API =======================
  // 传输/协议层异常统一转成 SessionEndedError；普通设备业务错误转成 ApiCommandError。
  async function apiCall(cmd, params, options) {
    const opts = options || {};
    if (!state.active || state.endMode) throw new SessionEndedError('closed');
    // 协议规定外层 id 原样回显，且 get/delete 的记录标识参数也叫 id。
    // 因此 get/delete 的外层 id 就是 32 位记录 ID 字符串（不是自增整数）；
    // 其余命令使用自增整数，响应必须回显同一个值。
    const hasParamId = params !== null && typeof params === 'object' && Object.prototype.hasOwnProperty.call(params, 'id');
    const reqId = hasParamId ? params.id : ++requestCounter;
    const payload = { id: reqId, cmd: cmd };
    if (params) {
      for (const key of Object.keys(params)) payload[key] = params[key];
    }
    let bodyText = JSON.stringify(payload);
    const controller = new AbortController();
    const external = opts.signal || null;
    let timedOut = false;
    let timer = null;
    const relayAbort = function () { try { controller.abort(); } catch (e) { /* 已经结束 */ } };
    if (external) {
      if (external.aborted) throw new RequestCancelledError('cancelled');
      external.addEventListener('abort', relayAbort, { once: true });
    }
    try {
      const timeoutMs = typeof opts.timeoutMs === 'number' && opts.timeoutMs > 0 ? opts.timeoutMs : 30000;
      timer = setTimeout(function () { timedOut = true; relayAbort(); }, timeoutMs);
      let response = null;
      let responseText = '';
      try {
        response = await fetch(API_URL, {
          method: 'POST',
          headers: { 'Content-Type': 'application/json', 'X-PM-Token': state.token },
          body: bodyText,
          cache: 'no-store',
          credentials: 'omit',
          redirect: 'error',
          signal: controller.signal
        });
        responseText = await response.text();
      } catch (e) {
        if (external && external.aborted) throw new RequestCancelledError('cancelled');
        if (timedOut) throw new SessionEndedError('timeout');
        throw new SessionEndedError('network');
      }
      const status = response.status;
      let parsed = null;
      let parsedOk = false;
      try {
        parsed = JSON.parse(responseText);
        parsedOk = parsed !== null && typeof parsed === 'object' && !Array.isArray(parsed);
      } catch (e) {
        parsedOk = false;
      }
      responseText = '';
      if (!response.ok) {
        if (status === 403) throw new SessionEndedError('http403');
        if (status === 409) throw new SessionEndedError('http409');
        if (parsedOk && parsed.ok === false && typeof parsed.error === 'string') {
          if (parsed.error === 'management_closed') throw new SessionEndedError('closed');
          if (parsed.error === 'locked') throw new SessionEndedError('locked');
          throw new ApiCommandError(parsed.error, typeof parsed.message === 'string' ? parsed.message : '', status);
        }
        throw new SessionEndedError('http');
      }
      if (!parsedOk) throw new SessionEndedError('protocol');
      if (typeof parsed.ok !== 'boolean' || parsed.id !== reqId) throw new SessionEndedError('protocol');
      if (parsed.ok === false) {
        if (typeof parsed.error !== 'string') throw new SessionEndedError('protocol');
        if (parsed.error === 'management_closed') throw new SessionEndedError('closed');
        if (parsed.error === 'locked') throw new SessionEndedError('locked');
        throw new ApiCommandError(parsed.error, typeof parsed.message === 'string' ? parsed.message : '', status);
      }
      if (!parsed.data || typeof parsed.data !== 'object' || Array.isArray(parsed.data)) throw new SessionEndedError('protocol');
      return parsed.data;
    } finally {
      if (timer !== null) clearTimeout(timer);
      if (external) external.removeEventListener('abort', relayAbort);
      bodyText = '';
    }
  }

  function isEpochCurrent(epoch) {
    return state.active === true && state.endMode === null && state.epoch === epoch;
  }

  // ======================= 页面控制器：DOM 工具 =======================
  function byId(id) {
    return document.getElementById(id);
  }

  function node(tag, className, text) {
    const n = document.createElement(tag);
    if (className) n.className = className;
    if (text !== undefined && text !== null) n.textContent = String(text);
    return n;
  }

  function clearNode(n) {
    while (n && n.firstChild) n.removeChild(n.firstChild);
  }

  function setMessage(n, text, tone) {
    if (!n) return;
    n.classList.remove('message-info', 'message-ok', 'message-error');
    if (text) {
      n.classList.add('message');
      n.classList.add('message-' + (tone || 'info'));
      n.textContent = String(text);
      n.hidden = false;
    } else {
      n.textContent = '';
      n.hidden = true;
    }
  }

  function clearMessage(n) {
    setMessage(n, '', 'info');
  }

  function setFieldError(n, text) {
    if (!n) return;
    n.textContent = text || '';
    n.hidden = !text;
  }

  function announce(text) {
    if (els && els.globalStatus) els.globalStatus.textContent = text || '';
  }

  function resetFileInput(input) {
    if (input) {
      try { input.value = ''; } catch (e) { /* 某些浏览器不允许清空，忽略 */ }
    }
  }

  function isInteractionBusy() {
    return !state.sessionReady || state.bootBusy || state.listBusy || state.exclusive !== null;
  }

  function makeButton(label, className) {
    const b = node('button', 'btn ' + (className || ''), label);
    b.type = 'button';
    return b;
  }

  // ======================= 页面控制器：会话信息与容量 =======================
  function consumeCapacity(source) {
    if (!source || typeof source !== 'object') return;
    if (!state.capacity) state.capacity = { used: null, total: null, free: null };
    const pairs = [['used', 'capacity_used'], ['total', 'capacity_total'], ['free', 'capacity_free']];
    for (const pair of pairs) {
      if (!Object.prototype.hasOwnProperty.call(source, pair[1])) continue;
      const value = source[pair[1]];
      if (typeof value === 'number' && Number.isFinite(value) && value >= 0) state.capacity[pair[0]] = value;
    }
  }

  function applyHello(data) {
    if (!data || typeof data !== 'object' || Array.isArray(data)) throw new SessionEndedError('protocol');
    const fw = typeof data.fw === 'string' ? data.fw.trim() : '';
    const deviceId = typeof data.device_id === 'string' ? data.device_id.trim() : '';
    let timeout = null;
    if (typeof data.lock_timeout_s === 'number' && Number.isFinite(data.lock_timeout_s) && data.lock_timeout_s > 0) timeout = data.lock_timeout_s;
    state.session = { fw: fw || null, deviceId: deviceId || null, lockTimeout: timeout };
    state.capacity = { used: null, total: null, free: null };
    consumeCapacity(data);
  }

  function renderSessionFacts() {
    const s = state.session;
    els.factFw.textContent = s && s.fw ? s.fw : '未提供';
    els.factDevice.textContent = s && s.deviceId ? s.deviceId : '未提供';
    const timeoutText = s ? formatLockTimeout(s.lockTimeout) : '未提供';
    els.factLock.textContent = timeoutText === '未提供' ? '未提供' : '空闲 ' + timeoutText + ' 后自动锁定（由设备计时）';
    els.factLockInline.textContent = timeoutText;
    els.factTotal.textContent = typeof state.total === 'number' ? state.total + ' 条' : '未提供';
    els.factCapacity.textContent = formatCapacity(state.capacity);
  }

  // ======================= 页面控制器：列表 =======================
  function normalizeListPage(data, requestedOffset, requestedLimit) {
    if (!data || typeof data !== 'object' || Array.isArray(data)) throw new SessionEndedError('protocol');
    if (!Number.isInteger(data.total) || data.total < 0) throw new SessionEndedError('protocol');
    if (!Array.isArray(data.records)) throw new SessionEndedError('protocol');
    if (data.records.length > requestedLimit) throw new SessionEndedError('protocol');
    const out = [];
    for (const item of data.records) {
      if (!item || typeof item !== 'object' || Array.isArray(item)) throw new SessionEndedError('protocol');
      if (typeof item.id !== 'string' || item.id.length === 0) throw new SessionEndedError('protocol');
      if (typeof item.title !== 'string' || typeof item.username !== 'string') throw new SessionEndedError('protocol');
      if (typeof item.favorite !== 'boolean' || typeof item.corrupt !== 'boolean') throw new SessionEndedError('protocol');
      if (typeof item.updated !== 'number' || !Number.isFinite(item.updated)) throw new SessionEndedError('protocol');
      out.push({ id: item.id, title: item.title, username: item.username, favorite: item.favorite, updated: item.updated, corrupt: item.corrupt });
    }
    return { total: data.total, records: out, offset: requestedOffset };
  }

  function sortModeLabel(mode) {
    if (mode === 'favorite') return '收藏置顶';
    if (mode === 'title') return '标题';
    return '最近更新';
  }

  async function refreshList() {
    if (!state.active || state.endMode) return { ok: false, stale: true };
    if (state.listBusy) return { ok: false, stale: true };
    const seq = ++state.listSeq;
    const epoch = state.epoch;
    state.listBusy = true;
    state.listError = '';
    renderList();
    applyBusyState();
    const collected = [];
    try {
      let offset = 0;
      let total = null;
      let pageCount = 0;
      for (;;) {
        if (!isEpochCurrent(epoch) || seq !== state.listSeq) return { ok: false, stale: true };
        const data = await apiCall('list', { offset: offset, limit: PAGE_LIMIT }, { timeoutMs: 20000 });
        if (!isEpochCurrent(epoch) || seq !== state.listSeq) return { ok: false, stale: true };
        consumeCapacity(data);
        const page = normalizeListPage(data, offset, PAGE_LIMIT);
        if (total === null) total = page.total;
        else if (page.total !== total) throw new SessionEndedError('protocol');
        if (offset + page.records.length > total) throw new SessionEndedError('protocol');
        for (const rec of page.records) collected.push(rec);
        offset += page.records.length;
        pageCount += 1;
        if (page.records.length === 0 && collected.length < total) throw new SessionEndedError('protocol');
        state.total = total;
        renderSessionFacts();
        renderList();
        if (collected.length >= total) break;
        if (pageCount > 10000) throw new SessionEndedError('protocol');
      }
      if (collected.length !== total) throw new SessionEndedError('protocol');
      const seen = new Set();
      for (const rec of collected) {
        if (seen.has(rec.id)) throw new SessionEndedError('protocol');
        seen.add(rec.id);
      }
      if (!isEpochCurrent(epoch) || seq !== state.listSeq) return { ok: false, stale: true };
      state.summaries = collected;
      state.total = total;
      state.listLoaded = true;
      state.listBusy = false;
      state.listError = '';
      renderSessionFacts();
      renderList();
      applyBusyState();
      announce('已加载全部 ' + total + ' 条记录摘要。');
      return { ok: true, total: total };
    } catch (err) {
      if (err instanceof SessionEndedError) {
        if (seq === state.listSeq) state.listBusy = false;
        throw err;
      }
      if (!isEpochCurrent(epoch) || seq !== state.listSeq) return { ok: false, stale: true };
      state.listBusy = false;
      const reason = err instanceof ApiCommandError ? err.message : '请稍后重试';
      state.listError = (state.listLoaded ? '刷新列表失败：' : '加载列表失败：') + reason + '。';
      renderList();
      applyBusyState();
      return { ok: false, error: state.listError };
    }
  }

  function renderList() {
    if (!els) return;
    const loaded = state.listLoaded;
    const busy = isInteractionBusy();
    els.listLoading.hidden = !(state.listBusy && !loaded && !state.listError);
    els.listError.hidden = !state.listError;
    els.listErrorText.textContent = state.listError || '';
    els.btnListRetry.disabled = busy;
    if (!loaded) {
      els.listEmpty.hidden = true;
      clearNode(els.recordList);
      els.listSummary.textContent = state.listBusy ? '正在加载全部记录摘要…' : (state.listError ? '列表尚未加载。' : '尚未加载列表。');
      return;
    }
    const visible = filterAndSortSummaries(state.summaries, state.searchQuery, state.sortMode);
    let summary = '共 ' + state.total + ' 条记录，已加载 ' + state.summaries.length + ' 条摘要；当前显示 ' + visible.length + ' 条。排序：' + sortModeLabel(state.sortMode) + '。';
    if (state.listBusy) summary += ' 正在刷新…';
    els.listSummary.textContent = summary;
    clearNode(els.recordList);
    if (state.summaries.length === 0) {
      els.listEmpty.hidden = false;
      els.listEmptyText.textContent = '保险库中还没有凭据。点击“新建凭据”添加第一条记录。';
      els.btnClearSearch.hidden = true;
      return;
    }
    if (visible.length === 0) {
      els.listEmpty.hidden = false;
      els.listEmptyText.textContent = '没有符合搜索条件的记录。搜索只匹配已加载摘要的标题和账号。';
      els.btnClearSearch.hidden = false;
      return;
    }
    els.listEmpty.hidden = true;
    els.btnClearSearch.hidden = true;
    for (const item of visible) {
      const li = node('li', 'record-row');
      if (item.corrupt) {
        const box = node('div', 'record-corrupt');
        const main = node('span', 'record-main');
        main.appendChild(node('span', 'record-title', '记录损坏'));
        main.appendChild(node('span', 'record-sub', '该记录无法打开或编辑；其他记录不受影响'));
        box.appendChild(main);
        box.appendChild(node('span', 'badge badge-corrupt', '损坏'));
        li.appendChild(box);
      } else {
        const btn = node('button', 'record-open');
        btn.type = 'button';
        const main = node('span', 'record-main');
        main.appendChild(node('span', 'record-title', item.title || '（无标题）'));
        main.appendChild(node('span', 'record-sub', item.username ? '账号：' + item.username : '账号：未填写'));
        btn.appendChild(main);
        if (item.favorite) {
          const badges = node('span', 'badges');
          badges.appendChild(node('span', 'badge badge-fav', '★ 收藏'));
          btn.appendChild(badges);
        }
        btn.disabled = busy;
        const recordId = item.id;
        btn.addEventListener('click', function () { openDetail(recordId); });
        li.appendChild(btn);
      }
      els.recordList.appendChild(li);
    }
  }

  // ======================= 页面控制器：通用按钮禁用状态 =======================
  function applyBusyState() {
    if (!els || !state.active) return;
    const busy = isInteractionBusy();
    els.btnNew.disabled = busy;
    els.btnRefresh.disabled = busy;
    els.btnBackup.disabled = busy;
    els.restoreFile.disabled = busy;
    els.csvFile.disabled = busy || !state.listLoaded;
    els.btnListRetry.disabled = busy;
    const backupRunning = state.exclusive === 'backup' && state.backupOp !== null;
    els.btnBackupCancel.hidden = !backupRunning;
    els.btnBackupCancel.disabled = !backupRunning || (state.backupOp !== null && state.backupOp.cancelled === true);
    const openButtons = els.recordList.querySelectorAll('button.record-open');
    for (const btn of openButtons) btn.disabled = busy;
    const detailBlocked = busy || state.detailLoading || !state.detail || state.saving;
    els.btnEdit.disabled = detailBlocked;
    els.btnDelete.disabled = detailBlocked || state.deleting;
    els.btnDetailBack.disabled = state.exclusive !== null || state.listBusy || state.saving;
    els.btnDetailPwToggle.disabled = !state.detail || state.detailLoading;
    els.btnDetailPwCopy.disabled = !state.detail || state.detailLoading || state.detail.password === '';
  }

  // ======================= 页面控制器：内存清理与会话结束 =======================
  function wipeBytes(bytes) {
    if (bytes && typeof bytes.fill === 'function') {
      try { bytes.fill(0); } catch (e) { /* 忽略 */ }
    }
  }

  function revokeAllObjectUrls() {
    if (!state) return;
    for (const timer of Array.from(state.objectUrlTimers)) clearTimeout(timer);
    state.objectUrlTimers.clear();
    for (const url of Array.from(state.objectUrls)) {
      try { URL.revokeObjectURL(url); } catch (e) { /* 忽略 */ }
      state.objectUrls.delete(url);
    }
  }

  function clearGeneratorState() {
    state.gen = { length: 20, upper: true, lower: true, digits: true, symbols: false, value: '', visible: false };
  }

  function clearEditSensitiveDom() {
    if (!els) return;
    for (const field of FIELD_ORDER) {
      const input = byId(fieldInputId(field));
      if (input) input.value = '';
      const hint = byId('edit-' + field + '-hint');
      if (hint) hint.textContent = '';
      const errorNode = byId('edit-' + field + '-error');
      if (errorNode) { errorNode.textContent = ''; errorNode.hidden = true; input.setAttribute('aria-invalid', 'false'); }
    }
    els.editFavoriteInput.checked = false;
    els.editPasswordInput.type = 'password';
    els.btnEditPwToggle.textContent = '显示';
    els.btnEditPwToggle.setAttribute('aria-pressed', 'false');
    els.editTitleInput.classList.remove('input-invalid');
    clearMessage(els.editMessage);
    els.editTitle.textContent = '';
    clearGeneratorState();
    if (els.genLength) {
      els.genLength.value = '20';
      els.genUpper.checked = true;
      els.genLower.checked = true;
      els.genDigits.checked = true;
      els.genSymbols.checked = false;
      els.genOutput.value = '';
      els.genOutput.type = 'password';
      els.btnGenToggle.textContent = '显示';
      els.btnGenToggle.setAttribute('aria-pressed', 'false');
      els.btnGenGenerate.textContent = '生成密码';
      els.genSettingsError.textContent = '';
      els.genSettingsError.hidden = true;
      clearMessage(els.genMessage);
      updateGeneratorControls();
    }
  }

  function clearDetailSensitiveDom() {
    if (!els) return;
    els.detailTitle.textContent = '';
    clearNode(els.detailBadges);
    els.detailUsername.textContent = '';
    els.detailPassword.value = '';
    els.detailPassword.type = 'password';
    els.detailPassword.setAttribute('placeholder', '');
    els.btnDetailPwToggle.textContent = '显示';
    els.btnDetailPwToggle.setAttribute('aria-pressed', 'false');
    clearMessage(els.detailPwStatus);
    els.detailUrl.textContent = '';
    els.detailTags.textContent = '';
    els.detailNotes.textContent = '';
    els.detailFavorite.textContent = '';
    els.detailCard.hidden = true;
    els.detailLoading.hidden = true;
    state.detailPopulated = null;
  }

  function resetDetailView() {
    if (!els) return;
    clearDetailSensitiveDom();
    clearMessage(els.detailMessage);
  }

  function wipeCsvState(csv) {
    if (!csv) return;
    const rows = csv.plan && Array.isArray(csv.plan.rows) ? csv.plan.rows : [];
    for (const row of rows) {
      if (row && row.values) {
        for (const field of FIELD_ORDER) row.values[field] = '';
      }
    }
    if (Array.isArray(csv.results)) {
      for (const result of csv.results) {
        if (result) { result.title = ''; result.username = ''; result.text = ''; }
      }
    }
    csv.plan = null;
    csv.results = null;
    csv.ui = null;
    csv.epoch = 0;
  }

  function scrubAllSensitiveState() {
    state.token = '';
    const meta = document.querySelector('meta[name="pm-token"]');
    if (meta) meta.setAttribute('content', '');

    const backup = state.backupOp;
    if (backup) {
      if (backup.controller) { try { backup.controller.abort(); } catch (e) { /* 忽略 */ } }
      if (backup.buffer) wipeBytes(backup.buffer);
      backup.buffer = null;
    }
    state.backupOp = null;

    const restore = state.restoreOp;
    if (restore) {
      if (restore.controller) { try { restore.controller.abort(); } catch (e) { /* 忽略 */ } }
      if (restore.buffer) wipeBytes(restore.buffer);
      restore.buffer = null;
      restore.ui = null;
    }
    state.restoreOp = null;

    const csv = state.csv;
    if (csv && csv.controller) { try { csv.controller.abort(); } catch (e) { /* 忽略 */ } }
    wipeCsvState(csv);
    state.csv = null;
    state.csvUi = null;

    revokeAllObjectUrls();

    state.summaries = [];
    state.total = null;
    state.capacity = null;
    state.session = null;
    state.sessionReady = false;
    state.listLoaded = false;
    state.listError = '';
    state.listBusy = false;
    state.listSeq += 1;
    state.searchQuery = '';
    state.sortMode = 'updated';
    state.detail = null;
    state.selectedId = null;
    state.detailLoading = false;
    state.detailError = '';
    state.detailNotice = '';
    state.detailNonce += 1;
    state.edit = null;
    state.editToken += 1;
    state.saving = false;
    state.deleting = false;
    state.exclusive = null;
    state.modalCancel = null;
    state.modalActions = [];

    if (!els) { clearGeneratorState(); return; }
    clearNode(els.recordList);
    els.searchInput.value = '';
    els.sortSelect.value = 'updated';
    els.restoreFile.value = '';
    els.csvFile.value = '';
    els.backupProgressWrap.hidden = true;
    els.backupProgress.value = 0;
    els.backupProgress.max = 100;
    els.backupProgressText.textContent = '';
    clearMessage(els.backupMessage);
    clearMessage(els.restoreMessage);
    clearMessage(els.csvMessage);
    els.listSummary.textContent = '';
    els.listLoading.hidden = true;
    els.listEmpty.hidden = true;
    els.listError.hidden = true;
    els.listErrorText.textContent = '';
    els.recordList.hidden = false;
    clearEditSensitiveDom();
    resetDetailView();
    clearDetailSensitiveDom();
    clearNode(els.modalBody);
    clearNode(els.modalActions);
    els.modalTitle.textContent = '';
    els.modalError.textContent = '';
    els.modalError.hidden = true;
    clearGeneratorState();
    els.genLength.value = '20';
    els.genUpper.checked = true;
    els.genLower.checked = true;
    els.genDigits.checked = true;
    els.genSymbols.checked = false;
    els.genOutput.value = '';
    els.genOutput.type = 'password';
    els.btnGenToggle.textContent = '显示';
    els.btnGenToggle.setAttribute('aria-pressed', 'false');
    els.btnGenGenerate.textContent = '生成密码';
    els.genSettingsError.textContent = '';
    els.genSettingsError.hidden = true;
    clearMessage(els.genMessage);
    updateGeneratorControls();
  }

  // ======================= 页面控制器：模态对话框 =======================
  function setModalError(text) {
    if (!els) return;
    els.modalError.textContent = text || '';
    els.modalError.hidden = !text;
    if (text) els.modalError.classList.add('message', 'message-error');
    else els.modalError.classList.remove('message', 'message-error');
  }

  function showModal(config) {
    const wasOpen = els.modal.open;
    if (!wasOpen) {
      const active = document.activeElement;
      state.modalReturnFocus = (active && active !== document.body && typeof active.focus === 'function') ? active : null;
    }
    els.modalTitle.textContent = config.title || '';
    clearNode(els.modalBody);
    if (typeof config.build === 'function') config.build(els.modalBody);
    clearNode(els.modalActions);
    setModalError('');
    state.modalCancel = typeof config.onCancel === 'function' ? config.onCancel : null;
    state.modalActions = [];
    let focusTarget = null;
    const actions = Array.isArray(config.actions) ? config.actions : [];
    for (const action of actions) {
      const btn = makeButton(action.label, action.className || '');
      if (action.id) btn.id = action.id;
      if (action.disabled === true) btn.disabled = true;
      btn.addEventListener('click', function (ev) {
        if (btn.disabled) return;
        if (typeof action.onClick === 'function') action.onClick(ev);
      });
      els.modalActions.appendChild(btn);
      state.modalActions.push({ action: action, button: btn });
      if (action.focus === true) focusTarget = btn;
    }
    if (!wasOpen) els.modal.showModal();
    let finalTarget = focusTarget;
    if (!finalTarget && config.focusDialog !== true) {
      finalTarget = els.modalActions.querySelector('button:not([disabled])');
    }
    if (finalTarget && typeof finalTarget.focus === 'function' && !finalTarget.disabled) {
      try { finalTarget.focus({ preventScroll: true }); } catch (e) { finalTarget.focus(); }
    } else {
      try { els.modal.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
    }
  }

  function setModalActionsDisabled(disabled) {
    for (const entry of state.modalActions) entry.button.disabled = disabled === true || entry.action.disabled === true;
  }

  function closeModal(opts) {
    const options = opts || {};
    const wasOpen = els.modal.open;
    const returnFocus = state.modalReturnFocus;
    state.modalCancel = null;
    state.modalActions = [];
    els.modalTitle.textContent = '';
    clearNode(els.modalBody);
    clearNode(els.modalActions);
    els.modalError.textContent = '';
    els.modalError.hidden = true;
    els.modalError.classList.remove('message', 'message-error');
    if (wasOpen) {
      try { els.modal.close(); } catch (e) { /* 忽略 */ }
    }
    state.modalReturnFocus = null;
    if (options.noFocus !== true && returnFocus && returnFocus.isConnected && returnFocus.disabled !== true && typeof returnFocus.focus === 'function') {
      try { returnFocus.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
    }
  }

  function onModalCancelEvent(ev) {
    ev.preventDefault();
    const handler = state.modalCancel;
    if (typeof handler === 'function') handler();
  }

  // ======================= 页面控制器：视图切换 =======================
  function showView(name) {
    state.view = name;
    if (!els) return;
    els.viewList.hidden = name !== 'list';
    els.viewDetail.hidden = name !== 'detail';
    els.viewEdit.hidden = name !== 'edit';
    try { window.scrollTo(0, 0); } catch (e) { /* 忽略 */ }
  }

  function fieldInputId(field) {
    return 'edit-' + field + '-input';
  }

  // ======================= 页面控制器：详情 =======================
  function readBackupField(data, key, fallback, type) {
    let value = data[key];
    if (value === undefined && fallback && Object.prototype.hasOwnProperty.call(fallback, key)) value = fallback[key];
    if (value === undefined) value = type === 'string' ? '' : type === 'boolean' ? false : type === 'number' ? 0 : null;
    if (type === 'string' && typeof value !== 'string') throw new SessionEndedError('protocol');
    if (type === 'boolean' && typeof value !== 'boolean') throw new SessionEndedError('protocol');
    if (type === 'number' && (typeof value !== 'number' || !Number.isFinite(value))) throw new SessionEndedError('protocol');
    return value;
  }

  function normalizeRecordFromDevice(data, fallback) {
    if (!data || typeof data !== 'object' || Array.isArray(data)) throw new SessionEndedError('protocol');
    const title = readBackupField(data, 'title', fallback, 'string');
    const username = readBackupField(data, 'username', fallback, 'string');
    const password = readBackupField(data, 'password', fallback, 'string');
    let id = data.id;
    if (id === undefined && fallback) id = fallback.id;
    if (typeof id !== 'string' || id.length === 0) throw new SessionEndedError('protocol');
    return {
      id: id,
      title: title,
      username: username,
      password: password,
      url: readBackupField(data, 'url', fallback, 'string'),
      tags: readBackupField(data, 'tags', fallback, 'string'),
      notes: readBackupField(data, 'notes', fallback, 'string'),
      favorite: readBackupField(data, 'favorite', fallback, 'boolean'),
      updated: readBackupField(data, 'updated', fallback, 'number'),
      corrupt: readBackupField(data, 'corrupt', fallback, 'boolean')
    };
  }

  function addBadge(container, text, className) {
    container.appendChild(node('span', 'badge ' + className, text));
  }

  function renderDetailBadges(record) {
    clearNode(els.detailBadges);
    if (!record) return;
    if (record.favorite) addBadge(els.detailBadges, '★ 收藏', 'badge-fav');
  }

  function renderDetailMessage() {
    if (!els) return;
    let text = '';
    let tone = 'info';
    if (state.detailError) { text = state.detailError; tone = 'error'; }
    else if (state.detailNotice) { text = state.detailNotice; tone = 'ok'; }
    setMessage(els.detailMessage, text, tone);
  }

  function renderDetail() {
    if (!els) return;
    const d = state.detail;
    els.detailLoading.hidden = !(state.detailLoading && !d);
    els.detailCard.hidden = !d;
    renderDetailMessage();
    if (!d) return;
    els.detailTitle.textContent = d.title || '（无标题）';
    renderDetailBadges(d);
    els.detailUsername.textContent = d.username || '—';
    els.detailPassword.value = d.password;
    els.detailPassword.type = 'password';
    els.detailPassword.setAttribute('placeholder', d.password ? '' : '（空密码）');
    els.btnDetailPwToggle.textContent = '显示';
    els.btnDetailPwToggle.setAttribute('aria-pressed', 'false');
    els.detailUrl.textContent = d.url || '—';
    els.detailTags.textContent = d.tags || '—';
    els.detailNotes.textContent = d.notes || '—';
    els.detailFavorite.textContent = d.favorite ? '是（收藏置顶排序会优先显示）' : '否';
    els.btnDetailPwCopy.disabled = !state.active || state.exclusive !== null || state.saving || state.detailLoading || !d.password;
    announce('已打开记录“' + d.title + '”。');
  }

  async function openDetail(id) {
    if (isInteractionBusy() || state.exclusive !== null) return;
    const epoch = state.epoch;
    const nonce = ++state.detailNonce;
    state.selectedId = id;
    state.detail = null;
    state.detailLoading = true;
    state.detailError = '';
    state.detailNotice = '';
    state.detailPopulated = null;
    clearDetailSensitiveDom();
    clearMessage(els.detailMessage);
    els.detailLoading.hidden = false;
    showView('detail');
    applyBusyState();
    try {
      const data = await apiCall('get', { id: id });
      if (!isEpochCurrent(epoch) || nonce !== state.detailNonce) return;
      const record = normalizeRecordFromDevice(data, null);
      if (record.id !== id) throw new SessionEndedError('protocol');
      state.detail = record;
      state.detailLoading = false;
      state.detailError = '';
      state.detailNotice = '';
      renderDetail();
      applyBusyState();
    } catch (err) {
      if (epoch !== state.epoch || nonce !== state.detailNonce) return;
      if (err instanceof SessionEndedError) {
        state.detailLoading = false;
        handleSessionEnd(err);
        return;
      }
      state.detailLoading = false;
      state.detail = null;
      state.detailError = '打开记录失败：' + (err instanceof ApiCommandError ? err.message : '请稍后重试') + '。';
      renderDetail();
      applyBusyState();
      announce(state.detailError);
    }
  }

  function goBackToList() {
    if (state.exclusive !== null || state.listBusy || state.saving) return;
    state.detailNonce += 1;
    state.selectedId = null;
    state.detail = null;
    state.detailLoading = false;
    state.detailError = '';
    state.detailNotice = '';
    resetDetailView();
    clearDetailSensitiveDom();
    showView('list');
    renderList();
    applyBusyState();
  }

  async function copyTextToClipboard(text) {
    const value = typeof text === 'string' ? text : '';
    if (value === '') return false;
    try {
      if (window.isSecureContext && navigator.clipboard && typeof navigator.clipboard.writeText === 'function') {
        try {
          await navigator.clipboard.writeText(value);
          return true;
        } catch (e) { /* 继续尝试降级方案 */ }
      }
    } catch (e) { /* 继续尝试降级方案 */ }
    let ta = null;
    try {
      ta = document.createElement('textarea');
      ta.className = 'clipboard-helper';
      ta.value = value;
      ta.setAttribute('readonly', '');
      ta.setAttribute('aria-hidden', 'true');
      ta.setAttribute('tabindex', '-1');
      document.body.appendChild(ta);
      try { ta.focus({ preventScroll: true }); } catch (e) { ta.focus(); }
      ta.select();
      try { ta.setSelectionRange(0, ta.value.length); } catch (e) { /* 忽略 */ }
      const ok = document.execCommand('copy');
      return ok === true;
    } catch (e) {
      return false;
    } finally {
      if (ta) {
        ta.value = '';
        if (ta.parentNode) ta.parentNode.removeChild(ta);
      }
    }
  }

  function toggleDetailPassword() {
    if (!state.detail) return;
    const input = els.detailPassword;
    const show = input.type === 'password';
    input.type = show ? 'text' : 'password';
    els.btnDetailPwToggle.textContent = show ? '隐藏' : '显示';
    els.btnDetailPwToggle.setAttribute('aria-pressed', show ? 'true' : 'false');
  }

  async function copyDetailPassword() {
    if (!state.detail) return;
    const epoch = state.epoch;
    const password = state.detail.password;
    if (password === '') {
      setMessage(els.detailPwStatus, '密码为空，没有可复制的内容。', 'info');
      return;
    }
    setMessage(els.detailPwStatus, '正在尝试复制到剪贴板…', 'info');
    const ok = await copyTextToClipboard(password);
    if (!isEpochCurrent(epoch)) return;
    setMessage(els.detailPwStatus, ok ? '已复制密码到系统剪贴板；请尽快粘贴并在完成粘贴后清空剪贴板。' : '复制失败：当前浏览器不允许自动复制，请点击“显示”后手动选择密码并复制。', ok ? 'ok' : 'error');
  }

  // ======================= 页面控制器：编辑表单 =======================
  function emptyEditValues() {
    return { title: '', username: '', password: '', url: '', tags: '', notes: '', favorite: false };
  }

  function readEditForm() {
    const values = {};
    for (const field of FIELD_ORDER) {
      const input = byId(fieldInputId(field));
      values[field] = input ? input.value : '';
    }
    values.favorite = els.editFavoriteInput.checked === true;
    return values;
  }

  function sameEditValues(a, b) {
    for (const field of FIELD_ORDER) {
      if ((a[field] || '') !== (b[field] || '')) return false;
    }
    return (a.favorite === true) === (b.favorite === true);
  }

  function editIsDirty() {
    if (!state.edit) return false;
    return !sameEditValues(readEditForm(), state.edit.original);
  }

  function formatEditHint(field) {
    const input = byId(fieldInputId(field));
    const value = input ? input.value : '';
    if (field === 'password') {
      return '当前 ' + value.length + ' / ' + LIMITS.password + ' 个字符；可打印 ASCII（0x20–0x7E），可为空，允许空格，不含换行、制表符或中文。';
    }
    const n = utf8ByteLength(value);
    if (field === 'title') return '当前 ' + n + ' / ' + LIMITS.title + ' 字节；必填，仅空白不算有效标题。';
    return '当前 ' + n + ' / ' + LIMITS[field] + ' 字节' + (value === '' ? '（可为空）。' : '。');
  }

  function validateEditFieldLive(field, force) {
    const values = readEditForm();
    const check = validateRecordValues(values);
    let error = check.fields[field] || '';
    if (field === 'title' && !force && values.title.trim() === '') error = '';
    const input = byId(fieldInputId(field));
    const errorNode = byId('edit-' + field + '-error');
    setFieldError(errorNode, error);
    if (input) {
      if (error) {
        input.setAttribute('aria-invalid', 'true');
        input.classList.add('input-invalid');
      } else {
        input.setAttribute('aria-invalid', 'false');
        input.classList.remove('input-invalid');
      }
    }
    return error;
  }

  function onEditFieldInput(field) {
    if (!state.edit) return;
    const hint = byId('edit-' + field + '-hint');
    if (hint) hint.textContent = formatEditHint(field);
    validateEditFieldLive(field, false);
    if (els.editMessage && !els.editMessage.hidden) clearMessage(els.editMessage);
  }

  function refreshAllEditHintsAndErrors(showAll) {
    for (const field of FIELD_ORDER) {
      const hint = byId('edit-' + field + '-hint');
      if (hint) hint.textContent = formatEditHint(field);
      validateEditFieldLive(field, showAll === true);
    }
  }

  function updateEditControls() {
    if (!els) return;
    const blocked = !state.active || state.endMode !== null || state.exclusive !== null || state.saving || !state.edit;
    for (const field of FIELD_ORDER) {
      const input = byId(fieldInputId(field));
      if (input) input.disabled = blocked;
    }
    els.editFavoriteInput.disabled = blocked;
    els.btnSave.disabled = blocked;
    els.btnCancelEdit.disabled = blocked;
    els.btnEditBack.disabled = blocked;
    els.btnEditPwToggle.disabled = blocked;
    els.btnSave.textContent = state.saving ? '保存中…' : '保存';
  }

  function populateEditForm() {
    const e = state.edit;
    for (const field of FIELD_ORDER) {
      const input = byId(fieldInputId(field));
      input.value = e.original[field];
      const hint = byId('edit-' + field + '-hint');
      hint.textContent = formatEditHint(field);
      const errorNode = byId('edit-' + field + '-error');
      setFieldError(errorNode, '');
      input.setAttribute('aria-invalid', 'false');
      input.classList.remove('input-invalid');
    }
    els.editFavoriteInput.checked = e.original.favorite === true;
    els.editPasswordInput.type = 'password';
    els.btnEditPwToggle.textContent = '显示';
    els.btnEditPwToggle.setAttribute('aria-pressed', 'false');
    els.editTitle.textContent = e.id === null ? '新建凭据' : '编辑凭据';
    clearMessage(els.editMessage);
    // 重置生成器，避免上一条记录的生成结果残留到新表单
    state.gen = { length: 20, upper: true, lower: true, digits: true, symbols: false, value: '', visible: false };
    if (els.genLength) {
      els.genLength.value = '20';
      els.genUpper.checked = true;
      els.genLower.checked = true;
      els.genDigits.checked = true;
      els.genSymbols.checked = false;
      els.genOutput.value = '';
      els.genOutput.type = 'password';
      els.btnGenToggle.textContent = '显示';
      els.btnGenToggle.setAttribute('aria-pressed', 'false');
      els.btnGenGenerate.textContent = '生成密码';
      els.genSettingsError.textContent = '';
      els.genSettingsError.hidden = true;
      clearMessage(els.genMessage);
    }
    updateGeneratorControls();
    updateEditControls();
  }

  function openNewEdit() {
    if (isInteractionBusy() || state.exclusive !== null || state.saving) return;
    const original = emptyEditValues();
    state.edit = { id: null, original: original, origin: 'list', token: ++state.editCounter };
    state.editToken = state.edit.token;
    state.detailNotice = '';
    populateEditForm();
    showView('edit');
    applyBusyState();
    try { els.editTitleInput.focus({ preventScroll: false }); } catch (e) { els.editTitleInput.focus(); }
    announce('已打开新建凭据表单。');
  }

  function openEditFromDetail() {
    if (isInteractionBusy() || state.exclusive !== null || state.saving || !state.detail) return;
    const d = state.detail;
    const original = { title: d.title, username: d.username, password: d.password, url: d.url, tags: d.tags, notes: d.notes, favorite: d.favorite === true };
    state.edit = { id: d.id, original: original, origin: 'detail', token: ++state.editCounter };
    state.editToken = state.edit.token;
    state.detailNotice = '';
    populateEditForm();
    showView('edit');
    applyBusyState();
    try { els.editTitleInput.focus({ preventScroll: false }); } catch (e) { els.editTitleInput.focus(); }
    announce('已打开编辑凭据表单。');
  }

  function scrubEditState() {
    state.editToken += 1;
    state.edit = null;
    clearEditSensitiveDom();
    updateEditControls();
  }

  function leaveEditNow() {
    if (!state.edit) return;
    const origin = state.edit.origin;
    const editId = state.edit.id;
    scrubEditState();
    if (origin === 'detail' && state.detail && state.detail.id === editId) {
      showView('detail');
      renderDetail();
    } else {
      showView('list');
      renderList();
    }
    applyBusyState();
  }

  function attemptLeaveEdit() {
    if (!state.edit || state.saving || state.exclusive !== null) return;
    if (!editIsDirty()) { leaveEditNow(); return; }
    showModal({
      title: '放弃未保存的修改？',
      build: function (body) {
        body.appendChild(node('p', '', '当前表单有尚未保存的修改。放弃后这些修改会立即丢失，设备上的记录不会改变。'));
        body.appendChild(node('p', 'muted', '如需保留修改，请先返回并点击“保存”。'));
      },
      actions: [
        { label: '继续编辑', className: 'btn btn-primary', focus: true, onClick: function () { closeModal(); } },
        { label: '放弃修改', className: 'btn btn-danger', onClick: function () { closeModal({ noFocus: true }); leaveEditNow(); } }
      ],
      onCancel: function () { closeModal(); }
    });
  }

  function toggleEditPassword() {
    const input = els.editPasswordInput;
    if (input.disabled) return;
    const show = input.type === 'password';
    input.type = show ? 'text' : 'password';
    els.btnEditPwToggle.textContent = show ? '隐藏' : '显示';
    els.btnEditPwToggle.setAttribute('aria-pressed', show ? 'true' : 'false');
  }

  async function saveEdit() {
    if (!state.edit || state.saving || state.exclusive !== null || state.listBusy) return;
    const epoch = state.epoch;
    const edit = state.edit;
    const token = edit.token;
    const values = readEditForm();
    const check = validateRecordValues(values);
    refreshAllEditHintsAndErrors(true);
    if (!check.valid) {
      const first = check.issues[0];
      setMessage(els.editMessage, '请先修正标出的字段问题后再保存（最终以设备校验为准）。', 'error');
      setFieldError(byId('edit-' + first.field + '-error'), first.message);
      const target = byId(fieldInputId(first.field));
      if (target) {
        try { target.focus({ preventScroll: false }); } catch (e) { target.focus(); }
      }
      announce('表单有 ' + check.issues.length + ' 项未通过校验，尚未保存。');
      return;
    }
    const payload = { title: values.title, username: values.username, password: values.password, url: values.url, tags: values.tags, notes: values.notes, favorite: values.favorite === true };
    if (edit.id !== null) payload.id = edit.id;
    state.saving = true;
    clearMessage(els.editMessage);
    updateEditControls();
    applyBusyState();
    announce('正在保存到设备…');
    let saved = null;
    try {
      const data = await apiCall('save', { record: payload }, { timeoutMs: 20000 });
      if (!isEpochCurrent(epoch) || token !== state.editToken || state.edit !== edit) return;
      saved = normalizeRecordFromDevice(data, { id: edit.id || '', title: values.title, username: values.username, password: values.password, url: values.url, tags: values.tags, notes: values.notes, favorite: values.favorite === true, updated: 0, corrupt: false });
      if (typeof data.id === 'string') {
        if (data.id.length === 0) throw new SessionEndedError('protocol');
        if (edit.id !== null && data.id !== edit.id) throw new SessionEndedError('protocol');
        saved.id = data.id;
      } else if (edit.id !== null || !saved.id) {
        throw new SessionEndedError('protocol');
      }
    } catch (err) {
      if (!isEpochCurrent(epoch) || token !== state.editToken || state.edit !== edit) return;
      if (err instanceof SessionEndedError) {
        state.saving = false;
        handleSessionEnd(err);
        return;
      }
      state.saving = false;
      updateEditControls();
      applyBusyState();
      const reason = err instanceof ApiCommandError ? err.message : '请稍后重试';
      setMessage(els.editMessage, '保存失败：' + reason + '。表单内容已保留，修正后可重试。', 'error');
      announce('保存失败，表单内容已保留。');
      return;
    }
    // 保存成功：清空表单与生成结果，用服务端返回的记录刷新详情。
    state.saving = false;
    state.editToken += 1;
    state.edit = null;
    clearEditSensitiveDom();
    state.detail = saved;
    state.selectedId = saved.id;
    state.detailLoading = false;
    state.detailError = '';
    state.detailNotice = '已保存，详情已按设备返回更新。';
    state.detailPopulated = null;
    showView('detail');
    renderDetail();
    updateEditControls();
    applyBusyState();
    let refreshed = false;
    try {
      const result = await refreshList();
      refreshed = result && result.ok === true;
    } catch (err) {
      if (err instanceof SessionEndedError) { handleSessionEnd(err); return; }
    }
    if (!isEpochCurrent(epoch)) return;
    state.detailNotice = refreshed ? '已保存，详情与列表已按设备返回更新。' : '已保存，详情已更新；但刷新列表失败，请稍后点击“刷新列表”。';
    renderDetailMessage();
    if (state.detail && saved && state.detail.id === saved.id) renderDetailBadges(state.detail);
    applyBusyState();
    try { els.btnDetailBack.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
  }

  // ======================= 页面控制器：删除 =======================
  function requestDeleteFromDetail() {
    if (!state.detail || state.saving || state.deleting || isInteractionBusy() || state.exclusive !== null) return;
    const record = state.detail;
    showModal({
      title: '删除凭据？',
      build: function (body) {
        body.appendChild(node('p', '', '即将删除记录“' + record.title + '”（账号：' + (record.username || '未填写') + '）。'));
        body.appendChild(node('p', 'modal-warning', '删除后无法恢复，且没有撤销操作。如仍需要，请先下载加密备份。'));
      },
      actions: [
        { label: '取消', className: 'btn btn-primary', id: 'btn-delete-cancel', focus: true, onClick: function () { closeModal(); } },
        { label: '确认删除', className: 'btn btn-danger', id: 'btn-confirm-delete', onClick: function () { confirmDelete(record); } }
      ],
      onCancel: function () { closeModal(); }
    });
  }

  async function confirmDelete(record) {
    if (state.deleting || !record) return;
    const epoch = state.epoch;
    state.deleting = true;
    setModalError('');
    setModalActionsDisabled(true);
    announce('正在删除记录…');
    try {
      await apiCall('delete', { id: record.id });
      if (!isEpochCurrent(epoch)) return;
      state.deleting = false;
      closeModal({ noFocus: true });
      if (!state.detail || state.detail.id !== record.id) return;
      state.detailNonce += 1;
      state.detail = null;
      state.selectedId = null;
      state.detailLoading = false;
      state.detailError = '';
      state.detailNotice = '';
      resetDetailView();
      clearDetailSensitiveDom();
      showView('list');
      renderList();
      applyBusyState();
      announce('已删除记录“' + record.title + '”。');
      await refreshList();
      try { els.btnNew.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
    } catch (err) {
      if (!isEpochCurrent(epoch)) return;
      if (err instanceof SessionEndedError) {
        state.deleting = false;
        handleSessionEnd(err);
        return;
      }
      state.deleting = false;
      setModalActionsDisabled(false);
      setModalError('删除失败：' + (err instanceof ApiCommandError ? err.message : '请稍后重试') + '。记录仍保留，可重试或取消。');
      const cancelBtn = els.modalActions.querySelector('button');
      if (cancelBtn) { try { cancelBtn.focus(); } catch (e) { /* 忽略 */ } }
    }
  }

  // ======================= 页面控制器：密码生成器 =======================
  function readGeneratorForm() {
    const rawLength = els.genLength.value;
    return {
      length: rawLength === '' ? NaN : Number(rawLength),
      upper: els.genUpper.checked === true,
      lower: els.genLower.checked === true,
      digits: els.genDigits.checked === true,
      symbols: els.genSymbols.checked === true
    };
  }

  function renderGenerator() {
    if (!els) return;
    els.genOutput.value = state.gen.value;
    els.genOutput.type = state.gen.visible ? 'text' : 'password';
    els.btnGenToggle.textContent = state.gen.visible ? '隐藏' : '显示';
    els.btnGenToggle.setAttribute('aria-pressed', state.gen.visible ? 'true' : 'false');
    els.btnGenGenerate.textContent = state.gen.value ? '重新生成' : '生成密码';
    updateGeneratorControls();
  }

  function updateGeneratorControls() {
    if (!els || !els.genOutput) return;
    const blocked = !state.active || state.endMode !== null || state.exclusive !== null || state.saving || !state.edit;
    els.genLength.disabled = blocked;
    els.genUpper.disabled = blocked;
    els.genLower.disabled = blocked;
    els.genDigits.disabled = blocked;
    els.genSymbols.disabled = blocked;
    els.btnGenGenerate.disabled = blocked;
    const hasValue = typeof state.gen.value === 'string' && state.gen.value.length > 0;
    els.btnGenToggle.disabled = blocked || !hasValue;
    els.btnGenCopy.disabled = blocked || !hasValue;
    els.btnGenFill.disabled = blocked || !hasValue;
  }

  function onGeneratorSettingsChanged() {
    if (!state.edit || state.saving) return;
    const opts = readGeneratorForm();
    state.gen.length = opts.length;
    state.gen.upper = opts.upper;
    state.gen.lower = opts.lower;
    state.gen.digits = opts.digits;
    state.gen.symbols = opts.symbols;
    const problem = validateGeneratorOptions(opts);
    setFieldError(els.genSettingsError, problem || '');
  }

  function generateAction() {
    if (!state.edit || state.saving || state.exclusive !== null) return;
    const opts = readGeneratorForm();
    const problem = validateGeneratorOptions(opts);
    if (problem) {
      setFieldError(els.genSettingsError, problem);
      clearMessage(els.genMessage);
      announce(problem);
      return;
    }
    setFieldError(els.genSettingsError, '');
    try {
      const value = generatePassword(opts);
      state.gen = { length: opts.length, upper: opts.upper, lower: opts.lower, digits: opts.digits, symbols: opts.symbols, value: value, visible: false };
      renderGenerator();
      setMessage(els.genMessage, '已在本机生成新密码（未发送网络请求，也未保存）。可点击“填入表单密码字段”，填好后仍需保存。', 'ok');
      announce('已生成新密码。');
    } catch (err) {
      setMessage(els.genMessage, '生成失败：' + (err && err.message ? err.message : '请重试') + '。', 'error');
    }
  }

  function toggleGeneratorVisibility() {
    if (!state.gen.value) return;
    state.gen.visible = !state.gen.visible;
    renderGenerator();
  }

  async function copyGeneratedPassword() {
    if (!state.gen.value) return;
    const epoch = state.epoch;
    const value = state.gen.value;
    const ok = await copyTextToClipboard(value);
    if (!isEpochCurrent(epoch)) return;
    setMessage(els.genMessage, ok ? '已复制生成结果到剪贴板；请尽快粘贴并在完成粘贴后清空剪贴板。' : '复制失败：当前浏览器不允许自动复制，请点击“显示”后手动选择并复制。', ok ? 'ok' : 'error');
  }

  function fillGeneratedIntoForm() {
    if (!state.edit || state.saving || state.exclusive !== null || !state.gen.value) return;
    els.editPasswordInput.value = state.gen.value;
    els.editPasswordInput.type = 'password';
    els.btnEditPwToggle.textContent = '显示';
    els.btnEditPwToggle.setAttribute('aria-pressed', 'false');
    onEditFieldInput('password');
    setMessage(els.genMessage, '已填入密码字段（尚未保存）。可继续修改其他字段后点击“保存”。', 'ok');
    try { els.editPasswordInput.focus({ preventScroll: false }); } catch (e) { /* 忽略 */ }
    announce('生成结果已填入密码字段，尚未保存。');
  }

  // ======================= 页面控制器：加密备份下载 =======================
  function backupChunkFailure(message) {
    setMessage(els.backupMessage, '备份失败：设备返回的数据不符合预期（' + message + '）。已清理临时数据，请重新下载备份。', 'error');
    announce('备份失败：设备返回的数据不符合预期。');
  }

  function updateBackupProgress(op) {
    if (!els) return;
    const total = op.total || 0;
    const got = op.nextOffset || 0;
    els.backupProgressWrap.hidden = false;
    els.backupProgress.max = total > 0 ? total : 1;
    els.backupProgress.value = got;
    const pct = total > 0 ? Math.floor((got / total) * 100) : 0;
    els.backupProgressText.textContent = '已从设备读取 ' + formatByteCount(got) + ' / ' + formatByteCount(total) + '（' + pct + '%）';
  }

  function cancelBackup() {
    const op = state.backupOp;
    if (!op || op.cancelled) return;
    op.cancelled = true;
    try { op.controller.abort(); } catch (e) { /* 忽略 */ }
    els.backupProgressText.textContent = (els.backupProgressText.textContent || '') + ' 正在取消…';
  }

  async function startBackup() {
    if (!state.active || state.endMode !== null || isInteractionBusy() || state.exclusive !== null) return;
    const epoch = state.epoch;
    const op = { controller: new AbortController(), buffer: null, total: 0, nextOffset: 0, cancelled: false, epoch: epoch };
    state.backupOp = op;
    state.exclusive = 'backup';
    clearMessage(els.backupMessage);
    els.backupProgressWrap.hidden = true;
    els.backupProgress.value = 0;
    els.backupProgressText.textContent = '';
    updateEditControls();
    updateGeneratorControls();
    renderList();
    applyBusyState();
    announce('正在准备下载加密备份…');
    setMessage(els.backupMessage, '正在向设备请求备份信息…', 'info');
    try {
      const begin = await apiCall('backup_begin', {}, { signal: op.controller.signal, timeoutMs: 20000 });
      if (!isEpochCurrent(epoch) || state.backupOp !== op) return;
      let total = null;
      if (Number.isInteger(begin.total) && begin.total >= 0) total = begin.total;
      else if (Number.isInteger(begin.len) && begin.len >= 0) total = begin.len;
      if (total === null || total < MIN_BACKUP_BYTES || total > MAX_BACKUP_BYTES) {
        throw new DataFormatError('备份大小无效或超出上限（' + MIN_BACKUP_BYTES + '–' + MAX_BACKUP_BYTES + ' 字节）');
      }
      op.total = total;
      op.buffer = new Uint8Array(total);
      op.nextOffset = 0;
      updateBackupProgress(op);
      setMessage(els.backupMessage, '正在从设备分块读取加密备份（每块 ' + CHUNK_SIZE + ' 字节），请勿关闭页面。', 'info');
      while (op.nextOffset < total) {
        if (op.cancelled) throw new RequestCancelledError('cancelled');
        if (!isEpochCurrent(epoch) || state.backupOp !== op) return;
        const offset = op.nextOffset;
        const len = Math.min(CHUNK_SIZE, total - offset);
        const chunk = await apiCall('backup_chunk', { offset: offset, len: len }, { signal: op.controller.signal, timeoutMs: 20000 });
        if (!isEpochCurrent(epoch) || state.backupOp !== op) return;
        if (chunk.offset !== offset) throw new DataFormatError('chunk offset 不匹配：期望 ' + offset + '，收到 ' + String(chunk.offset));
        if (chunk.len !== len) throw new DataFormatError('chunk 长度不匹配：期望 ' + len + '，收到 ' + String(chunk.len));
        if (typeof chunk.b64 !== 'string') throw new DataFormatError('chunk 缺少 Base64 数据');
        let bytes = null;
        try {
          bytes = decodeBase64Strict(chunk.b64);
        } catch (e) {
          throw new DataFormatError('chunk 不是规范的 Base64：' + (e && e.message ? e.message : ''));
        }
        if (bytes.length !== len) throw new DataFormatError('chunk 解码长度不匹配：期望 ' + len + '，解码得到 ' + bytes.length);
        op.buffer.set(bytes, offset);
        wipeBytes(bytes);
        op.nextOffset = offset + len;
        updateBackupProgress(op);
      }
      if (op.cancelled) throw new RequestCancelledError('cancelled');
      if (op.nextOffset !== total) throw new DataFormatError('备份数据未收齐');
      const blob = new Blob([op.buffer], { type: 'application/octet-stream' });
      const filename = formatBackupFilename(new Date());
      const url = URL.createObjectURL(blob);
      state.objectUrls.add(url);
      const a = document.createElement('a');
      a.href = url;
      a.download = filename;
      a.className = 'download-temp';
      a.setAttribute('rel', 'noopener');
      a.hidden = true;
      document.body.appendChild(a);
      a.click();
      if (a.parentNode) a.parentNode.removeChild(a);
      const revokeTimer = setTimeout(function () {
        try { URL.revokeObjectURL(url); } catch (e) { /* 忽略 */ }
        state.objectUrls.delete(url);
        state.objectUrlTimers.delete(revokeTimer);
      }, 30000);
      state.objectUrlTimers.add(revokeTimer);
      els.backupProgress.value = total;
      els.backupProgressText.textContent = '已从设备读取 ' + formatByteCount(total) + ' / ' + formatByteCount(total) + '（100%），已交给浏览器保存。';
      setMessage(els.backupMessage, '加密备份已生成并交给浏览器保存：' + filename + '（' + formatByteCount(total) + '）。请妥善保存该文件；它包含全部凭据的加密数据，不要随意外传。', 'ok');
      announce('加密备份已生成，浏览器开始下载 ' + filename + '。');
    } catch (err) {
      if (!isEpochCurrent(epoch) || state.backupOp !== op) return;
      if (err instanceof RequestCancelledError) {
        setMessage(els.backupMessage, '已取消下载，未生成备份文件，临时数据已清理。', 'info');
        els.backupProgressWrap.hidden = true;
        announce('已取消备份下载。');
      } else if (err instanceof SessionEndedError) {
        handleSessionEnd(err);
        return;
      } else if (err instanceof ApiCommandError) {
        setMessage(els.backupMessage, '备份失败：' + err.message + '。临时数据已清理，可稍后重试。', 'error');
        els.backupProgressWrap.hidden = true;
        announce('备份失败。');
      } else if (err instanceof DataFormatError) {
        backupChunkFailure(err.message);
        els.backupProgressWrap.hidden = true;
      } else {
        setMessage(els.backupMessage, '备份失败：页面处理出错，临时数据已清理。', 'error');
        els.backupProgressWrap.hidden = true;
      }
    } finally {
      if (state.backupOp === op) {
        wipeBytes(op.buffer);
        op.buffer = null;
        state.backupOp = null;
        state.exclusive = null;
        if (els) {
          els.btnBackupCancel.hidden = true;
          els.btnBackupCancel.disabled = false;
          updateEditControls();
          updateGeneratorControls();
          renderList();
          applyBusyState();
        }
      }
    }
  }

  // ======================= 页面控制器：从备份恢复 =======================
  function readFileAsArrayBuffer(file) {
    if (file && typeof file.arrayBuffer === 'function') return file.arrayBuffer();
    return new Promise(function (resolve, reject) {
      const reader = new FileReader();
      reader.onload = function () { resolve(reader.result); };
      reader.onerror = function () { reject(new Error('文件读取失败')); };
      reader.onabort = function () { reject(new Error('文件读取被中止')); };
      reader.readAsArrayBuffer(file);
    });
  }

  function releaseExclusive(kind) {
    if (state.exclusive === kind) state.exclusive = null;
    if (els) {
      updateEditControls();
      updateGeneratorControls();
      renderList();
      applyBusyState();
    }
  }

  function cleanupRestoreOp(op, keepMessage) {
    if (!op) return;
    wipeBytes(op.buffer);
    op.buffer = null;
    op.ui = null;
    if (op.controller) { try { op.controller.abort(); } catch (e) { /* 忽略 */ } }
    if (state.restoreOp === op) state.restoreOp = null;
    if (state.exclusive === 'restore' && state.restoreOp === null && state.restoreCommittedEnding !== true) {
      state.exclusive = null;
      if (els) {
        updateEditControls();
        updateGeneratorControls();
        renderList();
        applyBusyState();
      }
    }
  }

  async function onRestoreFileChange() {
    if (!state.active || state.endMode !== null) return;
    const input = els.restoreFile;
    const file = input.files && input.files[0] ? input.files[0] : null;
    resetFileInput(input);
    if (!file) return;
    if (state.exclusive !== null || isInteractionBusy()) return;
    clearMessage(els.restoreMessage);
    if (!/\.pmsv$/i.test(file.name)) {
      setMessage(els.restoreMessage, '请选择扩展名为 .pmsv 的备份文件。未读取或发送任何数据。', 'error');
      return;
    }
    if (file.size < MIN_BACKUP_BYTES) {
      setMessage(els.restoreMessage, '文件过小（' + formatByteCount(file.size) + '），不是有效的 .pmsv 备份文件（至少 ' + MIN_BACKUP_BYTES + ' 字节）。', 'error');
      return;
    }
    if (file.size > MAX_BACKUP_BYTES) {
      setMessage(els.restoreMessage, '文件过大（' + formatByteCount(file.size) + '），超过页面允许的 ' + formatByteCount(MAX_BACKUP_BYTES) + ' 上限。', 'error');
      return;
    }
    const epoch = state.epoch;
    const op = { controller: new AbortController(), buffer: null, total: 0, phase: 'reading', committed: false, cancelRequested: false, epoch: epoch, fileName: file.name, ui: null };
    state.restoreOp = op;
    state.exclusive = 'restore';
    updateEditControls();
    updateGeneratorControls();
    renderList();
    applyBusyState();
    setMessage(els.restoreMessage, '正在本机读取备份文件…（尚未向设备发送数据）', 'info');
    try {
      const buffer = await readFileAsArrayBuffer(file);
      if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
      const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
      if (bytes.length < MIN_BACKUP_BYTES || bytes.length > MAX_BACKUP_BYTES) throw new DataFormatError('备份文件大小无效');
      op.buffer = bytes;
      op.total = bytes.length;
      op.phase = 'confirm';
      clearMessage(els.restoreMessage);
      showRestoreConfirmModal(op);
    } catch (err) {
      if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
      clearMessage(els.restoreMessage);
      cleanupRestoreOp(op, true);
      setMessage(els.restoreMessage, '读取备份文件失败：' + (err && err.message ? err.message : '请重试') + '。未向设备发送任何数据。', 'error');
      try { els.restoreFile.focus(); } catch (e) { /* 忽略 */ }
    }
  }

  function cancelRestoreBeforeSend(op) {
    closeModal({ noFocus: true });
    if (state.restoreOp === op) cleanupRestoreOp(op, true);
    if (els) {
      setMessage(els.restoreMessage, '已取消恢复，未向设备发送任何数据；备份文件内容已从页面内存清除。', 'info');
      try { els.restoreFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
    }
  }

  function showRestoreConfirmModal(op) {
    showModal({
      title: '确认从备份恢复？此操作将替换全部凭据',
      build: function (body) {
        body.appendChild(node('p', '', '已选择备份文件：' + op.fileName + '（' + formatByteCount(op.total) + '）。'));
        body.appendChild(node('p', 'modal-warning', '警告：提交恢复后，设备上的全部现有凭据将被该备份替换，无法在网页上撤销。'));
        body.appendChild(node('p', '', '恢复提交成功后，设备会立即锁定并关闭热点。你需要回到设备，用创建该备份时的主密码解锁，并重新从菜单开启管理。'));
        body.appendChild(node('p', 'small-note', '如果确认恢复，页面会逐块把备份字节发送给设备；提交前如失败或取消，会尽力通知设备中止恢复并保留原数据。默认操作为“取消”，不会发送任何数据。'));
      },
      actions: [
        { label: '取消（默认）', className: 'btn btn-primary', id: 'btn-restore-cancel-confirm', focus: true, onClick: function () { cancelRestoreBeforeSend(op); } },
        { label: '确认替换并恢复', className: 'btn btn-danger', id: 'btn-restore-confirm', onClick: function () { confirmRestore(op); } }
      ],
      onCancel: function () { cancelRestoreBeforeSend(op); }
    });
  }

  function updateRestoreProgressModal(op, text) {
    if (op.ui && op.ui.text) op.ui.text.textContent = text;
  }

  function setRestoreProgress(op, offset) {
    if (!op.ui) return;
    const total = op.total > 0 ? op.total : 1;
    if (op.ui.progress) {
      op.ui.progress.max = total;
      op.ui.progress.value = offset;
    }
    const pct = Math.floor((offset / total) * 100);
    updateRestoreProgressModal(op, '正在发送备份数据：' + formatByteCount(offset) + ' / ' + formatByteCount(op.total) + '（' + pct + '%）。请勿关闭页面或断开连接。');
  }

  function requestCancelRestore(op) {
    if (!op || op.phase === 'commit-sent' || op.phase === 'done' || op.cancelRequested) return;
    op.cancelRequested = true;
    updateRestoreProgressModal(op, '正在取消…如设备仍可连接，将尽力通知设备中止恢复并保留原数据。');
    if (op.ui && op.ui.cancelButton) {
      op.ui.cancelButton.disabled = true;
      op.ui.cancelButton.textContent = '正在取消…';
    }
    if (op.controller) { try { op.controller.abort(); } catch (e) { /* 忽略 */ } }
  }

  async function bestEffortRestoreAbort(op) {
    if (!op || !state.active || state.endMode !== null) return false;
    try {
      await apiCall('restore_abort', {}, { timeoutMs: 6000 });
      return true;
    } catch (e) {
      return false;
    }
  }

  async function confirmRestore(op) {
    if (!op || state.restoreOp !== op || op.phase !== 'confirm' || !state.active || state.endMode !== null) return;
    const epoch = state.epoch;
    op.phase = 'starting';
    op.controller = new AbortController();
    showModal({
      title: '正在恢复备份',
      focusDialog: true,
      build: function (body) {
        body.appendChild(node('p', 'modal-warning', '恢复期间将替换设备上的全部凭据，请勿进行其他操作或关闭页面。'));
        const progress = document.createElement('progress');
        progress.max = op.total;
        progress.value = 0;
        progress.setAttribute('aria-label', '恢复上传进度');
        body.appendChild(progress);
        const text = node('p', 'muted', '正在准备发送备份数据…');
        text.setAttribute('role', 'status');
        body.appendChild(text);
        op.ui = { progress: progress, text: text, cancelButton: null };
      },
      actions: [
        { label: '取消恢复（提交前）', className: 'btn btn-quiet', id: 'btn-restore-cancel', onClick: function () { requestCancelRestore(op); } }
      ],
      onCancel: function () { requestCancelRestore(op); }
    });
    const cancelEntry = state.modalActions.find(function (entry) { return entry.action.id === 'btn-restore-cancel'; });
    if (op.ui && cancelEntry) op.ui.cancelButton = cancelEntry.button;
    try {
      op.phase = 'begin-sent';
      updateRestoreProgressModal(op, '正在向设备请求开始恢复（尚未写入数据）…');
      announce('正在开始恢复备份…');
      const begin = await apiCall('restore_begin', { total: op.total }, { signal: op.controller.signal, timeoutMs: 20000 });
      if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
      if (begin.total !== undefined && (typeof begin.total !== 'number' || begin.total !== op.total)) {
        throw new DataFormatError('设备报告的恢复长度与所选备份不一致');
      }
      op.phase = 'uploading';
      let offset = 0;
      while (offset < op.total) {
        if (op.cancelRequested) throw new RequestCancelledError('cancelled');
        if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
        const len = Math.min(CHUNK_SIZE, op.total - offset);
        const part = op.buffer.subarray(offset, offset + len);
        const b64 = encodeBase64(part);
        const chunk = await apiCall('restore_chunk', { offset: offset, len: len, b64: b64 }, { signal: op.controller.signal, timeoutMs: 20000 });
        if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
        if (chunk.received !== offset + len) {
          throw new DataFormatError('设备确认的接收位置与发送位置不一致（期望 ' + (offset + len) + '，收到 ' + String(chunk.received) + '）');
        }
        offset += len;
        setRestoreProgress(op, offset);
        announce('正在发送恢复数据：' + Math.floor((offset / op.total) * 100) + '%。');
      }
      if (op.cancelRequested) throw new RequestCancelledError('cancelled');
      if (offset !== op.total) throw new DataFormatError('备份数据未全部发送');
      // 进入提交阶段：此后不可再由页面取消；连接断开按“恢复已提交”处理。
      op.phase = 'commit-sent';
      op.committed = true;
      if (op.ui && op.ui.cancelButton) {
        op.ui.cancelButton.disabled = true;
        op.ui.cancelButton.textContent = '正在提交，无法取消';
      }
      if (state.modalActions.length > 0) {
        for (const entry of state.modalActions) entry.button.disabled = true;
      }
      updateRestoreProgressModal(op, '备份数据已全部发送，正在提交恢复。提交后设备将锁定并关闭热点，并可能断开本页连接…');
      announce('正在提交恢复，设备即将锁定。');
      const result = await apiCall('restore_commit', {}, { signal: op.controller.signal, timeoutMs: 30000 });
      if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
      if (result.restored !== true) throw new DataFormatError('设备未确认恢复已提交');
      op.phase = 'done';
      enterSessionEnded('restore-committed');
    } catch (err) {
      if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
      if (op.phase === 'commit-sent') {
        if (err instanceof SessionEndedError || err instanceof DataFormatError || err instanceof RequestCancelledError) {
          handleSessionEnd(err);
          return;
        }
        // 提交请求返回业务错误：设备未确认提交成功，尽力请求中止后如实展示。
        const aborted = await bestEffortRestoreAbort(op);
        if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
        const reason = err instanceof ApiCommandError ? err.message : (err instanceof DataFormatError ? err.message : '请稍后重试');
        closeModal({ noFocus: true });
        cleanupRestoreOp(op, true);
        setMessage(els.restoreMessage, '提交恢复失败：' + reason + '。设备未确认替换成功；' + (aborted ? '已请求设备中止恢复，原数据应保留。' : '页面未能确认设备已中止恢复，请回设备核实原数据是否仍然存在。'), 'error');
        announce('提交恢复失败，请回设备核实状态。');
        try { els.restoreFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
        return;
      }
      if (err instanceof SessionEndedError) {
        handleSessionEnd(err);
        return;
      }
      if (err instanceof RequestCancelledError) {
        const aborted = await bestEffortRestoreAbort(op);
        if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
        closeModal({ noFocus: true });
        cleanupRestoreOp(op, true);
        setMessage(els.restoreMessage, '已取消恢复，提交前未向设备写入。已尽力通知设备中止（' + (aborted ? '设备已确认中止，原数据应保留' : '未能确认设备响应；若恢复流程在设备侧仍待续，请回设备确认') + '）。临时数据已清理。', aborted ? 'info' : 'error');
        announce('已取消恢复，尚未提交。');
        try { els.restoreFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
        return;
      }
      // 提交前失败：尽力中止，说明原数据应保留。
      const aborted = await bestEffortRestoreAbort(op);
      if (!isEpochCurrent(epoch) || state.restoreOp !== op) return;
      const reason = err instanceof ApiCommandError ? err.message : (err instanceof DataFormatError ? err.message : '请稍后重试');
      closeModal({ noFocus: true });
      cleanupRestoreOp(op, true);
      setMessage(els.restoreMessage, '恢复失败：' + reason + '。提交前未写入；已尽力请求设备中止恢复（' + (aborted ? '设备已确认中止，原数据应保留' : '设备未响应中止请求，原数据应保留，但请回设备确认') + '）。临时数据已清理。', 'error');
      announce('恢复失败，尚未提交。');
      try { els.restoreFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
    }
  }

  // ======================= 页面控制器：CSV 导入 =======================
  const CSV_MAX_FILE_BYTES = 8 * 1024 * 1024;

  function formatCsvError(err) {
    if (err instanceof CsvFormatError) return (err.line > 0 ? '第 ' + err.line + ' 行：' : '') + err.message;
    return err && err.message ? err.message : '请检查文件内容';
  }

  function closeCsvOp(op, text, tone) {
    if (!op) return;
    wipeCsvState(op);
    op.work = null;
    op.controller = null;
    if (state.csv === op) {
      state.csv = null;
      state.csvUi = null;
    }
    if (state.exclusive === 'csv' && state.csv === null) {
      state.exclusive = null;
      if (els) {
        updateEditControls();
        updateGeneratorControls();
        renderList();
        applyBusyState();
      }
    }
    if (els && text !== undefined) setMessage(els.csvMessage, text, tone || 'info');
  }

  function csvStrategyFor(op) {
    return op && op.strategy === 'overwrite' ? 'overwrite' : 'skip';
  }

  function refreshCsvPreviewUi(op) {
    if (!op || !op.plan || !op.ui) return;
    const plan = op.plan;
    const strategy = csvStrategyFor(op);
    const classification = classifyCsvPlan(plan, strategy);
    const c = classification.counts;
    op.ui.summary.textContent = '共 ' + plan.totalRows + ' 行数据：有效新行 ' + plan.validNew + '，冲突行 ' + plan.conflicts + '，无效行 ' + plan.invalid + '。按当前策略将写入 ' + c.plannedWrites + ' 行（新建 ' + c.create + '，覆盖 ' + c.overwrite + '，冲突跳过 ' + c.skip + '，无效 ' + c.invalid + '）。';
    const overwrite = strategy === 'overwrite';
    for (const entry of op.ui.conflictCells) {
      entry.cell.textContent = overwrite ? '冲突：将覆盖更新已有记录（保留其 id 与 favorite）' : '冲突：将跳过（不覆盖已有记录）';
    }
    const confirmBtn = byId('btn-csv-confirm');
    if (confirmBtn) {
      confirmBtn.textContent = '确认导入（写入 ' + c.plannedWrites + ' 行）';
      confirmBtn.disabled = c.plannedWrites === 0;
    }
  }

  function buildCsvPreviewTable(body, op) {
    const plan = op.plan;
    const strategy = csvStrategyFor(op);
    const overwrite = strategy === 'overwrite';
    const wrap = node('div', 'import-scroll');
    const table = node('table', 'import-table');
    const thead = document.createElement('thead');
    const headRow = document.createElement('tr');
    for (const label of ['行号', '标题', '账号', '密码（仅状态）', '校验与冲突状态']) {
      headRow.appendChild(node('th', '', label));
    }
    thead.appendChild(headRow);
    table.appendChild(thead);
    const tbody = document.createElement('tbody');
    const conflictCells = [];
    const limit = Math.min(plan.rows.length, CSV_PREVIEW_LIMIT);
    for (let i = 0; i < limit; i++) {
      const row = plan.rows[i];
      const tr = document.createElement('tr');
      tr.appendChild(node('td', 'col-line', '第 ' + row.line + ' 行'));
      tr.appendChild(node('td', '', row.values.title || '（空）'));
      tr.appendChild(node('td', '', row.values.username ? row.values.username : '（空）'));
      tr.appendChild(node('td', 'col-pw', row.passwordSummary));
      const statusTd = document.createElement('td');
      if (!row.valid) {
        statusTd.className = 'cell-invalid';
        statusTd.textContent = '无效：' + row.issues.join('；');
      } else if (row.conflict) {
        statusTd.className = 'cell-conflict';
        statusTd.textContent = overwrite ? '冲突：将覆盖更新已有记录（保留其 id 与 favorite）' : '冲突：将跳过（不覆盖已有记录）';
        conflictCells.push({ cell: statusTd, row: row });
      } else {
        statusTd.className = 'cell-new';
        statusTd.textContent = '有效新行：将新建';
      }
      tr.appendChild(statusTd);
      tbody.appendChild(tr);
    }
    table.appendChild(tbody);
    wrap.appendChild(table);
    body.appendChild(wrap);
    if (plan.rows.length > limit) {
      body.appendChild(node('p', 'small-note', '预览仅显示前 ' + limit + ' 行；导入时会处理全部 ' + plan.rows.length + ' 行数据。'));
    }
    body.appendChild(node('p', 'small-note', '密码列只显示“为空 / 长度 n / 含非法字符”，不会显示任何密码内容；预览与结果均不回显密码。'));
    return conflictCells;
  }

  function onCsvStrategyChange(op) {
    if (!op || state.csv !== op || op.phase !== 'preview' || !op.ui) return;
    const overwriteRadio = byId('csv-strategy-overwrite');
    op.strategy = overwriteRadio && overwriteRadio.checked === true ? 'overwrite' : 'skip';
    refreshCsvPreviewUi(op);
  }

  function showCsvPreviewModal(op) {
    const plan = op.plan;
    let conflictCells = [];
    showModal({
      title: 'CSV 导入预览（尚未写入设备）',
      build: function (body) {
        body.appendChild(node('p', 'small-note', 'CSV 仅在浏览器本机解析，尚未向设备保存。请先核对字段映射、冲突行与无效行，再选择冲突策略。'));
        const summary = node('p', 'csv-preview-summary');
        summary.id = 'csv-preview-summary';
        summary.setAttribute('aria-live', 'polite');
        body.appendChild(summary);
        op.ui = { summary: summary, conflictCells: [] };

        body.appendChild(node('h3', '', '字段映射'));
        const mappingList = node('ul', 'mapping-list');
        for (const m of plan.mapped) {
          mappingList.appendChild(node('li', '', '第 ' + m.column + ' 列“' + m.header + '” → ' + m.label));
        }
        body.appendChild(mappingList);
        if (plan.unknownColumns.length > 0) {
          const ignored = plan.unknownColumns.map(function (u) { return '第 ' + u.column + ' 列“' + u.label + '”'; }).join('、');
          body.appendChild(node('p', 'ignore-list', '未识别的列已忽略：' + ignored + '。'));
        }

        const fieldset = document.createElement('fieldset');
        fieldset.className = 'policy-box';
        fieldset.appendChild(node('legend', '', '冲突行处理策略（请显式选择；默认不覆盖）'));
        const options = [
          { value: 'skip', id: 'csv-strategy-skip', title: '跳过冲突行（默认，推荐）', desc: '与已有摘要同标题、同账号的行不写入，保留设备上的原有记录。', checked: csvStrategyFor(op) === 'skip' },
          { value: 'overwrite', id: 'csv-strategy-overwrite', title: '覆盖更新已有记录（保留其 id 与 favorite）', desc: '用 CSV 中该行的全部字段覆盖同标题、同账号的已有记录；保留原记录 id 与收藏标记。', checked: csvStrategyFor(op) === 'overwrite' }
        ];
        for (const opt of options) {
          const label = document.createElement('label');
          label.className = 'policy-option';
          const radio = document.createElement('input');
          radio.type = 'radio';
          radio.name = 'csv-strategy';
          radio.value = opt.value;
          radio.id = opt.id;
          radio.checked = opt.checked;
          radio.addEventListener('change', function () { if (radio.checked) onCsvStrategyChange(op); });
          const textWrap = node('span', 'policy-text');
          textWrap.appendChild(node('strong', '', opt.title));
          textWrap.appendChild(node('span', 'policy-desc', opt.desc));
          label.appendChild(radio);
          label.appendChild(textWrap);
          fieldset.appendChild(label);
        }
        body.appendChild(fieldset);

        if (plan.totalRows === 0) {
          body.appendChild(node('p', 'state-box', 'CSV 只有表头，没有数据行，没有可导入的内容。'));
        } else {
          conflictCells = buildCsvPreviewTable(body, op);
        }
        op.ui.conflictCells = conflictCells;
      },
      actions: [
        { label: '取消，不导入', className: 'btn btn-primary', id: 'btn-csv-cancel', focus: true, onClick: function () { cancelCsvPreview(op); } },
        { label: '确认导入', className: 'btn btn-danger', id: 'btn-csv-confirm', disabled: true, onClick: function () { invoke(confirmCsvImport(op)); } }
      ],
      onCancel: function () { cancelCsvPreview(op); }
    });
    refreshCsvPreviewUi(op);
  }

  function cancelCsvPreview(op) {
    if (!op || state.csv !== op || op.phase !== 'preview') return;
    closeModal({ noFocus: true });
    closeCsvOp(op, '已取消导入，未向设备写入任何内容，解析数据已从页面内存清除。', 'info');
    announce('已取消 CSV 导入。');
    try { els.csvFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
  }

  async function onCsvFileChange() {
    if (!state.active || state.endMode !== null) return;
    const input = els.csvFile;
    const file = input.files && input.files[0] ? input.files[0] : null;
    resetFileInput(input);
    if (!file) return;
    if (state.exclusive !== null || isInteractionBusy() || !state.listLoaded) return;
    clearMessage(els.csvMessage);
    if (file.size > CSV_MAX_FILE_BYTES) {
      setMessage(els.csvMessage, 'CSV 文件过大（' + formatByteCount(file.size) + '），超过页面允许的 ' + formatByteCount(CSV_MAX_FILE_BYTES) + ' 上限，未读取也未发送任何数据。', 'error');
      return;
    }
    if (file.size === 0) {
      setMessage(els.csvMessage, 'CSV 文件为空，未读取也未发送任何数据。', 'error');
      return;
    }
    const epoch = state.epoch;
    const op = { epoch: epoch, controller: new AbortController(), phase: 'reading', plan: null, strategy: 'skip', results: null, work: null, ui: null };
    state.csv = op;
    state.exclusive = 'csv';
    updateEditControls();
    updateGeneratorControls();
    renderList();
    applyBusyState();
    setMessage(els.csvMessage, '正在本机读取并解析 CSV…（尚未向设备写入任何数据）', 'info');
    announce('正在本机解析 CSV。');
    try {
      const buffer = await readFileAsArrayBuffer(file);
      if (!isEpochCurrent(epoch) || state.csv !== op) return;
      const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
      let text = null;
      try {
        text = decodeCsvBytes(bytes);
      } finally {
        wipeBytes(bytes);
      }
      if (!isEpochCurrent(epoch) || state.csv !== op) return;
      let plan = null;
      try {
        plan = buildCsvImportPlan(text, state.summaries);
      } finally {
        text = '';
      }
      if (!isEpochCurrent(epoch) || state.csv !== op) return;
      op.plan = plan;
      op.phase = 'preview';
      op.strategy = 'skip';
      clearMessage(els.csvMessage);
      showCsvPreviewModal(op);
    } catch (err) {
      if (!isEpochCurrent(epoch) || state.csv !== op) return;
      closeCsvOp(op, 'CSV 解析失败：' + formatCsvError(err) + '。未向设备写入任何内容。', 'error');
      announce('CSV 解析失败。');
      try { els.csvFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
    }
  }

  function setCsvProgress(op, text) {
    if (!op || !op.ui) return;
    if (op.ui.text) op.ui.text.textContent = text;
    if (op.ui.progress) {
      op.ui.progress.max = op.writesTotal > 0 ? op.writesTotal : 1;
      op.ui.progress.value = op.processedWrites;
    }
  }

  function stopCsvImport(op) {
    if (!op || state.csv !== op || op.phase !== 'running' || op.stopRequested) return;
    op.stopRequested = true;
    if (op.ui && op.ui.stopButton) {
      op.ui.stopButton.disabled = true;
      op.ui.stopButton.textContent = '正在停止…';
    }
    if (op.ui && op.ui.text) op.ui.text.textContent = (op.ui.text.textContent || '') + ' 正在停止：当前行保存完成后将停止，剩余行不写入。';
  }

  async function confirmCsvImport(op) {
    if (!op || state.csv !== op || op.phase !== 'preview' || !op.plan || !state.active || state.endMode !== null) return;
    const epoch = state.epoch;
    const plan = op.plan;
    const strategy = csvStrategyFor(op);
    const classification = classifyCsvPlan(plan, strategy);
    const work = [];
    for (let i = 0; i < plan.rows.length; i++) {
      work.push({ row: plan.rows[i], action: classification.actions[i], outcome: null });
    }
    op.work = work;
    op.strategy = strategy;
    op.phase = 'running';
    op.stopRequested = false;
    op.processedWrites = 0;
    op.writesTotal = classification.counts.plannedWrites;
    op.controller = new AbortController();
    op.counts = { created: 0, overwritten: 0, failed: 0, skipped: 0, invalid: 0, notProcessed: 0 };
    showModal({
      title: '正在导入 CSV',
      focusDialog: true,
      build: function (body) {
        body.appendChild(node('p', '', '将按“' + (strategy === 'overwrite' ? '覆盖更新已有记录（保留其 id 与 favorite）' : '跳过冲突行（默认，不覆盖）') + '”策略逐条保存，共需写入 ' + op.writesTotal + ' 行。某行失败不会阻止后续行，除非你停止导入。'));
        const progress = document.createElement('progress');
        progress.max = op.writesTotal > 0 ? op.writesTotal : 1;
        progress.value = 0;
        progress.setAttribute('aria-label', 'CSV 导入进度');
        body.appendChild(progress);
        const text = node('p', 'muted', '准备写入…');
        text.setAttribute('role', 'status');
        text.setAttribute('aria-live', 'polite');
        body.appendChild(text);
        body.appendChild(node('p', 'small-note', '导入期间请勿关闭页面。点击“停止导入”或按 Esc 时，会在当前行保存完成后停止；未处理的行不会写入。'));
        op.ui = { progress: progress, text: text, stopButton: null };
      },
      actions: [
        { label: '停止导入', className: 'btn btn-quiet', id: 'btn-csv-stop', onClick: function () { stopCsvImport(op); } }
      ],
      onCancel: function () { stopCsvImport(op); }
    });
    const stopEntry = state.modalActions.find(function (entry) { return entry.action.id === 'btn-csv-stop'; });
    if (op.ui && stopEntry) op.ui.stopButton = stopEntry.button;
    try {
      for (let i = 0; i < work.length; i++) {
        if (op.stopRequested) break;
        const item = work[i];
        const act = item.action;
        if (act.action !== 'create' && act.action !== 'overwrite') continue;
        if (!isEpochCurrent(epoch) || state.csv !== op) return;
        setCsvProgress(op, '正在保存第 ' + item.row.line + ' 行（' + (act.action === 'create' ? '新建' : '覆盖更新') + '）：已处理 ' + op.processedWrites + ' / ' + op.writesTotal + ' 行可写入行，成功 ' + (op.counts.created + op.counts.overwritten) + '，失败 ' + op.counts.failed + '。');
        let outcome = null;
        try {
          // buildCsvSavePayload 已返回完整的请求参数对象 { record: {...} }。
          const payload = buildCsvSavePayload(item.row, act);
          const data = await apiCall('save', payload, { timeoutMs: 20000 });
          if (!isEpochCurrent(epoch) || state.csv !== op) return;
          if (!data || typeof data !== 'object' || Array.isArray(data) || typeof data.id !== 'string' || data.id.length === 0) {
            throw new SessionEndedError('protocol');
          }
          if (act.action === 'overwrite' && data.id !== act.recordId) {
            throw new SessionEndedError('protocol');
          }
          outcome = { status: act.action === 'create' ? 'created' : 'overwritten' };
          if (act.action === 'create') op.counts.created += 1;
          else op.counts.overwritten += 1;
        } catch (err) {
          if (!isEpochCurrent(epoch) || state.csv !== op) return;
          if (err instanceof SessionEndedError) {
            handleSessionEnd(err);
            return;
          }
          const reason = err instanceof ApiCommandError ? err.message : (err && err.message ? err.message : '请稍后重试');
          outcome = { status: 'failed', reason: reason };
          op.counts.failed += 1;
        }
        item.outcome = outcome;
        op.processedWrites += 1;
        if (op.ui && op.ui.progress) {
          op.ui.progress.max = op.writesTotal > 0 ? op.writesTotal : 1;
          op.ui.progress.value = op.processedWrites;
        }
        setCsvProgress(op, '已处理 ' + op.processedWrites + ' / ' + op.writesTotal + ' 行可写入行：成功 ' + (op.counts.created + op.counts.overwritten) + '，失败 ' + op.counts.failed + '。' + (op.stopRequested ? ' 收到停止请求，将在当前行完成后停止。' : ''));
      }
      if (!isEpochCurrent(epoch) || state.csv !== op) return;

      // 汇总逐行结果（只保留展示所需的非敏感文本，绝不包含密码）。
      const display = [];
      for (const item of work) {
        const row = item.row;
        const act = item.action;
        const base = { line: row.line, title: row.values.title, username: row.values.username };
        if (act.action === 'invalid') {
          op.counts.invalid += 1;
          display.push({ line: base.line, title: base.title, username: base.username, status: 'invalid', text: '无效行，未写入：' + act.reason });
        } else if (act.action === 'skip') {
          op.counts.skipped += 1;
          display.push({ line: base.line, title: base.title, username: base.username, status: 'skipped', text: '冲突行，按策略跳过（未覆盖已有记录）' });
        } else if (!item.outcome) {
          op.counts.notProcessed += 1;
          display.push({ line: base.line, title: base.title, username: base.username, status: 'not-processed', text: '未处理（导入已停止，未写入）' });
        } else if (item.outcome.status === 'failed') {
          display.push({ line: base.line, title: base.title, username: base.username, status: 'failed', text: '保存失败，未写入该行：' + item.outcome.reason });
        } else if (item.outcome.status === 'created') {
          display.push({ line: base.line, title: base.title, username: base.username, status: 'created', text: '新建成功' });
        } else {
          display.push({ line: base.line, title: base.title, username: base.username, status: 'overwritten', text: '覆盖更新成功（保留原 id 与 favorite）' });
        }
      }
      const stopped = op.stopRequested === true;

      op.phase = 'refreshing';
      if (op.ui && op.ui.cancelButton) op.ui.cancelButton.disabled = true;
      if (op.ui && op.ui.stopButton) { op.ui.stopButton.disabled = true; op.ui.stopButton.textContent = '正在刷新列表…'; }
      if (op.ui && op.ui.progress) { op.ui.progress.max = 1; op.ui.progress.value = 1; }
      setCsvProgress(op, '导入循环结束，正在刷新列表与容量…');
      let refreshOk = false;
      try {
        const result = await refreshList();
        refreshOk = result && result.ok === true;
      } catch (err) {
        if (!isEpochCurrent(epoch) || state.csv !== op) return;
        if (err instanceof SessionEndedError) {
          handleSessionEnd(err);
          return;
        }
        refreshOk = false;
      }
      if (!isEpochCurrent(epoch) || state.csv !== op) return;
      op.phase = 'results';
      showCsvResultsModal(op, display, stopped, refreshOk);
    } catch (err) {
      if (!isEpochCurrent(epoch) || state.csv !== op) return;
      if (err instanceof SessionEndedError) {
        handleSessionEnd(err);
        return;
      }
      closeModal({ noFocus: true });
      closeCsvOp(op, 'CSV 导入异常中止：' + (err && err.message ? err.message : '请重试') + '。已经保存的行不会回滚，请查看列表确认实际结果。', 'error');
      announce('CSV 导入异常中止。');
    }
  }

  function showCsvResultsModal(op, display, stopped, refreshOk) {
    const c = op.counts;
    const parts = [];
    parts.push('新建成功 ' + c.created + ' 行');
    parts.push('覆盖更新成功 ' + c.overwritten + ' 行');
    parts.push('保存失败 ' + c.failed + ' 行');
    parts.push('冲突跳过 ' + c.skipped + ' 行');
    parts.push('无效未写入 ' + c.invalid + ' 行');
    if (c.notProcessed > 0) parts.push('停止后未处理 ' + c.notProcessed + ' 行');
    const summaryText = 'CSV 导入结束：' + parts.join('，') + '。' + (refreshOk ? '列表与容量已刷新。' : '列表与容量刷新失败，请关闭本窗口后点击“刷新列表”重试。');
    const onDone = function () {
      closeModal({ noFocus: true });
      if (state.csv === op) {
        closeCsvOp(op, summaryText, c.failed > 0 || !refreshOk ? 'error' : 'ok');
        try { els.csvFile.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
        announce(summaryText);
      }
    };
    showModal({
      title: 'CSV 导入结果',
      build: function (body) {
        const summary = node('p', '', summaryText);
        summary.setAttribute('role', 'status');
        body.appendChild(summary);
        if (stopped) body.appendChild(node('p', 'small-note', '已按请求停止导入：当前行保存完成后停止，剩余可写入行未处理、未写入。'));
        if (!refreshOk) body.appendChild(node('p', 'modal-warning', '列表与容量刷新失败：请关闭本窗口后点击“刷新列表”重试，以确认设备上的实际记录。'));
        body.appendChild(node('p', 'small-note', '以下为逐行结果（不包含密码明文；密码列从未在预览或结果中显示）：'));
        const list = node('ul', 'result-list');
        const limit = Math.min(display.length, CSV_RESULT_LIMIT);
        for (let i = 0; i < limit; i++) {
          const entry = display[i];
          let cls = 'result-stopped';
          if (entry.status === 'created' || entry.status === 'overwritten') cls = 'result-ok';
          else if (entry.status === 'failed') cls = 'result-fail';
          else if (entry.status === 'skipped') cls = 'result-skip';
          else if (entry.status === 'invalid') cls = 'result-invalid';
          const label = '第 ' + entry.line + ' 行（标题：' + (entry.title || '（空）') + '；账号：' + (entry.username || '（空）') + '）：';
          list.appendChild(node('li', cls, label + entry.text));
        }
        if (display.length === 0) {
          list.appendChild(node('li', 'result-skip', '没有数据行。'));
        }
        body.appendChild(list);
        if (display.length > limit) {
          body.appendChild(node('p', 'small-note', '结果列表仅显示前 ' + limit + ' 行；完整统计见上方。'));
        }
      },
      actions: [
        { label: '关闭', className: 'btn btn-primary', id: 'btn-csv-results-close', focus: true, onClick: onDone }
      ],
      onCancel: onDone
    });
  }

  // ======================= 页面控制器：会话结束 =======================
  function enterSessionEnded(mode) {
    if (!els || state.endMode !== null) return;
    const committed = mode === 'restore-committed';
    state.active = false;
    state.bootBusy = false;
    state.endMode = committed ? 'restore-committed' : 'ended';
    state.epoch += 1;
    try { closeModal({ noFocus: true }); } catch (e) { /* 忽略 */ }
    scrubAllSensitiveState();
    els.bootScreen.hidden = true;
    els.appShell.hidden = true;
    els.sessionEnded.hidden = false;
    els.sessionEndedText.textContent = committed ? RESTORE_COMMITTED_TEXT : ENDED_TEXT;
    try { els.sessionEndedText.focus({ preventScroll: true }); } catch (e) { /* 忽略 */ }
  }

  function handleSessionEnd(err) {
    if (state.endMode !== null) return;
    const ro = state.restoreOp;
    const committed = !!(ro && (ro.phase === 'commit-sent' || ro.phase === 'done' || ro.committed === true));
    const explicitClose = err instanceof SessionEndedError && (err.kind === 'http403' || err.kind === 'http409' || err.kind === 'closed' || err.kind === 'locked');
    enterSessionEnded(committed && !explicitClose ? 'restore-committed' : 'ended');
  }

  // ======================= 页面控制器：元素与事件 =======================
  function collectEls() {
    return {
      bootScreen: byId('boot-screen'),
      bootText: byId('boot-text'),
      appShell: byId('app-shell'),
      globalStatus: byId('global-status'),
      factFw: byId('fact-fw'),
      factDevice: byId('fact-device'),
      factLock: byId('fact-lock'),
      factLockInline: byId('fact-lock-inline'),
      factTotal: byId('fact-total'),
      factCapacity: byId('fact-capacity'),
      viewList: byId('view-list'),
      viewDetail: byId('view-detail'),
      viewEdit: byId('view-edit'),
      listSummary: byId('list-summary'),
      listLoading: byId('list-loading'),
      listError: byId('list-error'),
      listErrorText: byId('list-error-text'),
      btnListRetry: byId('btn-list-retry'),
      listEmpty: byId('list-empty'),
      listEmptyText: byId('list-empty-text'),
      btnClearSearch: byId('btn-clear-search'),
      recordList: byId('record-list'),
      btnNew: byId('btn-new'),
      searchInput: byId('search-input'),
      sortSelect: byId('sort-select'),
      btnRefresh: byId('btn-refresh'),
      btnBackup: byId('btn-backup'),
      btnBackupCancel: byId('btn-backup-cancel'),
      backupProgressWrap: byId('backup-progress-wrap'),
      backupProgress: byId('backup-progress'),
      backupProgressText: byId('backup-progress-text'),
      backupMessage: byId('backup-message'),
      restoreFile: byId('restore-file'),
      restoreMessage: byId('restore-message'),
      csvFile: byId('csv-file'),
      csvMessage: byId('csv-message'),
      btnDetailBack: byId('btn-detail-back'),
      detailLoading: byId('detail-loading'),
      detailMessage: byId('detail-message'),
      detailCard: byId('detail-card'),
      detailTitle: byId('detail-title'),
      detailBadges: byId('detail-badges'),
      detailUsername: byId('detail-username'),
      detailPassword: byId('detail-password'),
      btnDetailPwToggle: byId('btn-detail-pw-toggle'),
      btnDetailPwCopy: byId('btn-detail-pw-copy'),
      detailPwStatus: byId('detail-pw-status'),
      detailUrl: byId('detail-url'),
      detailTags: byId('detail-tags'),
      detailNotes: byId('detail-notes'),
      detailFavorite: byId('detail-favorite'),
      btnEdit: byId('btn-edit'),
      btnDelete: byId('btn-delete'),
      btnEditBack: byId('btn-edit-back'),
      editTitle: byId('edit-title'),
      editMessage: byId('edit-message'),
      editTitleInput: byId('edit-title-input'),
      editUsernameInput: byId('edit-username-input'),
      editPasswordInput: byId('edit-password-input'),
      editUrlInput: byId('edit-url-input'),
      editTagsInput: byId('edit-tags-input'),
      editNotesInput: byId('edit-notes-input'),
      editFavoriteInput: byId('edit-favorite-input'),
      btnEditPwToggle: byId('btn-edit-pw-toggle'),
      btnSave: byId('btn-save'),
      btnCancelEdit: byId('btn-cancel-edit'),
      genLength: byId('gen-length'),
      genUpper: byId('gen-upper'),
      genLower: byId('gen-lower'),
      genDigits: byId('gen-digits'),
      genSymbols: byId('gen-symbols'),
      genSettingsError: byId('gen-settings-error'),
      genOutput: byId('gen-output'),
      btnGenToggle: byId('btn-gen-toggle'),
      btnGenCopy: byId('btn-gen-copy'),
      btnGenGenerate: byId('btn-gen-generate'),
      btnGenFill: byId('btn-gen-fill'),
      genMessage: byId('gen-message'),
      sessionEnded: byId('session-ended'),
      sessionEndedText: byId('session-ended-text'),
      modal: byId('modal'),
      modalTitle: byId('modal-title'),
      modalBody: byId('modal-body'),
      modalError: byId('modal-error'),
      modalActions: byId('modal-actions')
    };
  }

  function invoke(promise) {
    if (promise && typeof promise.catch === 'function') {
      promise.catch(function (err) {
        if (err instanceof SessionEndedError) handleSessionEnd(err);
      });
    }
  }

  async function refreshListFromButton() {
    if (isInteractionBusy() || state.exclusive !== null) return;
    try {
      await refreshList();
    } catch (err) {
      if (err instanceof SessionEndedError) handleSessionEnd(err);
    }
  }

  function attachEvents() {
    els.btnNew.addEventListener('click', openNewEdit);
    els.btnRefresh.addEventListener('click', function () { invoke(refreshListFromButton()); });
    els.btnListRetry.addEventListener('click', function () { invoke(refreshListFromButton()); });
    els.searchInput.addEventListener('input', function () {
      state.searchQuery = els.searchInput.value;
      renderList();
      applyBusyState();
    });
    els.sortSelect.addEventListener('change', function () {
      const value = els.sortSelect.value;
      state.sortMode = value === 'favorite' || value === 'title' ? value : 'updated';
      renderList();
      applyBusyState();
    });
    els.btnClearSearch.addEventListener('click', function () {
      state.searchQuery = '';
      els.searchInput.value = '';
      renderList();
      applyBusyState();
      try { els.searchInput.focus(); } catch (e) { /* 忽略 */ }
    });

    els.btnBackup.addEventListener('click', function () { invoke(startBackup()); });
    els.btnBackupCancel.addEventListener('click', cancelBackup);
    els.restoreFile.addEventListener('change', function () { invoke(onRestoreFileChange()); });
    els.csvFile.addEventListener('change', function () { invoke(onCsvFileChange()); });

    els.btnDetailBack.addEventListener('click', goBackToList);
    els.btnDetailPwToggle.addEventListener('click', toggleDetailPassword);
    els.btnDetailPwCopy.addEventListener('click', function () { invoke(copyDetailPassword()); });
    els.btnEdit.addEventListener('click', openEditFromDetail);
    els.btnDelete.addEventListener('click', requestDeleteFromDetail);

    els.btnEditBack.addEventListener('click', attemptLeaveEdit);
    els.btnCancelEdit.addEventListener('click', attemptLeaveEdit);
    els.btnEditPwToggle.addEventListener('click', toggleEditPassword);
    els.btnSave.addEventListener('click', function () { invoke(saveEdit()); });
    for (const field of FIELD_ORDER) {
      const input = byId(fieldInputId(field));
      if (!input) continue;
      input.addEventListener('input', function () { onEditFieldInput(field); });
      input.addEventListener('blur', function () { validateEditFieldLive(field, true); });
    }
    els.editFavoriteInput.addEventListener('change', function () {
      if (els.editMessage && !els.editMessage.hidden) clearMessage(els.editMessage);
    });

    const genInputs = [els.genLength, els.genUpper, els.genLower, els.genDigits, els.genSymbols];
    for (const input of genInputs) {
      input.addEventListener('input', onGeneratorSettingsChanged);
      input.addEventListener('change', onGeneratorSettingsChanged);
    }
    els.btnGenGenerate.addEventListener('click', generateAction);
    els.btnGenToggle.addEventListener('click', toggleGeneratorVisibility);
    els.btnGenCopy.addEventListener('click', function () { invoke(copyGeneratedPassword()); });
    els.btnGenFill.addEventListener('click', fillGeneratedIntoForm);

    els.modal.addEventListener('cancel', onModalCancelEvent);
    els.modal.addEventListener('click', function (ev) {
      if (ev.target === els.modal && typeof state.modalCancel === 'function') state.modalCancel();
    });
  }

  // ======================= 页面控制器：启动 =======================
  function bootFailureText(reason) {
    return '无法开始管理会话：' + reason + '。请回到设备重新解锁并从菜单开启管理。';
  }

  async function boot() {
    try {
      els = collectEls();
      attachEvents();
      const meta = document.querySelector('meta[name="pm-token"]');
      const token = meta ? String(meta.getAttribute('content') || '').trim() : '';
      if (token === '' || !/^[0-9a-fA-F]{32}$/.test(token)) {
        els.bootText.textContent = '管理会话令牌无效或缺失：请回到设备重新解锁并从菜单开启管理。';
        return;
      }
      state.token = token;
      state.active = true;
      state.epoch = 1;
      state.bootBusy = true;
      els.bootText.textContent = '正在校验板端管理会话…';
      let hello = null;
      try {
        hello = await apiCall('hello', {}, { timeoutMs: 15000 });
      } catch (err) {
        if (!state.active) return;
        if (err instanceof SessionEndedError) {
          enterSessionEnded('ended');
          return;
        }
        const reason = err instanceof ApiCommandError ? err.message : '请稍后重试';
        state.active = false;
        state.bootBusy = false;
        state.token = '';
        els.bootText.textContent = bootFailureText(reason);
        return;
      }
      if (!state.active) return;
      applyHello(hello);
      state.bootBusy = false;
      state.sessionReady = true;
      els.bootScreen.hidden = true;
      els.sessionEnded.hidden = true;
      els.appShell.hidden = false;
      renderSessionFacts();
      showView('list');
      renderList();
      updateEditControls();
      updateGeneratorControls();
      applyBusyState();
      announce('已进入板端管理会话，正在加载列表。');
      try {
        await refreshList();
      } catch (err) {
        if (err instanceof SessionEndedError) {
          handleSessionEnd(err);
          return;
        }
      }
    } catch (err) {
      if (els) {
        els.bootScreen.hidden = false;
        els.appShell.hidden = true;
        els.bootText.textContent = '无法打开网页管理：页面初始化失败，请刷新页面重试；如仍失败请回设备重新解锁并从菜单开启管理。';
      }
    }
  }

  function startApp() {
    invoke(boot());
  }

  // __APP_RUNTIME__

  // ======================= Node 测试 / 浏览器调试导出 =======================
  const Pure = Object.freeze({
    LIMITS: LIMITS,
    FIELD_ORDER: FIELD_ORDER,
    FIELD_LABELS: FIELD_LABELS,
    CHUNK_SIZE: CHUNK_SIZE,
    ENDED_TEXT: ENDED_TEXT,
    RESTORE_COMMITTED_TEXT: RESTORE_COMMITTED_TEXT,
    GEN_CLASSES: GEN_CLASSES,
    GEN_DEFAULTS: GEN_DEFAULTS,
    CSV_ALIASES: CSV_ALIASES,
    utf8ByteLength: utf8ByteLength,
    validateRecordValues: validateRecordValues,
    passwordDisplaySummary: passwordDisplaySummary,
    formatBytes: formatBytes,
    formatCapacity: formatCapacity,
    formatLockTimeout: formatLockTimeout,
    formatBackupFilename: formatBackupFilename,
    formatByteCount: formatByteCount,
    filterAndSortSummaries: filterAndSortSummaries,
    encodeBase64: encodeBase64,
    decodeBase64Strict: decodeBase64Strict,
    normalizeGeneratorOptions: normalizeGeneratorOptions,
    validateGeneratorOptions: validateGeneratorOptions,
    generatorAlphabet: generatorAlphabet,
    randomIndexBounded: randomIndexBounded,
    generatePassword: generatePassword,
    CsvFormatError: CsvFormatError,
    parseCsvText: parseCsvText,
    decodeCsvBytes: decodeCsvBytes,
    normalizeCsvHeader: normalizeCsvHeader,
    buildCsvImportPlan: buildCsvImportPlan,
    classifyCsvPlan: classifyCsvPlan,
    buildCsvSavePayload: buildCsvSavePayload,
    describeApiError: describeApiError
  });
  root.PmWeb = Pure;
  if (typeof module !== 'undefined' && module.exports) {
    module.exports = Pure;
  } else if (typeof document !== 'undefined') {
    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', startApp);
    else startApp();
  }
})(typeof globalThis !== 'undefined' ? globalThis : this);
