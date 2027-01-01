# ESP32-C3硬件密码管理器 · M3 网页管理前端

本目录是固件内置的静态网页管理界面（纯 HTML/CSS/JavaScript，无构建步骤、无 npm 依赖、无 CDN/联网字体/图片）。构建时由 `CMakeLists.txt` 的 `EMBED_FILES` 把 `index.html`、`app.js`、`style.css` 嵌入固件，运行时由 `firmware/main/mgmt/web.c` 提供：

| 文件 | 作用 | 访问路径 |
| --- | --- | --- |
| `index.html` | 页面结构；`<meta name="pm-token" content="__PM_TOKEN__">` 由 `web.c` 在 `GET /` 时替换为 32 位十六进制会话令牌 | `GET /`、`GET /index.html` |
| `app.js` | 前半部分为可单测纯函数，后半部分为页面控制器、协议调用与内存清理 | `GET /app.js` |
| `style.css` | 移动优先、桌面限宽布局与全部视觉状态；不含 `@import`、`url(...)`、`expression` | `GET /style.css` |
| `README.md` | 本说明 | 不嵌入固件 |

`__PM_TOKEN__` 只出现在 `index.html` 的一个 meta 占位中；`app.js`、`style.css` 不含该字面量。不要手工在静态文件中写入真实令牌。

## 安全边界与约束

- 页面只用于**板端已解锁的管理会话**：显示会话/固件版本/设备 ID/自动锁定 `lock_timeout_s`/容量与记录总数。不提供解锁、主密码输入/显示/修改、开启或关闭热点、续期或关闭管理。
- 令牌只从 meta 读取并保存在当前页面内存。凭据、记录、CSV、备份/恢复数据也只存在内存变量中，不使用 `localStorage`、`sessionStorage`、`IndexedDB`、Cookie、URL、`console` 或日志持久化。
- 不轮询、不心跳、不设定时自动刷新；设备上的空闲计时只由真实管理请求推进。自动锁定由设备触发，网页不能续期；超时/锁定后未提交的表单、未完成的下载/恢复/导入内容会丢失，需要回设备重新解锁并从菜单重新开启管理。
- CSP 为 `default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'`。页面中没有内联脚本、内联事件处理器、`style` 属性、`<style>` 标签或运行时 `.style` 设置；动态内容只通过 `createElement`、`classList`、`textContent` 创建，用户数据不会通过 `innerHTML` 拼接。
- 记录密码输入默认 `type=password`，可显示/隐藏和复制。安全上下文优先用 `navigator.clipboard`，否则降级到临时 `textarea` + `execCommand`，提示成功/失败并立即清空临时值。这里处理的只是记录密码，绝不涉及主密码。
- 危险操作（删除、恢复替换、CSV 导入写入、放弃修改）先预览/确认，默认焦点和默认动作均为取消，默认不覆盖；按 `Esc` 等价于取消。
- 会话结束处理：HTTP 403/409、`error=management_closed`、`error=locked`，或网络断开/超时/非预期响应，都会立即清空所有明文凭据、详情、表单、生成结果、CSV 数据、备份/恢复数据与临时对象 URL，关闭对话框，并只显示：`会话已结束，请回设备重新解锁并从菜单开启管理`。普通 `invalid_argument`/`corrupt`/`io` 等业务错误保留表单并显示中文提示。
- 恢复提交后设备会锁定并关闭热点；即使随后连接中断，也按预期显示：`恢复已提交，设备正在锁定，请回设备解锁并重新进入管理`。

## 协议约定（与 `firmware/main/mgmt/command.c` 核对）

所有请求为同源 `POST /api/cmd`，`Content-Type: application/json`，请求头 `X-PM-Token` 取自 meta。请求体含 `id` 与 `cmd`；响应为 `{id, ok, data}` 或 `{id, ok:false, error, message}`。

- 普通命令（`hello`、`list`、`save`、`backup_begin`、`backup_chunk`、`restore_begin`、`restore_chunk`、`restore_commit`、`restore_abort` 等）的外层 `id` 是自增整数，响应必须原样回显。
- `get` 与 `delete` 按规格把外层 `id` 作为记录的 32 位十六进制 ID 字符串，固件原样回显，因此这两条命令不使用自增序号。
- 已用命令与字段：
  - `hello`：返回 `protocol`、`fw`、`device_id`、`mode`、`lock_timeout_s`、`idle_remaining_s` 及容量字段（只展示，不据此安排自动刷新）。
  - `list`：`offset`、`limit=10`（`PAGE_LIMIT`；设备端上限 10），循环分页直到收齐 `total`；每条摘要含 `id,title,username,favorite,updated,corrupt`，并带容量字段。容量缺失时显示“未提供”。
  - `get`：返回记录对象；`save`：提交 `record`，其中 `favorite` 显式给出（编辑保留/更新当前值，CSV 新建为 `false`、覆盖保留原记录 `favorite`），更新的记录带 `id`。
  - `delete`：删除指定 `id` 记录。
  - 备份：`backup_begin` 返回 `total`；随后按 `offset` 递增顺序调用 `backup_chunk`，每次 `len=768`（最后一块为剩余长度），对返回的 `b64` 做标准 Base64 严格解码并校验 `offset/len`，拼接成 `Uint8Array` 后用 Blob 下载 `.pmsv`。文件名形如 `pm-backup-YYYYMMDD-HHMMSS.pmsv`，页面提示妥善保存；不解析或改写备份内容。
  - 恢复：选择 `.pmsv` 后读成 `ArrayBuffer`，强警告将替换全部凭据、提交后设备锁定并关闭热点、需要回设备用备份创建时的主密码解锁；确认后 `restore_begin(total)`，每块 768 字节严格按顺序发送 `restore_chunk(offset,len,b64)`，全部确认后发送 `restore_commit`。提交前失败/取消会尽力发送 `restore_abort` 并说明原数据应保留；恢复期间禁用其他操作。

页面将返回的容量字段 `capacity_used`、`capacity_total`、`capacity_free`（字节）格式化为 KB/MB 并显示“已用/可用/总计”。

## 功能说明

### 列表与搜索

- 加载时先 `hello`，再以 `limit=10` 分页拉取全部摘要，显示记录总数（2026-12-31 实机修复：设备端 50 条摘要会在 ESP32-C3 堆上分配失败，故页大小降为 10）。
- 搜索按标题/账号对已加载摘要本地过滤；排序支持“最近更新”（`updated` 降序，默认）、“收藏置顶”（收藏优先，其次更新时间）与“标题”。搜索和排序不发请求。
- 有加载中、空结果、空库、加载失败/重试等状态；损坏记录标为损坏且不打开详情；收藏记录带 ★ 标记。
- 容量按字节格式化为 KB/MB，同时显示 total 条数；设备未返回的字段显示“未提供”。

### 新建/编辑

- 字段限制：`title` 必填 1..128 UTF-8 字节（仅空白不算有效）；`username` 0..128 字节；`password` 0..64 个可打印 ASCII（`0x20–0x7E`，可为空，空格允许）；`url` 0..256 字节；`tags` 0..128 字节；`notes` 0..1024 字节。
- 客户端用 `TextEncoder` 计算 UTF-8 字节数并就地提示，最终以设备校验为准。
- 逐条保存；保存中禁用按钮；成功按服务端返回刷新列表与详情；失败保留表单并显示中文错误。
- 取消/返回时若有未保存修改会先确认，默认取消；请求带序号/epoch 校验，旧请求不会覆盖新状态。

### 密码生成器

- 长度 8–64，默认 20；大写/小写/数字默认开，符号默认关；至少启用一类；每个启用的类别至少出现一个字符；字符集不含空白，仅可打印 ASCII。
- 使用 `crypto.getRandomValues` 做拒绝采样，不用 `Math.random`；启用的每个类别至少出现一个字符，最后对字符顺序做加密随机洗牌。
- 可显示/隐藏、复制、重新生成、填入当前编辑表单密码字段；完全不发网络请求、不持久化。

### CSV 导入

- 仅在用户选择文件后于浏览器本地解析；支持 UTF-8 与 BOM，拒绝非法 UTF-8 和 UTF-16 BOM。
- 按 RFC4180 处理引号包裹字段、连续两个双引号转义、字段内逗号/换行、CRLF/LF；未闭合引号、游离引号、闭合引号后非法字符、行列不齐等按记录行号给出中文原因。
- 表头别名大小写不敏感并去除空白：
  - 标题：`title`、`name`、`标题`、`名称`、`标题名`
  - 账号：`username`、`user`、`login`、`email`、`账号`、`用户名`、`邮箱`、`登录名`
  - 密码：`password`、`pass`、`pwd`、`密码`
  - 网址：`url`、`website`、`site`、`网址`、`站点`、`地址`
  - 标签：`tags`、`tag`、`标签`
  - 备注：`notes`、`note`、`备注`、`说明`
- 至少映射标题；未知列忽略并在预览中说明；重复表头或不同别名指向同一字段时报错；缺少标题列报错。
- 逐行按字段限制校验并给出原因；预览和结果绝不回显密码，只显示“为空”“长度 n”“含非法字符（长度 n）”之类的状态。
- 预览显示总行数、有效新行、与已有摘要同标题+同账号的冲突行、无效行及逐行原因。冲突匹配使用已加载的非损坏摘要中完全相同的 `title` 与 `username`；不参与匹配损坏摘要。
- 冲突策略必须显式选择：默认“跳过冲突行”，可选“覆盖更新已有记录（保留其 id 与 favorite）”；绝不默认覆盖，可取消不导入。
- 确认后逐条 `save`，显示进度与逐行成功/跳过/失败结果（不含密码明文），完成后刷新列表与容量。CSV 不提供整库明文导出。

### 备份与恢复

- 备份下载、恢复上传均有进度/取消/失败提示；取消备份或会话结束会清理临时缓冲区与对象 URL。
- 恢复文件在浏览器本地只做大小、Base64 分包与顺序校验，不改写备份内容。当前前端大小限制为 192 字节至 16 MiB（至少是模板所要求的最小备份长度；超限时给出中文提示，不与设备协议冲突）。

## 测试

测试位于项目根目录的 `tests/web/`，不需要 `npm install`，也不访问外网或串口（不使用 COM5、不刷板）。

| 文件 | 内容 |
| --- | --- |
| `tests/web/web.test.mjs` | Node 内置 `node:test` 单元测试，覆盖字段校验、密码摘要、容量/时间/文件名格式化、列表过滤排序、Base64 严格解码、生成器无偏采样、CSV 解析/别名/导入计划/冲突策略/保存 payload、错误文案，以及 `index.html`/`app.js`/`style.css` 的 CSP 静态约束 |
| `tests/web/smoke.mjs` | 浏览器冒烟测试：Node 启动本地 HTTP 模拟设备（实现 `command.c` 协议、令牌校验、分页、记录读写、备份分块、恢复状态机、CSV 导入目标端等），用已安装的 Chrome/Edge 无头模式通过 CDP 实际操作页面并断言 DOM/请求/内存内容 |

在项目根目录（PowerShell）执行：

```powershell
node --check firmware\main\web\app.js
node --test tests\web\web.test.mjs
node tests\web\smoke.mjs
```

`app.js` 在 Node 中加载时导出纯函数命名空间 `module.exports`（浏览器中为 `globalThis.PmWeb`），只有存在 `document` 且非 Node 导出路径时才自动启动页面，因此单元测试不会启动页面。

### 已实测结果（2026-12-31，Node v24.14.0，Chrome 159 无头）

- `node --check firmware\main\web\app.js`：通过（exit 0）。
- `node --test tests\web\web.test.mjs`：13 项测试全部通过，0 失败（约 0.29 秒）。
- `node tests\web\smoke.mjs`：exit 0，**109 项断言全部通过**，页面无 JS 异常、无 `console.error`。测试输出中只有预期的网络日志：会话中途 409、离线网络中断、首次进入 403、首次进入 409。
 最新复跑（2026-12-31 19:42，`PAGE_LIMIT=10` 与清空凭据修复后）：`node --check` 通过；`node --test tests\web\web.test.mjs` 13 项全部通过；`node tests\web\smoke.mjs` exit 0、109 项断言通过，页面异常/console.error 为空。日志见 `docs/development-log/evidence/web-node-tests-clear.log` 与 `web-smoke-clear.log`。

冒烟测试覆盖：

 1. 启动、会话信息与容量展示、`hello` 后 `list` 分页（`limit=10`，53 条共 6 次）收齐 53 条、损坏/收藏标记。
2. 本地搜索/排序不发请求。
3. 详情、密码显示/隐藏、复制及降级。
4. 编辑取消保护、默认焦点在取消（含 Esc 真实按键取消）、放弃确认。
5. 新建保存、保存按钮禁用、失败保留表单、成功后以设备返回刷新。
6. 生成器本地运行、类别/长度/拒绝采样、填入表单。
7. 备份分块顺序拉取、严格 Base64 校验、Blob 下载 `.pmsv` 字节与模拟设备完全一致、文件名含时间。
8. CSV 解析/预览/未知列说明/密码不回显/默认跳过冲突与显式覆盖（保留 id、favorite）/逐条保存/容量刷新/完成后清理。
9. 恢复默认取消、提交前失败尽力 `restore_abort` 并说明原数据应保留、成功顺序 `begin → chunks → commit`、提交后连接结束页文案与内存清理。
10. 会话中途 HTTP 409、`locked` 业务错误、离线断网：立即清空表单/详情/生成结果/摘要等并只显示会话结束提示。
11. 首次进入即 HTTP 403/409 的结束页。

注意：`node --test tests\web\` 在 Windows 上可能被 Node 当作模块名解析而报 `Cannot find module`；请直接指定 `tests\web\web.test.mjs`。

## 已知限制与说明

- 截至 2026-12-31 22:40 尚未完成真机与浏览器完整联调；协议与 `firmware/main/mgmt/command.c` 的真实实现对齐，并用模拟设备做端到端验证。固件已烧录并启动，用户 m04293 确认 SoftAP 与网页服务已能开启，但首个网页请求被旧鉴权误拒（403“当前客户端未获授权”）；已修复：首个 HTTP 请求时按当前唯一关联 STA 的 MAC 绑定并校验（不依赖 AP/DHCP 事件缓存）。用户 m04591 复测时浏览器提示 `Header fields are too long`；实机日志显示 `CONFIG_HTTPD_MAX_REQ_HDR_LEN=512` 使现代浏览器约 600–1000B 的请求头被 httpd 直接返回 431，且进入处理器的请求因 `getpeername()` 失败被拒。已将 `CONFIG_HTTPD_MAX_REQ_HDR_LEN` 提高到 2048（静态断言）、移除 `getpeername()` 调用；当时最新镜像 0x1603A0 已烧录并启动正常；随后 2027-01-01 的颜色修正版 0x1603D0 也已烧录并启动正常，但网页真机复测仍未进行。Node 13 项与无头 Chrome 109 项断言通过，待用户在真机浏览器复测网页列表/增删改查与退出恢复。
- 页面依赖现代浏览器的 `fetch`、`AbortController`、`TextEncoder`/`TextDecoder`、`crypto.getRandomValues`、原生 `<dialog>` 与 `FileReader`。浏览器不支持原生 dialog 时部分交互不可用。
- JavaScript 字符串与对象无法保证物理内存立即擦除；会话结束/取消时通过清空引用、覆盖可变字节数组、关闭对话框并清空 DOM 来最小化残留，实际物理回收取决于浏览器引擎与垃圾回收。
- CSV 预览最多展示前 300 条逐行明细、结果最多展示前 500 条逐行结果（统计数字与导入写入覆盖全部数据）；避免一次性渲染超大表格。
- 备份/恢复大小限制为 16 MiB 以内；更大备份需要扩展此上限，且 16KB 的 `/api/cmd` 请求体上限由固件侧保证，单块 768 字节按 Base64 编码后远低于该上限。
- 备份下载依赖浏览器 Blob/下载能力；对象 URL 在触发下载后撤销，个别浏览器可能延迟接管下载，若浏览器阻止下载需在浏览器侧允许下载。
- 剪贴板 API 在纯 HTTP 非安全上下文不可用，页面会尝试 `execCommand('copy')` 降级；若浏览器连降级也拒绝，会在复制状态区提示失败并保留记录密码显示状态，供手动选择复制。
- 页面没有多标签同步；同一设备的管理会话以设备端锁定与最新页面状态为准。
- CSV 中的空行不会被静默跳过：它会成为只有一列的空记录，并在导入计划中以“列数与表头不一致”列为无效行并显示行号（这是为避免误吞数据的保守行为）。
- CSV 冲突判断按已加载摘要的原始标题/账号字符串精确匹配，不做大小写或空白归一（与保存值一致）；如需避免“标题 ”与“标题”的差异，请在 CSV 中保持与设备记录一致的文本。
