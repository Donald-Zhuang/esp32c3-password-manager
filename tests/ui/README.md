# 旧版自绘 UI 主机桩（tests/ui）

本目录只测试旧版自绘界面，即 `firmware/main/ui/ui.c`、`firmware/main/gfx/gfx.c` 与 `firmware/main/fonts/fonts.c`，不代表当前 LVGL 界面。正式界面在 `firmware/main/ui_lvgl/`，没有对应主机桩；本目录的截图和断言都不反映两块板上的实际 LVGL 布局。

工具不依赖 ESP-IDF 或硬件：用最小桩替代 FreeRTOS、app、vault、BLE、板级显示和按键驱动，直接编译真实的旧版 UI 源文件，把 160×80 RGB565 帧缓冲导出为 PNG，并通过脚本注入按键、时间和桩状态来检查页面与交互流程。它只覆盖共用的 160×80 逻辑画布，不区分具体板卡。

## 目录

| 文件 | 说明 |
|---|---|
| `harness.c` | 最小 C 运行时（memcpy、strlen、vsnprintf、malloc 等，不依赖 CRT）+ `app_*`、`vault_*`、`ble_hid_*`、显示 `display_init/display_flush/display_wait_flush`、`keys_*` 桩 + 导出给驱动的 `harness_*` 接口；通过 `#include "ui.c"` 访问静态状态 |
| `stub/` | 替代头文件：`board_config.h`（只定义 `BOARD_UI_WIDTH`、`BOARD_UI_HEIGHT` 为 160×80）、`freertos/FreeRTOS.h`、`freertos/task.h`、`esp_err.h`、`esp_log.h`、`esp_random.h`、`esp_timer.h` 以及 `stdint.h`、`string.h` 等最小声明，供 `-nostdinc` 编译使用 |
| `build.ps1` | 调 MinGW gcc 和 ld 编译链接 `ui_harness.dll`（32 位） |
| `drive.ps1` | 32 位 Windows PowerShell 通过 C# `DllImport` 加载 DLL，按脚本逐行执行命令 |
| `drive.py` | Python 驱动：`run([...])` 执行脚本命令，把 `.raw`（160×80 RGB565）转成 4 倍放大 PNG；提供 `K()`、`S()`、`Shot()` 与键值常量 |
| `smoke.py` | 示例场景：锁定页 → 解锁 → 四个顶层标签 → 详情信息与操作 → 长按返回 |
| `regress_02084.py` | 屏幕键盘左右边界循环（首行 10 列、第二行 9 列）；从 `dbg` 的 `send_act=` 断言发送确认页选中的动作与实际开始发送的动作一致 |
| `regress_clear_creds.py` | “清空凭据”回归：危险确认默认取消并保留记录；确认后清空并回首页全部标签，提示已清空全部凭据；长按锁定后原主密码仍可解锁空库；空库再次操作只提示没有可清空的凭据，不弹框 |
| `regress_cyclic_nav.py` | 首页标签、全部列表、主菜单、详情操作、表单、生成器、键盘行、蓝牙菜单/设备/操作、管理入口、设置与自动锁定、发送确认、锁定焦点共 12 组首尾循环 |
| `regress_03316.py` | 清除入口迁移与错误码显示回归：锁定页长按不进入清除；菜单含“清除保险库”且循环；说明页和最终确认取消后回菜单并保留原选中项；两级确认后清空回欢迎页且凭据为 0；注入错误码 0x102 时消息页显示错误码与阶段 |
| `shots/` | 主机模拟得到的代表截图（4 倍最近邻放大） |

## 环境要求

- Windows。脚本通过 32 位 Windows PowerShell（`%WINDIR%\SysWOW64\WindowsPowerShell\v1.0\powershell.exe`）加载 32 位 DLL。
- 32 位 MinGW `gcc`、`ld` 在 PATH 中（可使用 MinGW gcc 4.8.1）。`build.ps1` 通过 `gcc -print-file-name=include` 与 `gcc -print-libgcc-file-name` 自动定位头文件和 libgcc。
- Python 3 和 Pillow，仅 `drive.py` 转换 PNG 时需要。

## 运行

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests/ui/build.ps1
python tests/ui/smoke.py
```

- `build.ps1` 生成 `tests/ui/ui_harness.dll`。修改 `ui.c`、`gfx.c` 或 `fonts.c` 后需要重新运行。
- `smoke.py` 在 `tests/ui/shots/` 写出 `smoke_*.png`，并打印每步的 `scr=`、`tab=`、`dlg=`、`toast=` 与 `STAT` 行。
- 自写场景：`from drive import *` 后调用 `run([...])`。

命令表：

| 命令 | 作用 |
|---|---|
| `init` | 复位桩状态并启动 UI 任务（默认：已存在保险库、已锁定、4 条演示凭据，其中 1 条损坏） |
| `key <key> <type>` | 注入按键：key LEFT=0 RIGHT=1 UP=2 DOWN=3 CENTER=4；type SHORT=0 LONG=1 REPEAT=2 |
| `settle <ms>` | 推进虚时钟 ms 毫秒并运行 UI 轮询，覆盖自动锁、超时、toast、倒计时等时间逻辑 |
| `str <what> <text>` | 直接写入被测字段：0 锁定输入密码、1 表单标题、2 表单账号、3 表单密码、4 修改密码-当前、5 新密码、6 确认新密码、7 创建库主密码、8 再次输入 |
| `ble <what> <value>` | 设置桩状态：0 配对自动成功延迟毫秒、1 pair_downgrade_pending、2 pair_result、3 send_result、4 connected、5 vault_fault、6 unlocked、7 清空目标名、8 错误码、9 管理入口状态 |
| `shot <name>` | 把当前 160×80 帧缓冲存为 `shots/<name>.raw`，`drive.py` 会自动转成 PNG |
| `dbg` | 打印内部状态（scr、tab、dlg、toast、选中项、键盘、生成器、蓝牙、`send_act=` 等），不含明文密码和生成结果 |
| `stat` | 打印 flush 次数、保险库条数、compact 次数、当前屏幕/对话框/dirty |
| `opengen <origin>` | 直接打开生成器（0 菜单 / 1 表单） |
| `render` | 立即重绘当前屏，调试用 |
| `title <i>` | 打印第 i 条记录标题 |

## 走查场景

- **认证、建库、清库**：欢迎页、设置主密码两步加不可恢复警告、创建后锁定提示、解锁成功；解锁失败后的等待秒数（`app_unlock_wait_remaining_s` 桩显示“请等待 N 秒后再试。”）；错误页长按中键进入清库入口，经过一级确认（默认取消）和二级最终确认（默认取消），取消回错误页，继续则清库成功回欢迎页并提示；随后重新建库、锁定、解锁进入首页。锁定页不提供清除入口，清除入口在解锁后的菜单中。
- **首页四个标签**：全部（2 行滚动，损坏记录显示占位）、收藏（只列收藏项）、搜索（ASCII 查询，匹配标题/账号/网址/标签，2 行滚动）、菜单（8 项：新建凭据、密码生成器、蓝牙键盘、管理入口、设置、清空凭据、清除保险库、锁定）。
- **详情**：信息页 3 行滚动（标题、账号、密码掩码、网址、标签、收藏、备注）；显示密码 10 秒后自动遮回，任意按键先遮回；操作页 7 项顺序与执行（三种发送动作、显示/隐藏、编辑、收藏/取消收藏、删除及默认取消的确认）。
- **表单与键盘**：新建与编辑、标题必填提示、非 ASCII 锁定字段只读提示、生成密码回填；键盘字母页、数字符号页、符号页、大小写切换、删除/空格/切页/符号/完成/取消，密码字段的“显示”临时显示 10 秒，主密码键盘没有显示键，长按放弃编辑；保存后回详情。
- **生成器**：长度 8–64（左右键 ±1 并重新生成）、四类开关（至少保留一类）、重新生成、结果行显隐与 10 秒遮回、从菜单进入（发送密码…、保存为新凭据、返回）与从表单进入（使用此密码、返回）。
- **蓝牙**：蓝牙菜单、已绑定设备列表（2 行）、设备操作页（设为当前、重新连接、删除绑定）、删除绑定确认默认取消；配对新设备提示默认取消、配对等待页（6 位配对码如 `482 913`、120 秒倒计时、中键取消）、降级确认默认取消、配对结果页（成功、超时、取消、失败）、发送前确认默认取消、发送进度页（进度随 step/total，中键取消）、发送结果页（完成、已取消、失败、返回原位）。
- **管理入口**：入口确认默认取消、PC 管理已开启状态页与关闭确认默认取消、Wi-Fi 管理第一页（SSID、口令、IP、剩余空闲秒，3 行滚动）与第二页关闭确认默认取消、左右切页、长按锁定、app 侧启停后状态同步回菜单。
- **设置**：自动锁定 5 档（30/60/120/300/600，中键调用 `app_set_lock_timeout_s`）、键盘布局 English (US)、修改主密码四步（验证当前、新密码、确认、警告默认返回修改；成功、失败、等待、AUTH、LOCKED、INVALID 消息）、整理存储（确认默认取消，进度，`vault_compact`，回收空间结果页）、关于（固件版本、设备短标识、键盘布局）。
- **全局**：进度页阻塞并忽略按键；中键长按锁定并清空敏感状态；自动锁超时由桩 `app_tick` 触发后回到锁定页；页面空闲时不重绘（`dirty=0` 时 flush 计数不增加）。
- **清空凭据**：菜单“清空凭据”默认取消，确认后凭据清空并回首页全部标签，保留主密码可解锁空库，空库提示不弹框；`harness.c` 提供 `vault_clear_records()` 桩。
- **统一首尾循环**：`harness.c` 的 `dbg` 导出 `all_sel`、`fav_sel`、`result_sel`、`target_act_sel`、`setup_warn_sel`、`pw_warn_sel`、`reset_sel`、`fault_sel` 等选中索引，不含明文。文本滚动（详情、Wi-Fi 信息）和生成器长度范围保留边界，不参与循环。
- **错误码与阶段**：`harness.c` 提供 `app_mgmt_last_error_stage()` 桩、`ble 8 <err>` 和 `ble 9 1|0` 注入以及 `msg_title`、`msg_body`、`msg_code` 导出，不含明文。

## 限制与边界

- 桩只覆盖旧 UI 状态机与真实 gfx、字库的 160×80 渲染，不验证板级真实屏幕时序和缩放、按键驱动消抖与 700 ms 长按（`KEY_LONG_MS`）、Flash 写入耗时、看门狗、真实 BLE 配对与发送时序、app 管理入口启停和 Wi-Fi 信息刷新。
- `vault_fault` 错误页没有在主机上单独截图，桩的 fault 入口与正常解锁路径耦合，主要在源码层检查。
- 生成器结果行在列表宽度下过长时会被 `gfx_text_fit` 截断加省略号，这是设计预期，发送和编辑动作仍使用完整结果。
- 运行依赖 `ui.c` 的静态内部变量名（`harness.c` 通过 `#include "ui.c"` 访问），改动 `ui.c` 内部状态命名时需要同步调整 harness 中的引用。
- 截图是 160×80 主机模拟，不代表真实板卡的显示效果，也不代表 LVGL 界面。
- 当前正式固件使用 LVGL 9.2.2 原生分辨率界面。新增功能或页面不会自动出现在本目录的回归中；需要验证正式界面时按 `firmware/main/ui_lvgl/README.md` 的清单在两块板上走查。

## 代表截图（shots/）

`01_lock` 锁定页、`02_home_all` 全部列表、`04_home_fav` 收藏、`05_home_search` 搜索、`06_home_menu` 菜单、`clear_creds_confirm` 清空凭据确认、`clear_creds_done` 清空完成、`08_detail_info` 详情信息、`09_detail_act` 详情操作、`13_reveal` 显示密码、`15_form_new` 新建表单、`16_kb_title` 标题键盘、`20_gen` 生成器、`22_gen_reveal` 生成结果显示、`31_bt_targets` 已绑定设备、`36_pair_wait` 配对等待、`38_pair_result_success` 配对成功、`41_send_confirm` 发送前确认、`43_send_progress` 发送进度、`44_send_result` 发送结果、`60_mgmt_entry` 管理入口、`62_mgmt_pc` PC 管理已开启、`66_mgmt_wifi_info` Wi-Fi 接入信息、`67_mgmt_wifi_close_page` Wi-Fi 关闭管理页、`70_settings` 设置、`71_set_autolock` 自动锁定选项、`75_set_pw_step0` 修改主密码验证当前、`77_pw_verify_fail_wait` 改密验证失败等待、`80_pw_changed` 主密码已更新、`82_storage` 存储信息、`85_about` 关于、`90_kb_alpha` 键盘字母页、`91_kb_sym1` 键盘数字符号页、`93_kb_typed` 键盘输入中、`97_after_save` 保存后详情、`lock_no_clear` 锁定页无清除入口、`menu_clear_vault` 菜单含清除保险库、`mgmt_error_code` 管理开启失败错误码与阶段、`100_reset_intro` 清库入口、`102_reset_final_dlg` 最终确认、`106_setup_warn` 创建库不可恢复警告、`108_unlocked_new` 重建后解锁首页，以及 `smoke_*` 示例场景截图。
