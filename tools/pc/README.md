# Windows PC 串口管理工具

本目录是 ESP32-C3硬件密码管理器的 Windows PC 端管理工具，使用 Python 3.10+ 和 Tkinter 中文界面。它只通过设备固件提供的管理会话（JSON 行协议，UART0 115200 8N1）读取和管理记录，用来补充设备上的菜单操作。

## 运行方法

1. 在设备上解锁保险库，并从设备菜单开启“PC 串口管理”。本工具不能代替解锁、创建库、修改主密码、清除库或开启管理。
2. 确认已安装 Python 3.10 或更高版本，并安装唯一的第三方依赖 pyserial：

   ```bat
   python -m pip install pyserial
   ```

3. 在仓库根目录启动工具（任选其一）：

   ```bat
   python tools\pc\main.py
   ```

   或作为模块：`python -m tools.pc.main`。
4. 在窗口顶部手工选择串口，然后点击“连接”。下拉框初始为空，工具不会自动选择或自动连接，未选中串口时不能连接。串口通过 `serial.tools.list_ports` 枚举；未安装 pyserial 时程序仍能启动并显示中文提示，但无法连接真实串口。

Windows 上找不到串口时，检查 USB 转串口驱动（如 CP210x、CH343）和设备管理器中的端口号。工具不绑定固定端口名，设备对应的串口以列表为准。

### DTR/RTS 与自动复位

`SerialTransport.open()` 在调用 `ser.open()` 之前把 DTR/RTS 置低。Air10X 使用 CH343 时，自动复位电路会被 pyserial 默认拉高的 DTR/RTS 触发，导致 ESP32-C3 重启并回到锁定页，表现为一连上串口设备就回锁。不要把这些控制线设置移到 `open()` 之后。回归测试见 `tests/pc/test_protocol.py` 中的 `SerialTransportOpenOrderTests`。

## 功能

- **连接与断开**：只在手工选中端口并点击“连接”后打开串口。连接后发送 `hello`，校验协议版本为 1、模式为 `serial`，并显示设备 ID、固件版本、协议版本、管理模式、空闲超时和剩余时间。
- **设备信息与容量**：从 `hello` 和 `list` 响应顶层的 `capacity_used`、`capacity_total`、`capacity_free`（字节）显示已用、可用、总量（字节/KB/MB）和百分比，并显示记录条数；设备未提供容量字段时显示“设备未提供容量信息”，不编造数值。
- **记录列表**：后台线程分页调用 `list`（每页最多 10 条，`pm_protocol.LIST_PAGE_SIZE`）直到取完全部摘要。列表只加载摘要（id、标题、账号、收藏、更新序号、损坏标记），从不加载密码；按 `updated` 降序排列；搜索框在本地按标题和账号过滤；显示记录总数。损坏记录显示为“记录损坏”，只能删除。页大小取 10 是为了控制设备端构造 50 条摘要时的堆占用。
- **详情**：选中记录后按需调用 `get` 读取详情；密码默认用掩码显示，点击“显示密码”时才再次向设备读取并临时显示，15 秒后自动遮回，也可以手动隐藏；详情缓存不保存密码。
- **新建与编辑**：字段包括标题（必填）、账号、密码、网址、标签、备注、收藏。校验规则与固件一致：UTF-8 字节上限为标题 128、账号 128、密码 128、网址 256、标签 128、备注 1024；标题去掉首尾空白后不能为空；密码只允许可打印 ASCII 0x20–0x7E 或为空；其余字段必须是合法 UTF-8。支持中文等 UTF-8 字段。编辑时保留记录 ID，保存时显式提交当前 `favorite`。
- **删除**：确认对话框的默认按钮和回车键都是“取消”；确认后调用 `delete` 并刷新列表。
- **密码生成器**：使用系统安全随机源 `secrets`；长度 8–64，默认 20；默认包含大写、小写、数字，符号默认关闭；至少选择一类字符，每类至少出现一次，只生成非空白可打印 ASCII；更改选项后自动重新生成；结果默认掩码显示，可以临时显示或复制到剪贴板，断开、会话结束或退出时尝试清空剪贴板。
- **加密备份下载**：调用 `backup_begin` 后按顺序调用 `backup_chunk`（每块最多 768 字节，标准 Base64），按原始字节顺序写入 `.pmsv` 二进制文件，并显示块进度。先写临时文件再原子替换，失败或取消不会留下半截文件，也不会破坏已有目标文件。备份是设备加密后的数据，本工具不解析明文，不保存明文密码。
- **恢复上传**：选择本地 `.pmsv` 后，先在本地校验备份结构（超级块和槽头 magic、版本、CRC、`data_end`、长度与声明大小），显示文件大小、记录条数、槽 generation 和影响摘要。需要在确认对话框中明确勾选“整体替换”（默认不勾选，取消或关闭是安全默认）。确认后在后台线程依次执行 `restore_begin`、`restore_chunk`（每块解码后不超过 768 字节，偏移严格递增）、`restore_commit`。提交成功后设备会锁定并关闭管理会话，客户端把随后的断连或超时视为预期，界面提示“恢复完成”，并提醒回设备使用创建该备份时的原主密码解锁、再重新开启“PC 串口管理”。提交前失败或取消会尽力发送 `restore_abort` 并提示原保险库未被替换；提交阶段失败或结果不确定时也会尽力发送 `restore_abort`，并明确提示结果未确认。工具不读取、不保存、不发送主密码，主密码只在设备上输入。
- **CSV 导入**：选择本地 CSV（RFC4180、UTF-8，可带 BOM；首行是表头，支持 title/name/标题、username/账号、password/密码、url/网址、tags/标签、notes/备注、favorite/收藏 等常见列名）。解析后显示列映射，可以手工调整，同一列不能映射到多个字段，标题必填。本地预览逐行给出影响：无效行（必填缺失、超长、密码不是可打印 ASCII 等）和冲突行（与设备现有记录或 CSV 中先前行同“标题+账号”）；密码列只显示“空/已填写（N 个字符）”，不显示明文。确认并点击“开始导入”后才逐条 `save`，逐行报告成功、失败及原因。默认跳过冲突行；可以勾选“覆盖更新设备上同标题+账号的已有记录（保留记录 ID 与原有收藏状态）”，此时对该行用已有记录的 ID 和原 `favorite` 显式保存。无效行和同批次重复行永不上传，未确认前不修改设备数据。
- **错误与会话结束**：固件错误码（`invalid_argument`、`not_found`、`locked`、`full`、`invalid_password`、`corrupt`、`crypto`、`io`、`format`、`management_closed`、`not_supported`、`internal`）都映射为中文说明，设备返回的 `message` 不透传显示。遇到 `locked`、`management_closed`、请求超时或串口断开等会话终止情况时，立即清空本地缓存（记录摘要、详情、临时显示的密码、生成器结果、CSV 预览和导入计划、剪贴板），并提示“会话已结束，请回设备重新解锁并从菜单开启管理”。

## 安全边界

- 只提供管理会话内的操作：`hello`、`ping`、`list`、`get`、`save`、`delete`、`backup_*`、`restore_*`。界面上没有解锁、创建库、修改主密码、清除库或开启管理的按钮或命令。
- 主密码只在设备上输入，工具从不读取、写出、缓存或记录主密码。
- 不使用真实密码做测试，代码和测试不含任何真实凭据；不写包含密码、主密码或设备返回 `message` 的日志、异常信息或临时文件。
- 所有密码和临时明文只保存在进程内存中；断开、会话结束、关闭窗口或异常退出时清空相关变量和表单。
- 备份文件是设备加密后的 `.pmsv`，工具只按字节搬运，下载不会产生明文文件。
- 工具只能做设备当前管理会话允许的操作；设备锁定时停止响应，工具超时后结束会话。

## 协议与数据格式

- 串口：UART0，115200 8N1，每行一个 UTF-8 JSON 对象以换行符结束；启动日志等非 JSON 行忽略。
- 请求：`{"id": <整数或记录ID>, "cmd": "...", ...}`；响应：`{"id": 同 id, "ok": true, "data": {...}}` 或 `{"id": 同 id, "ok": false, "error": "<代码>", "message": "..."}`。
- `get`、`delete` 的顶层 `id` 是记录 ID（32 位小写十六进制字符串），固件原样回显；`get`、`save` 成功时 `data` 直接是记录对象，同时兼容 `data.record` 包装。
- `list` 返回 `total`、`offset`、`limit`、`records`；摘要中的 `id` 是记录 id，`updated` 用于显示排序序号，`corrupt=true` 时标题和账号为空；分页偏移是已取条数。
- 备份文件 `.pmsv` 的大小范围是 192..913536 字节（128 字节超级块加已提交槽数据）；本地校验 `PMSB0001`、`PMSLOT01` magic、版本、CRC32 和 generation 一致性，用于恢复前预览。
- CSV 同样限制最大 16 MiB，拒绝 GBK、ANSI、UTF-16 编码。

## 目录结构

```
tools/pc/
  main.py          程序入口（python tools/pc/main.py）
  pm_protocol.py   Transport 抽象（SerialTransport / FakeTransport）与 ProtocolClient
  pm_model.py      校验、生成器、CSV 解析/映射/导入计划、备份本地检查与影响摘要
  pm_gui.py        Tkinter 中文界面
  README.md        本文件
tests/pc/
  pc_test_support.py  FakeDevice 内存模拟设备与合成备份
  test_model.py       校验/生成器/CSV/备份本地处理单测
  test_protocol.py    协议客户端单测（不打开真实串口）
  test_gui_smoke.py   Tk 界面启动与基本流程 smoke（无图形环境时跳过）
```

## 主机侧测试

在仓库根目录执行：

```bat
python -m unittest discover -s tests\pc -p "test_*.py" -v
python -m compileall -q tools\pc tests\pc
```

单测全部使用 `FakeTransport` 或 `FakeDevice` 内存模拟，不打开真实串口，不使用开发板，不烧录，不擦写 eFuse，不使用真实密码。`test_protocol.py` 里的 `SerialTransportOpenOrderTests` 只验证 `SerialTransport.open()` 在打开串口前设置 DTR/RTS 的顺序。

## 使用约束

- 只支持中文界面；日期和时间字段直接显示设备返回的 `updated`、`created` 序号值。
- 不实现自动重连和自动选择串口，这是有意的设计。
- 恢复提交后的“结果未确认”情形需要用户回设备确认。
- 设备端实际串口引脚、驱动和连接稳定性以所选板卡的硬件为准。
