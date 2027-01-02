# 网页管理前端

本目录是固件内置的静态网页管理界面，包含 HTML、CSS 和 JavaScript，没有构建步骤、npm 依赖，也不引用 CDN、联网字体或图片。构建时由 `firmware/main/CMakeLists.txt` 的 `EMBED_FILES` 把 `index.html`、`app.js`、`style.css` 嵌入固件，运行时由 `firmware/main/mgmt/web.c` 提供。

| 文件 | 作用 | 访问路径 |
|---|---|---|
| `index.html` | 页面结构；`<meta name="pm-token" content="__PM_TOKEN__">` 由 `web.c` 在 `GET /` 时替换为 32 位十六进制会话令牌 | `GET /`、`GET /index.html` |
| `app.js` | 前半部分是可单测的纯函数，后半部分是页面控制器、协议调用与内存清理 | `GET /app.js` |
| `style.css` | 移动优先、桌面限宽的布局和全部视觉状态；不含 `@import`、`url(...)` 或 `expression` | `GET /style.css` |
| `README.md` | 本说明 | 不嵌入固件 |

`__PM_TOKEN__` 只出现在 `index.html` 的一个 meta 占位中，`app.js` 和 `style.css` 不含这个字面量，不要在静态文件里写真实令牌。

## 安全边界与约束

- 页面只用于板端已经解锁的管理会话，显示会话状态、固件版本、设备 ID、自动锁定 `lock_timeout_s`、容量和记录总数。页面不提供解锁、主密码输入、显示或修改，也不负责开启或关闭热点、续期或关闭管理会话。
- 令牌只从 meta 读取并保存在当前页面内存中。凭据、记录、CSV、备份和恢复数据同样只放在内存变量里，不使用 `localStorage`、`sessionStorage`、`IndexedDB`、Cookie、URL、`console` 或日志持久化。
- 页面不轮询、不发心跳、不设定时刷新。设备端的空闲计时只由真实管理请求推进；自动锁定由设备触发，网页无法续期。超时或锁定后，未提交的表单以及未完成的下载、恢复、导入内容会丢失，需要回设备重新解锁并从菜单开启管理。
- CSP 为 `default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'`。页面没有内联脚本、内联事件处理器、`style` 属性、`<style>` 标签或运行时 `.style` 设置；动态内容只通过 `createElement`、`classList`、`textContent` 创建，用户数据不经过 `innerHTML` 拼接。
- 记录密码输入默认 `type=password`，可以显示、隐藏和复制。安全上下文优先使用 `navigator.clipboard`，否则退回到临时 `textarea` + `execCommand`，给出成功或失败提示并立即清空临时值。这里只处理记录密码，不涉及主密码。
- 删除、恢复替换、CSV 导入写入、放弃修改等危险操作先预览或确认，默认焦点和默认动作都是取消，默认不覆盖；按 `Esc` 等同于取消。
- 会话结束的处理：HTTP 403、409，`error=management_closed`、`error=locked`，或者网络断开、超时、非预期响应时，立即清空所有明文凭据、详情、表单、生成结果、CSV 数据、备份和恢复数据以及临时对象 URL，关闭对话框，只显示“会话已结束，请回设备重新解锁并从菜单开启管理”。`invalid_argument`、`corrupt`、`io` 等普通业务错误保留表单并显示中文提示。
- 恢复提交后设备会锁定并关闭热点。即使随后连接中断，也按预期显示“恢复已提交，设备正在锁定，请回设备解锁并重新进入管理”。

## 协议约定

所有请求都是同源 `POST /api/cmd`，`Content-Type: application/json`，请求头 `X-PM-Token` 取自 meta。请求体含 `id` 与 `cmd`，响应为 `{id, ok, data}` 或 `{id, ok:false, error, message}`。协议与 `firmware/main/mgmt/command.c` 对齐。

- 普通命令（`hello`、`list`、`save`、`backup_begin`、`backup_chunk`、`restore_begin`、`restore_chunk`、`restore_commit`、`restore_abort` 等）的 `id` 是自增整数，响应原样回显。
- `get` 和 `delete` 把外层 `id` 当作记录的 32 位十六进制 ID，固件原样回显，这两条命令不使用自增序号。
- `hello` 返回 `protocol`、`fw`、`device_id`、`mode`、`lock_timeout_s`、`idle_remaining_s` 和容量字段，页面只展示，不据此安排刷新。
- `list` 带 `offset` 与 `limit=10`（`PAGE_LIMIT`，设备端上限也是 10），页面循环分页直到收齐 `total`。页大小取 10 是为了控制设备端构造摘要时的堆占用。每条摘要含 `id`、`title`、`username`、`favorite`、`updated`、`corrupt`，响应另带容量字段。
- `get` 返回记录对象；`save` 提交 `record`，其中 `favorite` 显式给出（编辑时保留或更新当前值，CSV 新建为 `false`，覆盖时保留原记录的 `favorite`），更新记录带 `id`。`delete` 删除指定 `id` 的记录。
- 备份：`backup_begin` 返回 `total`，随后按 `offset` 递增调用 `backup_chunk`，每块 `len=768`（最后一块为剩余长度）。页面严格解码返回的 `b64` 并校验 `offset/len`，拼成 `Uint8Array` 后用 Blob 下载 `.pmsv`，文件名形如 `pm-backup-YYYYMMDD-HHMMSS.pmsv`。页面不解析或改写备份内容。
- 恢复：选择 `.pmsv` 后读成 `ArrayBuffer`，明确提示将替换全部凭据、提交后设备锁定并关闭热点、需要回设备用创建该备份时的主密码解锁。确认后调用 `restore_begin(total)`，把文件按 768 字节分块严格按顺序发送 `restore_chunk(offset,len,b64)`，全部确认后发送 `restore_commit`。提交前失败或取消会尽力发送 `restore_abort` 并说明原数据应保留；恢复期间禁用其他操作。

容量字段 `capacity_used`、`capacity_total`、`capacity_free`（字节）格式化为 KB 或 MB，显示为“已用/可用/总计”。

## 功能说明

### 列表与搜索

- 加载时先调用 `hello`，再按 `limit=10` 分页拉取全部摘要，显示记录总数。
- 搜索按标题和账号对已加载摘要做本地过滤。排序支持“最近更新”（`updated` 降序，默认）、“收藏置顶”（收藏优先，其次按更新时间）和“标题”。搜索和排序不发请求。
- 有加载中、空结果、空库、加载失败可重试等状态。损坏记录标为损坏且不打开详情，收藏记录带 ★ 标记。
- 容量按字节格式化为 KB 或 MB，同时显示条数；设备没有返回的字段显示“未提供”。

### 新建与编辑

- 字段限制：`title` 必填，1–128 个 UTF-8 字节，仅空白不算有效；`username` 0–128 字节；`password` 0–64 个可打印 ASCII（0x20–0x7E），可以为空，允许空格；`url` 0–256 字节；`tags` 0–128 字节；`notes` 0–1024 字节。前端密码上限 64 比固件的记录密码上限 128 更严格，最终以设备校验为准。
- 客户端用 `TextEncoder` 计算 UTF-8 字节数并就地提示。
- 逐条保存，保存中禁用按钮；成功后按设备返回刷新列表与详情，失败保留表单并显示中文错误。
- 取消或返回时有未保存修改会先确认，默认取消。请求带序号或 epoch 校验，旧请求不会覆盖新状态。

### 密码生成器

- 长度 8–64，默认 20；大写、小写、数字默认开启，符号默认关闭；至少启用一类；每个启用的类别至少出现一个字符；字符集不含空白，只用可打印 ASCII。
- 用 `crypto.getRandomValues` 做拒绝采样，不用 `Math.random`；生成后对字符顺序做一次加密随机洗牌。
- 可以显示、隐藏、复制、重新生成，也可以填入当前编辑表单的密码字段；整个过程不发网络请求，不持久化。

### CSV 导入

- 只在用户选择文件后在浏览器本地解析；支持 UTF-8 和 BOM，拒绝非法 UTF-8 以及 GBK、ANSI、UTF-16。
- 按 RFC4180 处理引号包裹字段、连续两个双引号转义、字段内逗号和换行、CRLF 与 LF。未闭合引号、游离引号、闭合引号后的非法字符、行列不齐等错误按记录行号给出中文原因。
- 表头别名不区分大小写并去掉空白：
  - 标题：`title`、`name`、`标题`、`名称`、`标题名`
  - 账号：`username`、`user`、`login`、`email`、`账号`、`用户名`、`邮箱`、`登录名`
  - 密码：`password`、`pass`、`pwd`、`密码`
  - 网址：`url`、`website`、`site`、`网址`、`站点`、`地址`
  - 标签：`tags`、`tag`、`标签`
  - 备注：`notes`、`note`、`备注`、`说明`
- 至少映射标题。未知列忽略并在预览中说明；重复表头或不同别名指向同一字段时报错；缺少标题列时报错。
- 逐行按字段限制校验并给出原因。预览和结果不回显密码，只显示“为空”“长度 n”“含非法字符（长度 n）”之类的状态。
- 预览显示总行数、有效新行、与已有摘要同标题且同账号的冲突行、无效行以及逐行原因。冲突匹配只使用已加载的非损坏摘要中完全相同的 `title` 与 `username`，不匹配损坏摘要。
- 冲突策略必须显式选择，默认“跳过冲突行”，可选“覆盖更新已有记录（保留其 id 与 favorite）”；默认不覆盖，可以取消不导入。
- 确认后逐条 `save`，显示进度和逐行成功、跳过、失败结果（不含密码明文），完成后刷新列表与容量。CSV 不提供整库明文导出。
- 空行不会被静默跳过：它会成为只有一列的空记录，并在导入计划中以“列数与表头不一致”列为无效行、显示行号。
- 冲突判断按已加载摘要的原始标题和账号精确匹配，不做大小写或空白归一。

### 备份与恢复

- 备份下载和恢复上传都有进度、取消和失败提示；取消备份或会话结束会清理临时缓冲区与对象 URL。
- 恢复文件在浏览器本地只做大小、Base64 分包和顺序校验，不改写备份内容。前端允许的大小为 192 字节至 16 MiB。

## 测试

测试在 `tests/web/`，不需要 `npm install`，不访问外网，也不使用串口或开发板。

| 文件 | 内容 |
|---|---|
| `tests/web/web.test.mjs` | Node 内置 `node:test` 单元测试，覆盖字段校验、密码摘要、容量/时间/文件名格式化、列表过滤排序、Base64 严格解码、生成器采样、CSV 解析/别名/导入计划/冲突策略/保存 payload、错误文案，以及 `index.html`、`app.js`、`style.css` 的 CSP 静态约束 |
| `tests/web/smoke.mjs` | 浏览器冒烟测试：Node 启动本地 HTTP 模拟设备（实现 `command.c` 协议、令牌校验、分页、记录读写、备份分块、恢复状态机、CSV 导入目标端），用本机已安装的 Chrome 或 Edge 无头模式通过 CDP 操作页面并断言 DOM、请求和内存内容 |

在仓库根目录用 PowerShell 执行：

```powershell
node --check firmware\main\web\app.js
node --test tests\web\web.test.mjs
node tests\web\smoke.mjs
```

`app.js` 在 Node 中加载时导出纯函数命名空间 `module.exports`（浏览器中为 `globalThis.PmWeb`），只有存在 `document` 且不是 Node 导出路径时才自动启动页面，因此单元测试不会启动页面。

`smoke.mjs` 的场景包括：启动与会话信息、`hello` 后分页收齐摘要及损坏/收藏标记；本地搜索和排序不发请求；详情、密码显隐、复制与降级；编辑取消保护、默认焦点在取消、`Esc` 取消、放弃确认；新建保存、保存按钮禁用、失败保留表单；生成器的类别、长度、拒绝采样与填入表单；备份分块顺序、Base64 校验、Blob 下载内容、文件名含时间；CSV 解析、预览、未知列说明、密码不回显、默认跳过冲突、显式覆盖保留 id 与 favorite、逐条保存、容量刷新、完成后清理；恢复默认取消、提交前失败尽力 `restore_abort`、成功顺序 `begin → chunks → commit`、提交后结束页文案与内存清理；会话中途 409、`locked` 错误、离线断网时清空并显示结束提示；首次进入即 403/409 的结束页。

在 Windows 上执行 `node --test tests\web\` 可能被 Node 当作模块名解析而报 `Cannot find module`，请直接指定 `tests\web\web.test.mjs`。

## 已知限制

- 页面依赖现代浏览器的 `fetch`、`AbortController`、`TextEncoder`/`TextDecoder`、`crypto.getRandomValues`、原生 `<dialog>` 和 `FileReader`；浏览器不支持原生 dialog 时部分交互不可用。
- JavaScript 字符串和对象无法保证物理内存立即擦除；会话结束或取消时通过清空引用、覆盖可变字节数组、关闭对话框和清空 DOM 来减少残留，实际回收取决于浏览器引擎与垃圾回收。
- CSV 预览最多展示前 300 条逐行明细，结果最多展示前 500 条逐行结果；统计数字和导入写入覆盖全部数据，这样避免一次性渲染超大表格。
- 备份和恢复的前端大小上限为 16 MiB，更大的备份需要扩展此上限；固件侧 `/api/cmd` 请求体上限为 16KB，单块 768 字节按 Base64 编码后远低于该上限。
- 备份下载依赖浏览器的 Blob 和下载能力。对象 URL 在触发下载后撤销，个别浏览器可能延迟接管下载；浏览器阻止下载时需要在浏览器侧允许。
- 剪贴板 API 在纯 HTTP 非安全上下文不可用，页面会尝试 `execCommand('copy')` 降级；浏览器连降级也拒绝时，在复制状态区提示失败并保留密码显示状态，供手动选择复制。
- 页面没有多标签同步，同一设备的管理会话以设备端锁定和最新页面状态为准。
