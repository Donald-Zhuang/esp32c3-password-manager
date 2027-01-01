# -*- coding: utf-8 -*-
"""Tkinter 界面 smoke（主机侧，无真实串口、无真实密码）。

仅在 Tkinter 可用且有图形环境时运行，否则自动跳过。
所有对话框（messagebox）都被替换为记录器，不会阻塞测试。
"""
from __future__ import annotations

import threading
import time
import unittest
from unittest import mock

from pc_test_support import FakeDevice, pm_protocol  # noqa: F401  (同时把 tools/pc 加入 sys.path)

try:
    import tkinter as tk
except Exception as exc:  # pragma: no cover - 取决于运行环境
    tk = None
    _TK_IMPORT_ERROR = str(exc)
else:
    _TK_IMPORT_ERROR = ""

try:
    import pm_gui
except Exception as exc:  # pragma: no cover
    pm_gui = None
    _GUI_IMPORT_ERROR = "%s: %s" % (type(exc).__name__, exc)
else:
    _GUI_IMPORT_ERROR = ""


@unittest.skipIf(tk is None or pm_gui is None, "Tkinter 或界面模块不可用：%s %s" % (_TK_IMPORT_ERROR, _GUI_IMPORT_ERROR))
class GuiSmokeTest(unittest.TestCase):
    TEST_PASSWORD = "Demo-Password-01"

    def setUp(self):
        if tk is None or pm_gui is None:
            self.skipTest("Tkinter 不可用")
        self.root = None
        self.app = None
        self.patchers = []
        self.messages = []
        try:
            self.root = tk.Tk()
        except Exception as exc:
            self.skipTest("没有可用的图形环境：%s" % exc)
        self.root.withdraw()
        for name in ("showinfo", "showerror", "showwarning"):
            patcher = mock.patch.object(pm_gui.messagebox, name, side_effect=self._recorder(name))
            patcher.start()
            self.patchers.append(patcher)
        self.device = FakeDevice(records=[
            {"title": "示例邮箱", "username": "demo@example.test", "password": self.TEST_PASSWORD,
             "url": "https://example.test", "tags": "测试,邮箱", "notes": "合成测试数据", "favorite": True},
            {"title": "示例论坛", "username": "tester", "password": ""},
            {"title": "Git 演示", "username": "git-user", "password": "DemoOnly-123"},
        ], capacity_total=1048576)
        self.created = []
        self.app = pm_gui.PasswordManagerApp(
            self.root, transport_factory=self._factory, port_lister=self._list_ports)
        self.root.update()

    def tearDown(self):
        app = self.app
        if app is not None and not getattr(app, "_closing", True):
            try:
                app._on_close()
            except Exception:
                pass
        if self.root is not None:
            try:
                self.root.destroy()
            except Exception:
                pass
        for patcher in self.patchers:
            patcher.stop()

    # ------------------------------------------------------------ 辅助
    def _recorder(self, name):
        def record(*args, **kwargs):
            title = args[0] if len(args) > 0 else ""
            message = args[1] if len(args) > 1 else ""
            self.messages.append((name, str(title), str(message)))
            return True
        return record

    def _list_ports(self):
        return [("COM9", "模拟设备 A"), ("COM10", "")]

    def _factory(self, port):
        if port != "COM9":
            raise AssertionError("测试中只允许连接模拟端口 COM9：%r" % (port,))
        transport = pm_protocol.FakeTransport(responder=self.device.handle)
        self.device.transport = transport
        self.created.append(transport)
        return transport

    def _pump(self, timeout=8.0, until=None):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.root.update()
            if until is not None and until():
                return True
            time.sleep(0.005)
        self.root.update()
        return bool(until()) if until is not None else True

    def _connect(self):
        app = self.app
        values = tuple(app.port_combo["values"])
        self.assertEqual(len(values), 2)
        app.port_var.set(values[0])
        app._connect()
        self.assertTrue(self._pump(10.0, lambda: app.client is not None and app._list_loaded and app._busy_kind is None),
                        "连接与列表加载未在超时内完成；消息=%r" % (self.messages,))

    def _select_title(self, title):
        app = self.app
        self.root.update()
        target = None
        for iid, rec in app._iid_map.items():
            if rec.get("title") == title:
                target = iid
        self.assertIsNotNone(target, "列表中找不到记录：%s" % title)
        app.records_tree.selection_set(target)
        self.root.update()
        self.assertTrue(self._pump(8.0, lambda: (
            app._busy_kind is None and app._pending_select is None
            and app._detail_record is not None and app._detail_record.get("title") == title)),
            "详情加载未完成；消息=%r" % (self.messages,))

    # ------------------------------------------------------------ 测试
    def test_01_startup_never_auto_selects_port(self):
        app = self.app
        values = tuple(app.port_combo["values"])
        self.assertEqual(len(values), 2)
        self.assertTrue(values[0].startswith("COM9"))
        self.assertEqual(app.port_var.get(), "")          # 绝不自动选中
        self.assertEqual(self.device.calls, [])               # 不发送任何命令
        self.assertEqual(self.created, [])                    # 不打开任何串口
        self.assertIsNone(app.client)
        self.assertEqual(app.records_info_var.get(), "记录：— ｜ 容量：—")
        self.assertIn("绝不自动选择或自动连接", app.port_hint_var.get())
        # 生成器默认值：20 位、大写/小写/数字开启、符号关闭、默认掩码
        pwd = app._gen_password
        self.assertEqual(len(pwd), 20)
        self.assertTrue(any(c.isupper() for c in pwd))
        self.assertTrue(any(c.islower() for c in pwd))
        self.assertTrue(any(c.isdigit() for c in pwd))
        self.assertTrue(all(0x21 <= ord(c) <= 0x7E for c in pwd))
        self.assertEqual(app.gen_result_entry.cget("show"), "•")
        self.assertFalse(app.gen_show_var.get())

    def test_02_connect_list_search_detail_mask_generator_disconnect(self):
        app = self.app
        self._connect()
        self.assertEqual(len(self.created), 1)
        self.assertEqual(self.created[0].open_count, 1)
        self.assertEqual(self.device.calls[0], "hello")
        # 分页加载全部摘要，按 updated 降序
        self.assertEqual(len(app._summaries), 3)
        self.assertNotIn("password", app._summaries[0])
        titles = [app.records_tree.item(iid, "values")[1] for iid in app.records_tree.get_children()]
        self.assertEqual(titles, ["Git 演示", "示例论坛", "示例邮箱"])
        info = app.records_info_var.get()
        self.assertIn("记录：3 条", info)
        self.assertIn("已用", info)
        self.assertIn("1.00 MB", info)
        self.assertIn("容量", app.device_info_var.get())
        # 搜索过滤（标题/账号，不区分大小写）
        app.search_var.set("git")
        app._render_list()
        self.assertEqual([app.records_tree.item(i, "values")[1] for i in app.records_tree.get_children()], ["Git 演示"])
        app.search_var.set("DEMO@EXAMPLE")
        app._render_list()
        self.assertEqual([app.records_tree.item(i, "values")[1] for i in app.records_tree.get_children()], ["示例邮箱"])
        app.search_var.set("")
        app._render_list()
        self.assertEqual(len(app.records_tree.get_children()), 3)
        # 详情：密码默认掩码，缓存不含密码
        self._select_title("示例邮箱")
        self.assertEqual(app.detail_vars["title"].get(), "示例邮箱")
        self.assertEqual(app.detail_vars["username"].get(), "demo@example.test")
        self.assertEqual(app.detail_vars["notes"].get(), "合成测试数据")
        self.assertEqual(app.detail_vars["password"].get(), pm_gui.MASK_TEXT)
        self.assertIsNone(app._detail_password)
        self.assertEqual(app._detail_record.get("password"), "")
        self.assertEqual(app.btn_show_pwd.cget("text"), "显示密码")
        self.assertNotIn(self.TEST_PASSWORD, " ".join(str(v.get()) for v in app.detail_vars.values()))
        # 临时显示密码
        app._toggle_password()
        self.assertTrue(self._pump(8.0, lambda: app._detail_password is not None and app._busy_kind is None))
        self.assertEqual(app._detail_password, self.TEST_PASSWORD)
        self.assertEqual(app.detail_vars["password"].get(), self.TEST_PASSWORD)
        self.assertEqual(app.btn_show_pwd.cget("text"), "隐藏密码")
        # 自动/手动遮回并清空内存
        app._auto_hide_password()
        self.assertIsNone(app._detail_password)
        self.assertEqual(app.detail_vars["password"].get(), pm_gui.MASK_TEXT)
        self.assertEqual(app.btn_show_pwd.cget("text"), "显示密码")
        # 生成器：改长度/选项自动重新生成
        app.gen_len_var.set("32")
        self.assertEqual(len(app._gen_password), 32)
        app.gen_upper_var.set(False)
        app.gen_lower_var.set(False)
        app.gen_digits_var.set(True)
        app.gen_symbols_var.set(False)
        app._generate_new_password()
        self.assertEqual(len(app._gen_password), 32)
        self.assertTrue(app._gen_password.isdigit())
        app.gen_digits_var.set(False)
        app._generate_new_password()
        self.assertEqual(app._gen_password, "")
        self.assertIn("至少", app.gen_status_var.get())
        app.gen_digits_var.set(True)
        app._generate_new_password()
        self.assertTrue(app._gen_password.isdigit())
        # 断开：清空列表/详情/生成结果，关闭串口
        app._disconnect()
        self.assertIsNone(app.client)
        self.assertEqual(app._summaries, [])
        self.assertIsNone(app._detail_record)
        self.assertIsNone(app._detail_password)
        self.assertEqual(app._gen_password, "")
        self.assertEqual(app.gen_result_var.get(), "")
        self.assertEqual(app.records_tree.get_children(), ())
        self.assertEqual(app.status_var.get(), "已断开")
        self.assertTrue(app.device_info_var.get().startswith("未连接"))
        self.assertGreaterEqual(self.created[0].close_count, 1)

    def test_03_session_end_clears_sensitive_state(self):
        app = self.app
        self._connect()
        self._select_title("示例邮箱")
        app._toggle_password()
        self.assertTrue(self._pump(8.0, lambda: app._detail_password is not None and app._busy_kind is None))
        self.messages.clear()
        self.device.locked_error = True   # 设备报告 locked：会话结束
        app._reload_records()
        self.assertTrue(self._pump(8.0, lambda: app.client is None and app._busy_kind is None))
        self.assertIsNone(app.client)
        self.assertEqual(app._summaries, [])
        self.assertEqual(app._record_total, 0)
        self.assertIsNone(app._detail_record)
        self.assertIsNone(app._detail_password)
        self.assertEqual(app.detail_vars["password"].get(), "—")
        self.assertEqual(app._gen_password, "")
        self.assertEqual(app.gen_result_var.get(), "")
        self.assertEqual(app.records_tree.get_children(), ())
        self.assertIn("会话已结束", app.gen_status_var.get())
        self.assertEqual(app.status_var.get(), "未连接（会话已结束）")
        self.assertTrue(app.device_info_var.get().startswith("未连接"))
        self.assertFalse(app._list_loaded)
        self.assertIsNone(app._csv_plan)
        errors = [m for m in self.messages if m[0] == "showerror"]
        self.assertTrue(errors, "应弹出会话结束提示；消息=%r" % (self.messages,))
        self.assertIn("会话已结束", errors[-1][2])
        self.assertIn("重新解锁", errors[-1][2])
        self.assertNotIn(self.TEST_PASSWORD, errors[-1][2])
        self.assertGreaterEqual(self.created[0].close_count, 1)

    def test_04_record_dialog_masks_password_and_close_releases(self):
        app = self.app
        dialog = pm_gui.RecordDialog(
            self.root, "新建记录",
            initial={"title": "中文标题", "username": "测试账号", "password": self.TEST_PASSWORD,
                     "url": "https://example.test", "tags": "标签", "notes": "中文备注", "favorite": True},
            on_generate=app._on_generate_in_dialog)
        self.root.update()
        self.assertEqual(dialog.var_title.get(), "中文标题")
        self.assertEqual(dialog.var_password.get(), self.TEST_PASSWORD)
        self.assertEqual(dialog.text_notes.get("1.0", "end-1c"), "中文备注")
        self.assertTrue(dialog.var_favorite.get())
        self.assertEqual(dialog.entry_password.cget("show"), "•")
        collected = dialog._collect()
        self.assertEqual(collected["title"], "中文标题")
        self.assertNotIn("id", collected)
        dialog._cancel()
        self.root.update()
        self.assertIsNone(dialog.result)
        self.assertEqual(dialog.var_password.get(), "")
        # 连接后关闭窗口：取消任务、关闭串口并销毁窗口
        self._connect()
        app._on_close()
        self.assertTrue(app._closing)
        self.assertIsNone(app.client)
        self.assertEqual(app._summaries, [])
        self.assertGreaterEqual(self.created[0].close_count, 1)
        alive = [t.name for t in threading.enumerate() if t.name.startswith("pm-worker-") and t.is_alive()]
        self.assertEqual(alive, [])


if __name__ == "__main__":
    unittest.main()
