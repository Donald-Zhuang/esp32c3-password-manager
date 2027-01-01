// Node 内置测试（无需 npm install）：node --test tests/web/
import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const webDir = path.resolve(here, '..', '..', 'firmware', 'main', 'web');
const P = require(path.join(webDir, 'app.js'));

test('字段校验：字节上限与密码可打印 ASCII', () => {
  const ok = P.validateRecordValues({ title: '邮箱账号', username: 'user@example.com', password: 'P@ss w0rd!', url: 'https://example.com/a?b=1', tags: '工作, 个人', notes: '第一行\n第二行' });
  assert.equal(ok.valid, true);
  assert.equal(ok.issues.length, 0);
  assert.equal(P.utf8ByteLength('中'), 3);

  assert.equal(P.validateRecordValues({ title: '   ' }).issues[0].field, 'title');
  assert.equal(P.validateRecordValues({ title: ' ' }).valid, false);
  assert.equal(P.validateRecordValues({ title: '标'.repeat(42) }).valid, true);
  assert.equal(P.validateRecordValues({ title: '标'.repeat(43) }).valid, false);
  assert.equal(P.validateRecordValues({ title: 'a'.repeat(128) }).valid, true);
  assert.equal(P.validateRecordValues({ title: 'a'.repeat(129) }).valid, false);
  assert.equal(P.validateRecordValues({ title: 't', username: 'u'.repeat(128) }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', username: 'u'.repeat(129) }).fields.username.includes('128'), true);
  assert.equal(P.validateRecordValues({ title: 't', password: '' }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', password: ' ' }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', password: 'x'.repeat(64) }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', password: 'x'.repeat(65) }).valid, false);
  for (const bad of ['a\tb', 'a\nb', 'a\rb', 'p@ss中文', 'a😀', 'a\u0000b']) {
    const r = P.validateRecordValues({ title: 't', password: bad });
    assert.equal(r.fields.password.includes('含非法字符'), true, '应拒绝非法密码 ' + JSON.stringify(bad));
    assert.equal(r.fields.password.includes(bad), false, '错误提示不应回显密码');
  }
  assert.equal(P.validateRecordValues({ title: 't', url: 'u'.repeat(256) }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', url: 'u'.repeat(257) }).valid, false);
  assert.equal(P.validateRecordValues({ title: 't', tags: 't'.repeat(128) }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', tags: 't'.repeat(129) }).valid, false);
  assert.equal(P.validateRecordValues({ title: 't', notes: 'n'.repeat(1024) }).valid, true);
  assert.equal(P.validateRecordValues({ title: 't', notes: 'n'.repeat(1025) }).valid, false);
  const multi = P.validateRecordValues({ title: '', password: 'x'.repeat(65), notes: 'n'.repeat(1025) });
  assert.deepEqual(multi.issues.map(i => i.field), ['title', 'password', 'notes']);
});

test('密码展示摘要绝不包含密码字符', () => {
  assert.equal(P.passwordDisplaySummary(''), '为空');
  assert.equal(P.passwordDisplaySummary('SuperSecret!'), '长度 12');
  assert.equal(P.passwordDisplaySummary('has\ttab'), '含非法字符（长度 7）');
  assert.equal(P.passwordDisplaySummary('has\ttab').includes('has'), false);
  assert.equal(P.passwordDisplaySummary(undefined), '为空');
});

test('容量、锁定、备份文件名与字节格式', () => {
  assert.equal(P.formatBytes(0), '0.0 KB');
  assert.equal(P.formatBytes(1536), '1.5 KB');
  assert.equal(P.formatBytes(1024 * 1024), '1.00 MB');
  assert.equal(P.formatBytes(-1), null);
  assert.equal(P.formatCapacity(null), '未提供');
  assert.equal(P.formatCapacity({}), '未提供');
  assert.equal(P.formatCapacity({ used: 1024, free: 2048, total: 4096 }), '已用 1.0 KB · 可用 2.0 KB · 总计 4.0 KB');
  assert.equal(P.formatCapacity({ used: 1024, total: null, free: undefined }), '已用 1.0 KB · 可用 未提供 · 总计 未提供');
  assert.equal(P.formatLockTimeout(300), '300 秒');
  assert.equal(P.formatLockTimeout(1.5), '1.5 秒');
  assert.equal(P.formatLockTimeout(0), '未提供');
  assert.equal(P.formatLockTimeout(undefined), '未提供');
  assert.equal(P.formatByteCount(768), '768 字节');
  assert.equal(P.formatByteCount(NaN), '0 字节');
  assert.equal(P.formatBackupFilename(new Date(2026, 0, 2, 3, 4, 5)), 'pm-backup-20260102-030405.pmsv');
  assert.match(P.formatBackupFilename(new Date(NaN)), /^pm-backup-\d{8}-\d{6}\.pmsv$/);
});

test('列表：本地搜索与排序，不改动原数组', () => {
  const list = [
    { id: 'a', title: 'GitHub', username: 'alice', favorite: false, updated: 100 },
    { id: 'b', title: '邮箱', username: 'Bob@Example.com', favorite: true, updated: 50 },
    { id: 'c', title: '银行', username: 'alice', favorite: false, updated: 300 },
    { id: 'd', title: 'Zeta', username: '', favorite: true, updated: 80 }
  ];
  const before = list.map(x => x.id).join(',');
  assert.deepEqual(P.filterAndSortSummaries(list, '', 'updated').map(x => x.id), ['c', 'a', 'd', 'b']);
  assert.deepEqual(P.filterAndSortSummaries(list, '', 'favorite').map(x => x.id), ['d', 'b', 'c', 'a']);
  assert.deepEqual(P.filterAndSortSummaries(list, 'ALICE', 'updated').map(x => x.id), ['c', 'a']);
  assert.deepEqual(P.filterAndSortSummaries(list, 'bob@example', 'updated').map(x => x.id), ['b']);
  assert.deepEqual(P.filterAndSortSummaries(list, '  github  ', 'updated').map(x => x.id), ['a']);
  assert.deepEqual(P.filterAndSortSummaries(list, '不存在', 'updated'), []);
  const sameTitle = [
    { id: 'old', title: 'Same', username: '', favorite: false, updated: 1 },
    { id: 'new', title: 'Same', username: '', favorite: false, updated: 9 }
  ];
  assert.deepEqual(P.filterAndSortSummaries(sameTitle, '', 'title').map(x => x.id), ['new', 'old']);
  assert.deepEqual(P.filterAndSortSummaries(list, '', 'default').map(x => x.id), ['c', 'a', 'd', 'b']);
  assert.equal(list.map(x => x.id).join(','), before);
  assert.deepEqual(P.filterAndSortSummaries([null, undefined, ...list], 'zeta', 'updated').map(x => x.id), ['d']);
});

test('Base64：标准字母表、填充与严格解码', () => {
  assert.equal(P.encodeBase64(new Uint8Array([0, 1, 2, 3, 4])), 'AAECAwQ=');
  assert.equal(P.encodeBase64(new Uint8Array(0)), '');
  assert.deepEqual(Array.from(P.decodeBase64Strict('')), []);
  let seed = 0x12345678;
  const rnd = () => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed & 0xff; };
  for (const len of [0, 1, 2, 3, 4, 5, 6, 7, 191, 192, 767, 768, 769, 2048]) {
    const src = new Uint8Array(len);
    for (let i = 0; i < len; i++) src[i] = rnd();
    const enc = P.encodeBase64(src);
    assert.equal(enc, Buffer.from(src).toString('base64'), '长度 ' + len + ' 编码应与标准一致');
    const dec = P.decodeBase64Strict(enc);
    assert.deepEqual(Array.from(dec), Array.from(src), '长度 ' + len + ' 解码应还原');
  }
  for (const bad of ['A', 'AAA', 'AA=A', 'AAAA=', 'AB==', 'AAB=', '!!!!', 'AA==AA==', 'AAA*', 'AAAA\n']) {
    assert.throws(() => P.decodeBase64Strict(bad), '应拒绝非规范 Base64: ' + JSON.stringify(bad));
  }
  assert.throws(() => P.encodeBase64([1, 2, 3]));
});

test('密码生成器：参数校验、无偏抽样与字符类别', () => {
  assert.equal(P.validateGeneratorOptions(P.GEN_DEFAULTS), null);
  assert.match(P.validateGeneratorOptions({ length: 7, upper: true }), /8 到 64/);
  assert.match(P.validateGeneratorOptions({ length: 65, upper: true }), /8 到 64/);
  assert.match(P.validateGeneratorOptions({ length: 20.5, upper: true }), /8 到 64/);
  assert.match(P.validateGeneratorOptions({ length: 20, upper: false, lower: false, digits: false, symbols: false }), /至少选择一类/);
  assert.equal(P.validateGeneratorOptions({}), null, '未提供的选项应使用默认值');
  assert.deepEqual(P.normalizeGeneratorOptions(undefined), P.GEN_DEFAULTS);
  assert.equal(P.validateGeneratorOptions(null), null);
  assert.equal(P.normalizeGeneratorOptions({ length: 12 }).length, 12);
  assert.equal(P.validateGeneratorOptions({ length: 8, upper: true, lower: true, digits: false, symbols: false }), null);

  const defaultAlphabet = P.generatorAlphabet(P.GEN_DEFAULTS);
  assert.equal(/\s/.test(defaultAlphabet), false);
  assert.equal(defaultAlphabet.includes('!'), false);
  const allAlphabet = P.generatorAlphabet({ upper: true, lower: true, digits: true, symbols: true });
  assert.equal(/\s/.test(allAlphabet), false);
  for (const cls of Object.values(P.GEN_CLASSES)) assert.equal(/\s/.test(cls), false);

  let calls = 0;
  const seq = [250, 255, 249, 3];
  assert.equal(P.randomIndexBounded(10, () => seq[calls++]), 9);
  assert.equal(calls, 3);
  assert.equal(P.randomIndexBounded(256, () => 255), 255);
  assert.equal(P.randomIndexBounded(1, () => 255), 0);
  assert.throws(() => P.randomIndexBounded(0, () => 0));
  assert.throws(() => P.randomIndexBounded(257, () => 0));
  assert.throws(() => P.randomIndexBounded(10, () => 300));

  // 确定性字节源：循环覆盖每一类的前几个索引，保证每类至少出现一次。
  const cycle = (values) => { let i = 0; return () => values[i++ % values.length]; };
  const src = cycle([0, 26, 52, 1, 27, 53, 2, 28, 54]);
  for (let k = 0; k < 20; k++) {
    const pw = P.generatePassword(P.GEN_DEFAULTS, src);
    assert.equal(pw.length, 20);
    assert.match(pw, /^[A-Za-z0-9]{20}$/);
    assert.match(pw, /[A-Z]/); assert.match(pw, /[a-z]/); assert.match(pw, /[0-9]/);
  }
  const allSrc = cycle([0, 26, 52, 62]);
  const allPw = P.generatePassword({ length: 8, upper: true, lower: true, digits: true, symbols: true }, allSrc);
  assert.equal(allPw.length, 8);
  assert.match(allPw, /[A-Z]/); assert.match(allPw, /[a-z]/); assert.match(allPw, /[0-9]/); assert.match(allPw, /[!@#$%^&*()\-_=+\[\]{};:,.?\/~]/);
  const digitsPw = P.generatePassword({ length: 8, upper: false, lower: false, digits: true, symbols: false }, () => 0);
  assert.match(digitsPw, /^[0-9]{8}$/);
  assert.throws(() => P.generatePassword({ length: 8, upper: false, lower: false, digits: false, symbols: false }));
  // 真实 crypto.getRandomValues 路径
  for (let k = 0; k < 30; k++) {
    const pw = P.generatePassword();
    assert.equal(pw.length, 20);
    assert.match(pw, /^[A-Za-z0-9]{20}$/);
    assert.match(pw, /[A-Z]/); assert.match(pw, /[a-z]/); assert.match(pw, /[0-9]/);
  }
  assert.equal(P.generatePassword({ length: 64, upper: true, lower: true, digits: true, symbols: true }).length, 64);
});

test('CSV RFC4180 解析：引号、转义、字段内逗号换行、CRLF/LF', () => {
  const a = P.parseCsvText('title,username,password\r\nGitHub,alice,secret\r\n');
  assert.deepEqual(a.map(r => r.line), [1, 2]);
  assert.deepEqual(a[1].fields, ['GitHub', 'alice', 'secret']);
  const b = P.parseCsvText('title,notes\r\n"A, B","line1\nline2 ""q"""\r\n"multi\nline title",x\r\n"last","end"');
  assert.equal(b.length, 4);
  assert.deepEqual(b[1].fields, ['A, B', 'line1\nline2 "q"']);
  assert.deepEqual(b[2].fields, ['multi\nline title', 'x']);
  assert.equal(b[2].line, 3);
  assert.deepEqual(b[3].fields, ['last', 'end']);
  assert.equal(b[3].line, 4);
  const c = P.parseCsvText('a,b,\n1,2,3');
  assert.deepEqual(c[0].fields, ['a', 'b', '']);
  assert.deepEqual(c[1].fields, ['1', '2', '3']);
  assert.deepEqual(P.parseCsvText(''), []);
  assert.deepEqual(P.parseCsvText('"""x""",y'), [{ line: 1, fields: ['"x"', 'y'] }]);
  assert.deepEqual(P.parseCsvText('a,b\r\n\r\nc,d'), [
    { line: 1, fields: ['a', 'b'] }, { line: 2, fields: [''] }, { line: 3, fields: ['c', 'd'] }
  ]);

  const checkErr = (text, line, part) => {
    try { P.parseCsvText(text); assert.fail('应抛出 CsvFormatError: ' + JSON.stringify(text)); }
    catch (e) {
      assert.equal(e.name, 'CsvFormatError'); assert.equal(e.line, line); assert.match(e.message, part);
    }
  };
  checkErr('title,notes\n"abc', 2, /引号未闭合/);
  checkErr('title\nab"cd', 2, /未加引号的字段中出现引号/);
  checkErr('title\n"ab"cd', 2, /闭合引号后/);
  checkErr('title\n "ab"', 2, /未加引号的字段中出现引号/);
  assert.throws(() => P.parseCsvText(null), P.CsvFormatError);
});

test('CSV 字节解码：UTF-8/BOM 与非法编码', () => {
  const enc = new TextEncoder();
  const plain = enc.encode('title,password\n站点,abc');
  assert.equal(P.decodeCsvBytes(plain), 'title,password\n站点,abc');
  const withBom = new Uint8Array([0xEF, 0xBB, 0xBF, ...plain]);
  assert.equal(P.decodeCsvBytes(withBom), 'title,password\n站点,abc');
  assert.equal(P.decodeCsvBytes(Array.from(plain)), 'title,password\n站点,abc');
  assert.throws(() => P.decodeCsvBytes(new Uint8Array([0x74, 0xC3, 0x28])), e => e.name === 'CsvFormatError' && /UTF-8/.test(e.message));
  assert.throws(() => P.decodeCsvBytes(new Uint8Array([0xFF, 0xFE, 0x74, 0x00])), e => e.name === 'CsvFormatError' && /UTF-16/.test(e.message));
  assert.throws(() => P.decodeCsvBytes('title'), P.CsvFormatError);
});

test('CSV 表头别名、未知列忽略、重复表头与缺标题报错', () => {
  const plan = P.buildCsvImportPlan('title,user,pwd,site,tag,note\nA,u,p,w,t,n\n', []);
  assert.deepEqual(plan.mapped.map(m => m.field), ['title', 'username', 'password', 'url', 'tags', 'notes']);
  assert.deepEqual(plan.unknownColumns, []);
  const aliases = P.buildCsvImportPlan(' 名称 ,登录名,密码,网址,标签,说明,未知列\nA,u,p,w,s,n,z\n', []);
  assert.deepEqual(aliases.mapped.map(m => [m.field, m.column]), [['title', 1], ['username', 2], ['password', 3], ['url', 4], ['tags', 5], ['notes', 6]]);
  const spaced = P.buildCsvImportPlan('标 题名,Note\nX,n\n', []);
  assert.deepEqual(spaced.mapped.map(m => [m.field, m.column]), [['title', 1], ['notes', 2]]);
  // 规格中的别名集合：title/name/标题/名称/标题名、username/user/login/email/账号/用户名/邮箱/登录名、password/pass/pwd/密码、url/website/site/网址/站点/地址、tags/tag/标签、notes/note/备注/说明
  const specAliases = { title: ['title', 'name', '标题', '名称', '标题名'], username: ['username', 'user', 'login', 'email', '账号', '用户名', '邮箱', '登录名'], password: ['password', 'pass', 'pwd', '密码'], url: ['url', 'website', 'site', '网址', '站点', '地址'], tags: ['tags', 'tag', '标签'], notes: ['notes', 'note', '备注', '说明'] };
  for (const [field, list] of Object.entries(specAliases)) {
    for (const alias of list) {
      const hdr = field === 'title' ? alias : 'title,' + alias;
      const row = field === 'title' ? 'x' : 'x,v';
      const m = P.buildCsvImportPlan(hdr + '\n' + row + '\n', []);
      assert.ok(m.mapped.some(x => x.field === field), '别名 ' + alias + ' 应映射到 ' + field);
    }
  }
  // 两个不同别名指向同一字段 → 重复映射报错
  assert.throws(() => P.buildCsvImportPlan('title,name\na,b\n', []), e => /表头重复映射/.test(e.message));
  assert.throws(() => P.buildCsvImportPlan('title,username,login\na,u,b\n', []), e => /表头重复映射/.test(e.message));
  assert.throws(() => P.buildCsvImportPlan('name,title\na,b\n', []), e => e.name === 'CsvFormatError' && e.line === 1 && /表头重复映射/.test(e.message));
  assert.throws(() => P.buildCsvImportPlan(' title ,TITLE\na,b\n', []), e => /表头重复/.test(e.message) && /第 1 列/.test(e.message));
  assert.throws(() => P.buildCsvImportPlan('title,foo,FOO\na,b,c\n', []), e => /表头重复/.test(e.message));
  assert.throws(() => P.buildCsvImportPlan('username,password\nu,p\n', []), e => /缺少标题列/.test(e.message));
  assert.throws(() => P.buildCsvImportPlan('', []), e => /CSV 文件为空/.test(e.message));
  const onlyUnknown = P.buildCsvImportPlan('title,foo\n', []);
  assert.equal(onlyUnknown.totalRows, 0);
  assert.deepEqual(onlyUnknown.unknownColumns, [{ column: 2, label: 'foo' }]);
});

test('CSV 导入计划：逐行校验、冲突识别与不改写密码', () => {
  const existing = [
    { id: 'id1', title: 'GitHub', username: 'alice', favorite: true, updated: 100, corrupt: false },
    { id: 'idX', title: 'Corrupt', username: '', favorite: false, updated: 50, corrupt: true }
  ];
  const csv = [
    ' 名称 ,登录名,说明,UnknownCol,站点',
    'GitHub,alice,dup note,x,https://github.com',
    '新站点,bob,new note,y,https://new.example',
    ',carol,no title,z,https://x',
    '"Corrupt",,can import even when existing corrupt,k,',
    'GitHub,alice,narrow,too,many,cols',
    ''
  ].join('\r\n');
  const plan = P.buildCsvImportPlan(csv, existing);
  assert.equal(plan.totalRows, 5);
  assert.equal(plan.validNew, 2);
  assert.equal(plan.conflicts, 1);
  assert.equal(plan.invalid, 2);
  assert.deepEqual(plan.unknownColumns, [{ column: 4, label: 'UnknownCol' }]);
  assert.deepEqual(plan.mapped.map(m => [m.field, m.column]), [['title', 1], ['username', 2], ['url', 5], ['notes', 3]]);
  const r1 = plan.rows[0];
  assert.equal(r1.line, 2); assert.equal(r1.valid, true);
  assert.deepEqual(r1.conflict, { id: 'id1', favorite: true, title: 'GitHub', username: 'alice' });
  assert.equal(r1.values.url, 'https://github.com');
  assert.equal(r1.passwordSummary, '为空');
  assert.equal(plan.rows[1].valid, true); assert.equal(plan.rows[1].conflict, null);
  assert.equal(plan.rows[2].valid, false); assert.match(plan.rows[2].issues.join('；'), /标题不能为空/);
  assert.equal(plan.rows[3].valid, true); assert.equal(plan.rows[3].conflict, null, '损坏记录不应参与冲突匹配');
  assert.equal(plan.rows[4].valid, false); assert.match(plan.rows[4].issues.join('；'), /列数与表头不一致（本行 6 列，表头 5 列）/);

  // 含引号内逗号与换行的备注
  const q = P.buildCsvImportPlan('title,notes\r\n"标题, 含逗号","第一行\n第二行"\r\n', []);
  assert.equal(q.rows[0].valid, true);
  assert.equal(q.rows[0].values.title, '标题, 含逗号');
  assert.equal(q.rows[0].values.notes, '第一行\n第二行');

  // 密码不回显：错误原因与预览摘要都不含密码明文
  const secrets = ['Abc123!S3cret', 'has\ttabSecret', 'x'.repeat(65) + 'Z'];
  const pwCsv = 'title,password\nrow1,' + secrets[0] + '\nrow2,"' + secrets[1] + '"\nrow3,' + secrets[2] + '\n';
  const pwPlan = P.buildCsvImportPlan(pwCsv, []);
  const previewText = JSON.stringify({ issues: pwPlan.rows.map(r => r.issues), summaries: pwPlan.rows.map(r => r.passwordSummary) });
  for (const s of secrets) assert.equal(previewText.includes(s), false, '预览文本不应包含密码明文');
  assert.equal(pwPlan.rows[0].passwordSummary, '长度 13');
  assert.match(pwPlan.rows[1].issues.join('；'), /含非法字符/);
  assert.match(pwPlan.rows[1].issues.join('；'), /密码含非法字符/);
  assert.equal(pwPlan.rows[1].passwordSummary, '含非法字符（长度 13）');
  assert.match(pwPlan.rows[2].issues.join('；'), /最多 64 个字符（当前 66 个）/);
  const pwClass = P.classifyCsvPlan(pwPlan, 'skip');
  assert.equal(JSON.stringify(pwClass.actions).includes(secrets[0]), false, '导入结果动作不应包含密码明文');

  // 字段上限逐条校验（与表单共享）
  const limitCsv = 'title,username,url,tags,notes\n' + '标'.repeat(43) + ',' + 'u'.repeat(129) + ',' + 'u'.repeat(257) + ',' + 't'.repeat(129) + ',' + 'n'.repeat(1025) + '\n';
  const limitPlan = P.buildCsvImportPlan(limitCsv, []);
  const msg = limitPlan.rows[0].issues.join('；');
  assert.match(msg, /标题最多 128 字节（当前 129 字节）/);
  assert.match(msg, /账号最多 128 字节（当前 129 字节）/);
  assert.match(msg, /网址最多 256 字节（当前 257 字节）/);
  assert.match(msg, /标签最多 128 字节（当前 129 字节）/);
  assert.match(msg, /备注最多 1024 字节（当前 1025 字节）/);
  assert.equal(limitPlan.rows[0].valid, false);

  // 标题仅空白在 CSV 中同样无效
  const ws = P.buildCsvImportPlan('title,username\n   ,bob\n', []);
  assert.equal(ws.rows[0].valid, false);
  assert.match(ws.rows[0].issues.join('；'), /标题不能为空/);
});

test('CSV 冲突策略：默认跳过、显式覆盖保留 id 与 favorite', () => {
  const existing = [
    { id: 'id1', title: 'GitHub', username: 'alice', favorite: true, updated: 100 },
    { id: 'id2', title: 'GitLab', username: 'alice', favorite: false, updated: 90 }
  ];
  const plan = P.buildCsvImportPlan(
    'title,username,password\nGitHub,alice,pw1\nGitLab,alice,pw2\nNew,bob,pw3\n,bad,pw4\n', existing);
  const dflt = P.classifyCsvPlan(plan);
  assert.deepEqual(dflt.counts, { create: 1, overwrite: 0, skip: 2, invalid: 1, plannedWrites: 1 });
  assert.deepEqual(dflt.actions.map(a => a.action), ['skip', 'skip', 'create', 'invalid']);
  assert.match(dflt.actions[0].reason, /跳过/);
  assert.equal(dflt.actions[2].line, 4);
  assert.equal(dflt.actions[0].recordId, undefined, '跳过动作不应带 id');

  const over = P.classifyCsvPlan(plan, 'overwrite');
  assert.deepEqual(over.counts, { create: 1, overwrite: 2, skip: 0, invalid: 1, plannedWrites: 3 });
  assert.equal(over.actions[0].action, 'overwrite');
  assert.equal(over.actions[0].recordId, 'id1');
  assert.equal(over.actions[0].favorite, true);
  assert.equal(over.actions[1].recordId, 'id2');
  assert.equal(over.actions[1].favorite, false);

  const createPayload = P.buildCsvSavePayload(plan.rows[2], dflt.actions[2]);
  assert.deepEqual(createPayload, { record: { title: 'New', username: 'bob', password: 'pw3', url: '', tags: '', notes: '', favorite: false } });
  assert.equal(Object.prototype.hasOwnProperty.call(createPayload.record, 'id'), false);
  const first = P.buildCsvSavePayload(plan.rows[0], over.actions[0]);
  assert.equal(first.record.id, 'id1');
  assert.equal(first.record.favorite, true);
  assert.equal(first.record.password, 'pw1');
  const second = P.buildCsvSavePayload(plan.rows[1], over.actions[1]);
  assert.equal(second.record.id, 'id2');
  assert.equal(Object.prototype.hasOwnProperty.call(second.record, 'favorite'), true);
  assert.equal(second.record.favorite, false);
  assert.throws(() => P.buildCsvSavePayload(plan.rows[0], dflt.actions[0]));
  assert.throws(() => P.buildCsvSavePayload(plan.rows[3], over.actions[3]));
});

test('错误文案：设备中文消息优先，否则使用中文映射', () => {
  assert.equal(P.describeApiError('invalid_argument', ''), '请求参数无效或字段超出限制');
  assert.equal(P.describeApiError('full', undefined), '保险库空间不足，请先备份并删除不需要的记录');
  assert.equal(P.describeApiError('io', 'flash write failed'), '设备 Flash 读写失败');
  assert.equal(P.describeApiError('corrupt', '记录校验失败'), '记录校验失败');
  assert.equal(P.describeApiError('something_new', ''), '设备返回了错误，请重试');
  assert.equal(P.describeApiError(null, '自定义中文错误'), '自定义中文错误');
});

test('静态约束：CSP 合规、无外部资源、meta 占位仅一处', () => {
  const html = fs.readFileSync(path.join(webDir, 'index.html'), 'utf8');
  const css = fs.readFileSync(path.join(webDir, 'style.css'), 'utf8');
  const js = fs.readFileSync(path.join(webDir, 'app.js'), 'utf8');
  assert.equal((html.match(/__PM_TOKEN__/g) || []).length, 1, 'index.html 只能出现一处 __PM_TOKEN__');
  assert.match(html, /<meta\s+name="pm-token"\s+content="__PM_TOKEN__"\s*\/?>/);
  assert.match(html, /<meta\s+charset="utf-8"\s*\/?>/i);
  assert.match(html, /<meta\s+name="viewport"\s+content="[^"]*width=device-width/);
  assert.match(html, /<html\s+lang="zh-CN">/);
  assert.equal(/<style\b/i.test(html), false, 'index.html 不得含 <style>');
  assert.equal(/\sstyle\s*=/i.test(html), false, 'index.html 不得含 style 属性');
  assert.equal(/\son[a-z]+\s*=/i.test(html), false, 'index.html 不得含内联事件处理器');
  assert.equal(/javascript:/i.test(html), false);
  assert.equal(/<script\b(?![^>]*\bsrc=)/i.test(html), false, 'index.html 不得含内联脚本');
  const scripts = html.match(/<script\b[^>]*>/gi) || [];
  assert.equal(scripts.length, 1, 'index.html 应只有一个外部脚本标签');
  assert.match(scripts[0], /\bsrc="(?:\/)?app\.js"/);
  assert.equal(/<form\b/i.test(html), false, 'form-action none 下不使用 <form>');
  assert.equal(/<link\b(?![^>]*href="(?:\/)?style\.css")/i.test(html), false, '除 style.css 外无其他 link');
  assert.equal(html.includes('http://') || html.includes('https://'), false, 'index.html 不得含外部 URL');
  assert.equal(/@import\b|url\s*\(|expression\s*\(/i.test(css), false, 'style.css 不得引用外部资源');
  assert.equal(css.includes('http://') || css.includes('https://'), false, 'style.css 不得含外部 URL');
  assert.equal(css.includes('__PM_TOKEN__'), false);
  assert.equal(js.includes('__PM_TOKEN__'), false, 'app.js 不得含占位字面量（服务端只替换 index.html）');
  for (const banned of ['innerHTML', 'outerHTML', 'insertAdjacentHTML', 'document.write', '.style', 'localStorage', 'sessionStorage', 'indexedDB', 'document.cookie', 'console.', 'Math.random', 'WebSocket', 'XMLHttpRequest', 'sendBeacon', 'eval(', 'new Function']) {
    assert.equal(js.includes(banned), false, 'app.js 不得使用 ' + banned);
  }
  for (const banned of ['setInterval', 'requestAnimationFrame']) assert.equal(js.includes(banned), false, 'app.js 不得含轮询/定时刷新 ' + banned);

  // collectEls 引用的 id 都存在于 index.html；所有 els.xxx 都在 collectEls 中声明
  const htmlIds = new Set([...html.matchAll(/\bid="([^"]+)"/g)].map(m => m[1]));
  const collectStart = js.indexOf('function collectEls()');
  const collectEnd = js.indexOf('function invoke(', collectStart);
  assert.ok(collectStart > 0 && collectEnd > collectStart);
  const collectBlock = js.slice(collectStart, collectEnd);
  const byIdRefs = [...collectBlock.matchAll(/byId\('([^']+)'\)/g)].map(m => m[1]);
  assert.ok(byIdRefs.length > 80);
  for (const id of byIdRefs) assert.equal(htmlIds.has(id), true, 'index.html 缺少 id=' + id);
  const declared = new Set([...collectBlock.matchAll(/^\s{6}([A-Za-z0-9_]+): byId\('[^']+'\)/gm)].map(m => m[1]));
  const used = new Set([...js.matchAll(/\bels\.([A-Za-z0-9_]+)/g)].map(m => m[1]));
  for (const name of used) assert.equal(declared.has(name), true, 'collectEls 未声明 els.' + name);
});
