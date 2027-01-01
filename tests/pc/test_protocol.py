# -*- coding: utf-8 -*-
"""pm_protocol 主机侧单测：JSON 行协议、分页、记录 CRUD、备份下载与恢复上传、断连与错误处理。

全部通过 FakeTransport / FakeDevice 在内存中模拟设备，不访问任何真实串口，不使用真实密码。
"""
from __future__ import annotations

import base64
import json
import os
import sys
import tempfile
import threading
import unittest
from pathlib import Path

TEST_DIR = Path(__file__).resolve().parent
PC_DIR = TEST_DIR.parents[1] / "tools" / "pc"
for _p in (str(PC_DIR), str(TEST_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import pm_model  # noqa: E402
import pm_protocol  # noqa: E402
from pm_protocol import (  # noqa: E402
    ConnectionLostError, FakeTransport, OperationCancelled, PMError, ProtocolClient, ProtocolError,
    RestoreCommitUncertain, SessionEndedError, TransportError, friendly_error, list_serial_ports,
    validate_hello,
)
from pc_test_support import FakeDevice, make_client, make_fake_backup  # noqa: E402

FAKE_PASS_1 = "Test-Pass-01"
FAKE_PASS_2 = "Test-Pass-02"
FAKE_PASS_3 = "Test-Pass-03"


def opened_client(responder, timeout=0.4):
    """打开一个 FakeTransport 并包成 ProtocolClient（用于脚本化异常响应测试）。"""
    transport = FakeTransport(responder=responder)
    transport.open()
    client = ProtocolClient(transport, request_timeout=timeout, chunk_timeout=timeout)
    return client, transport


def ok(rid, data):
    return {"id": rid, "ok": True, "data": data}


class HelloAndPortTests(unittest.TestCase):
    def test_list_serial_ports_never_opens_ports(self):
        ports = list_serial_ports()
        self.assertIsInstance(ports, list)
        for item in ports:
            # 每项为 (设备名, 描述) 二元组；只列举不打开，不触发自动连接
            self.assertEqual(len(item), 2)
            self.assertIsInstance(item[0], str)
            self.assertIsInstance(item[1], str)

    def test_no_auto_connect_until_connect_serial(self):
        device = FakeDevice()
        client = make_client(device)
        self.assertFalse(client.is_open)
        with self.assertRaises(ConnectionLostError):
            client.ping()
        self.assertEqual(device.calls, [])     # 未连接时不会暗中发送任何命令
        self.assertEqual(device.transport.open_count, 0)

    def test_connect_with_boot_log_noise(self):
        device = FakeDevice()
        boot = ["ESP-ROM:esp32c3-api1-20210207\r\n", "Build:Feb  7 2021\n", "\n", "PMS boot banner\r\n"]
        client = make_client(device, boot_lines=boot)
        info = client.connect_serial()
        self.assertEqual(info["protocol"], 1)
        self.assertEqual(device.calls, ["hello"])       # 第一条命令就是 hello
        self.assertTrue(client.is_open)
        self.assertEqual(client.transport.open_count, 1)
        self.assertEqual(client.ignored_lines, 3)   # 纯空白行直接跳过，不计入 ignored_lines
        # hello_info 带容量字段（字节），可被模型读取
        cap = pm_model.extract_capacity(info)
        self.assertEqual(cap["total"], device.capacity_total)
        self.assertEqual(cap["used"], device.capacity()["capacity_used"])
        text = pm_protocol.format_hello_info(info)
        for needle in ("test-fw-0.1", "TEST-DEVICE-0001", "串口", "42"):
            self.assertIn(needle, text)
        # 重复连接同一个已打开的客户端会被拒绝
        with self.assertRaises(PMError):
            client.connect_serial()
        pong = client.ping()
        self.assertEqual(pong, {"pong": True})
        client.close()
        client.close()  # 幂等
        self.assertFalse(client.is_open)
        self.assertEqual(client.transport.close_count, 1)

    def test_hello_rejects_non_management_modes_and_closes(self):
        # 多余的非 JSON 行/字符串/不匹配 id 会在响应前被忽略
        def responder(request):
            return [
                "random log line\n",
                '{"id": 999, "ok": true, "data": {"protocol": 1, "mode": "serial"}}\n',
                "not json {\n",
                '{"id": 1, "ok": true, "data": "not-an-object"}\n',
            ]

        client, transport = opened_client(responder)
        with self.assertRaises(PMError) as ctx:
            client.request("hello")
        self.assertIn("格式异常", str(ctx.exception))
        self.assertEqual(client.ignored_lines, 3)
        self.assertTrue(client.is_open)   # 仅格式异常，不终止会话

    def test_validate_hello_rules(self):
        with self.assertRaises(PMError) as ctx:
            validate_hello({"protocol": 2, "mode": "serial"})
        self.assertEqual(ctx.exception.code, "not_supported")
        self.assertFalse(ctx.exception.terminates_session)
        with self.assertRaises(PMError) as ctx:
            validate_hello({"protocol": 1, "mode": "web"})
        self.assertIn("PC 串口管理", str(ctx.exception))
        self.assertIn("web", str(ctx.exception))
        validate_hello({"protocol": 1, "mode": "serial"})   # 不抛异常

    def test_connect_serial_closed_on_hello_failure(self):
        def responder(request):
            return {"id": request["id"], "ok": True, "data": {"protocol": 1, "mode": "web"}}

        transport = FakeTransport(responder=responder)   # 未打开：由 connect_serial 自己打开
        client = ProtocolClient(transport, request_timeout=0.4, chunk_timeout=0.4)
        with self.assertRaises(PMError):
            client.connect_serial()
        self.assertFalse(client.is_open)
        self.assertEqual(transport.close_count, 1)
        self.assertIsNone(client.hello_info)

    def test_connect_serial_open_failure(self):
        class FailOpen(FakeTransport):
            def open(self):
                raise TransportError("模拟：串口被占用")

        transport = FailOpen()
        client = ProtocolClient(transport, request_timeout=0.3)
        with self.assertRaises(TransportError) as ctx:
            client.connect_serial()
        self.assertIn("串口被占用", str(ctx.exception))
        self.assertFalse(client.is_open)
        self.assertEqual(transport.open_count, 0)

    def test_connect_timeout_when_management_off(self):
        device = FakeDevice(mode="web")   # 未开启 PC 串口管理：设备丢弃输入
        client = make_client(device, request_timeout=0.25)
        with self.assertRaises(SessionEndedError) as ctx:
            client.connect_serial()
        self.assertEqual(ctx.exception.code, "timeout")
        self.assertIn("未开启", str(ctx.exception))
        self.assertFalse(client.is_open)


class RequestFramingTests(unittest.TestCase):
    def test_request_bytes_are_single_utf8_json_line(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        rec = {"title": "中文站点", "username": "账号甲", "password": FAKE_PASS_1, "favorite": False}
        saved = client.save_record(rec)
        self.assertEqual(saved["title"], "中文站点")
        self.assertEqual(len(device.saved), 1)
        raw_lines = device.transport.raw_writes
        self.assertEqual(len(raw_lines), 2)              # hello + save
        for raw in raw_lines:
            self.assertNotIn(b"\n", raw)                # write_line 自行追加换行，负载内不能有换行
            self.assertNotIn(b"\r", raw)
            decoded = raw.decode("utf-8")
            self.assertIn("中文", decoded) if "保存" in decoded or "中文站点" in decoded else None
            request = json.loads(decoded)
            self.assertIn("id", request)
            self.assertIn("cmd", request)
        save_req = json.loads(raw_lines[1].decode("utf-8"))
        self.assertEqual(save_req["cmd"], "save")
        self.assertEqual(save_req["record"]["title"], "中文站点")
        self.assertEqual(save_req["record"]["password"], FAKE_PASS_1)
        ids = [json.loads(raw.decode("utf-8"))["id"] for raw in raw_lines]
        self.assertEqual(ids, [1, 2])
        self.assertEqual(len(set(ids)), 2)

    def test_ignores_log_lines_between_request_and_response(self):
        calls = {"n": 0}

        def responder(request):
            calls["n"] += 1
            if request["cmd"] == "hello":
                return {"id": request["id"], "ok": True, "data": {"protocol": 1, "mode": "serial", "fw": "t"}}
            return [
                "I (1234) wifi: some log noise\n",
                "\n",
                '{"id": 9999, "ok": true, "data": {}}\n',
                '[1, 2, 3]\n',
                "plain text\r\n",
                {"id": request["id"], "ok": True, "data": {"pong": True}},
            ]

        transport = FakeTransport(responder=responder)
        client = ProtocolClient(transport, request_timeout=0.4, chunk_timeout=0.4)
        client.connect_serial()
        self.assertEqual(client.ping(), {"pong": True})
        self.assertEqual(client.ignored_lines, 4)
        self.assertEqual(calls["n"], 2)
        # 非 UTF-8 字节行同样被忽略
        transport._push(b"\xff\xfe\x00\r\n")
        self.assertEqual(client.ping(), {"pong": True})
        self.assertEqual(client.ignored_lines, 9)   # 第一次 ping 4 行 + 第二个响应前 4 行噪声 + 1 行非 UTF-8

    def test_request_validation_errors_do_not_send(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        before = len(device.transport.writes)
        with self.assertRaises(ValueError):
            client.request("")
        with self.assertRaises(TypeError):
            client.request("ping", ["x"])
        with self.assertRaises(PMError):
            client.request("ping", {"bad": object()})     # 无法序列化
        # 值里的换行经 JSON 转义后仍是单行请求（不会破坏行协议）
        self.assertEqual(client.request("ping", {"text": "a\nb"}), {"pong": True})
        self.assertEqual(len(device.transport.writes), before + 1)

    def test_request_requires_open_transport(self):
        device = FakeDevice()
        client = make_client(device)
        with self.assertRaises(ConnectionLostError):
            client.request("ping")


class ErrorHandlingTests(unittest.TestCase):
    def test_all_known_error_codes_have_chinese_text(self):
        expected = ["invalid_argument", "not_found", "locked", "full", "invalid_password", "corrupt",
                    "crypto", "io", "format", "management_closed", "not_supported", "internal"]
        for code in expected:
            text = friendly_error(code)
            self.assertTrue(text, code)
            self.assertTrue(any("\u4e00" <= ch <= "\u9fff" for ch in text), (code, text))
        self.assertIn("未识别", friendly_error("something_new"))
        self.assertIn("参数无效", friendly_error("invalid_argument"))

    def test_protocol_error_keeps_session_open(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        device.fail_on["get"] = ("not_found", "没有这条记录")
        with self.assertRaises(ProtocolError) as ctx:
            client.get_record("deadbeef")
        self.assertEqual(ctx.exception.code, "not_found")
        self.assertIn("记录不存在", str(ctx.exception))
        self.assertEqual(ctx.exception.title, "操作失败")
        self.assertTrue(client.is_open)
        device.fail_on.clear()
        self.assertEqual(client.ping(), {"pong": True})

    def test_each_known_device_error_maps_to_chinese(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        codes = ["invalid_argument", "not_found", "full", "invalid_password", "corrupt", "crypto", "io",
                 "format", "not_supported", "internal"]
        for code in codes:
            device.fail_on["ping"] = (code, "raw device message")
            with self.assertRaises(ProtocolError) as ctx:
                client.ping()
            self.assertEqual(ctx.exception.code, code)
            self.assertIn(friendly_error(code), str(ctx.exception))
            self.assertNotIn("raw device message", str(ctx.exception))   # 不透传设备原始消息
            self.assertTrue(client.is_open, code)
        device.fail_on.clear()

    def test_locked_error_ends_session_and_clears(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        device.locked_error = True
        with self.assertRaises(SessionEndedError) as ctx:
            client.ping()
        self.assertEqual(ctx.exception.code, "locked")
        self.assertTrue(ctx.exception.terminates_session)
        self.assertIn("会话已结束", str(ctx.exception))
        self.assertIn("请回设备重新解锁", str(ctx.exception))
        self.assertFalse(client.is_open)
        self.assertEqual(device.transport.close_count, 1)
        with self.assertRaises(ConnectionLostError):
            client.ping()

    def test_management_closed_ends_session(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        device.fail_on["list"] = ("management_closed", "closed")
        with self.assertRaises(SessionEndedError) as ctx:
            client.list_records()
        self.assertEqual(ctx.exception.code, "management_closed")
        self.assertIn("会话已结束", str(ctx.exception))
        self.assertIn("PC 串口管理", str(ctx.exception))
        self.assertFalse(client.is_open)

    def test_timeout_ends_session_with_guidance(self):
        device = FakeDevice()
        client = make_client(device, request_timeout=0.25)
        client.connect_serial()
        device.drop_commands.add("ping")
        with self.assertRaises(SessionEndedError) as ctx:
            client.ping()
        self.assertEqual(ctx.exception.code, "timeout")
        self.assertIn("设备无响应", str(ctx.exception))
        self.assertIn("请回设备确认", str(ctx.exception))
        self.assertIn("PC 串口管理", str(ctx.exception))
        self.assertFalse(client.is_open)
        with self.assertRaises(ConnectionLostError):
            client.list_records()

    def test_device_locked_stops_responding(self):
        device = FakeDevice()
        client = make_client(device, request_timeout=0.25)
        client.connect_serial()
        device.locked = True    # 锁定后设备不再响应
        with self.assertRaises(SessionEndedError):
            client.ping()
        self.assertFalse(client.is_open)

    def test_unplug_mid_session(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        device.transport.simulate_disconnect()
        with self.assertRaises(ConnectionLostError) as ctx:
            client.ping()
        self.assertIn("串口连接已断开", str(ctx.exception))
        self.assertFalse(client.is_open)

    def test_transport_error_during_read(self):
        def responder(request):
            if request["cmd"] == "hello":
                return {"id": request["id"], "ok": True, "data": {"protocol": 1, "mode": "serial"}}
            raise TransportError("模拟：读取时 USB 被拔出")

        transport = FakeTransport(responder=responder)   # 未打开：由 connect_serial 自己打开
        client = ProtocolClient(transport, request_timeout=0.4, chunk_timeout=0.4)
        client.connect_serial()
        with self.assertRaises(ConnectionLostError) as ctx:
            client.ping()
        self.assertIn("串口连接已断开", str(ctx.exception))
        self.assertFalse(client.is_open)

    def test_device_ok_false_without_error_code(self):
        def responder(request):
            return {"id": request["id"], "ok": False}

        client, transport = opened_client(responder)
        with self.assertRaises(ProtocolError) as ctx:
            client.ping()
        self.assertEqual(ctx.exception.code, "internal")
        self.assertIn("设备内部错误", str(ctx.exception))


class RecordOperationTests(unittest.TestCase):
    def seeded_device(self):
        device = FakeDevice(capacity_total=65536)
        for i in range(7):
            device.add_record({"title": "站点%02d" % i, "username": "user%02d@example.test" % i,
                               "password": FAKE_PASS_1 + "-%02d" % i, "tags": "测试", "favorite": i % 2 == 0})
        return device

    def test_hello_carries_capacity(self):
        device = self.seeded_device()
        client = make_client(device)
        info = client.connect_serial()
        for key in ("capacity_used", "capacity_total", "capacity_free"):
            self.assertIn(key, info)
            self.assertIsInstance(info[key], int)
        self.assertEqual(info["capacity_total"], 65536)
        self.assertEqual(info["capacity_used"] + info["capacity_free"], 65536)
        cap = pm_model.extract_capacity(info)
        self.assertEqual(cap["used"], device.capacity()["capacity_used"])
        self.assertGreater(pm_model.format_bytes(cap["total"]).count("KB") + pm_model.format_bytes(cap["total"]).count("MB"), 0)

    def test_list_all_pages_with_server_page_cap(self):
        device = self.seeded_device()
        device.page_cap = 2           # 设备只愿给 2 条/页，客户端应继续翻页直到取完
        client = make_client(device)
        client.connect_serial()
        progress = []
        records = client.list_all_records(page_size=10, progress=lambda got, total: progress.append((got, total)))
        self.assertEqual(len(records), 7)
        self.assertEqual(len({r["id"] for r in records}), 7)
        for summary in records:
            self.assertEqual(set(summary), {"id", "title", "username", "favorite", "updated", "corrupt"})
            self.assertNotIn("password", summary)
        # 按最近修改降序（同 updated 时稳定）
        self.assertEqual([r["updated"] for r in records], [7, 6, 5, 4, 3, 2, 1])
        self.assertEqual(progress[-1], (7, 7))
        self.assertEqual(progress, [(2, 7), (4, 7), (6, 7), (7, 7)])
        self.assertEqual(device.calls.count("list"), 4)
        self.assertEqual(device.calls[0], "hello")

    def test_list_exact_multiple_and_empty(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        self.assertEqual(client.list_all_records(), [])
        self.assertEqual(device.calls.count("list"), 1)    # 空库只请求一页
        for i in range(4):
            device.add_record({"title": "记录%d" % i})
        records = client.list_all_records(page_size=2)
        self.assertEqual(len(records), 4)
        self.assertEqual(device.calls.count("list"), 1 + 2)  # 2 页正好取完，不多请求

    def test_list_records_preserves_extra_top_level_fields(self):
        device = self.seeded_device()
        client = make_client(device)
        client.connect_serial()
        page = client.list_records(offset=1, limit=3)
        self.assertEqual(page["total"], 7)
        self.assertEqual(page["offset"], 1)
        self.assertEqual(len(page["records"]), 3)
        self.assertEqual([r["updated"] for r in page["records"]], [6, 5, 4])
        for key in ("capacity_used", "capacity_total", "capacity_free"):
            self.assertEqual(page[key], device.capacity()[key])
        self.assertEqual(pm_model.extract_capacity(page)["total"], 65536)

    def test_list_argument_validation(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        for kwargs in ({"offset": -1}, {"offset": True}, {"limit": 0}, {"limit": 11}, {"limit": True}, {"limit": "5"}):
            with self.assertRaises(ValueError):
                client.list_records(**kwargs)
        self.assertEqual(device.calls, ["hello"])
        with self.assertRaises(ValueError):
            client.list_all_records(page_size=0)
        with self.assertRaises(ValueError):
            client.list_all_records(page_size=11)

    def test_list_all_cancel(self):
        device = self.seeded_device()
        client = make_client(device)
        client.connect_serial()
        event = threading.Event()
        event.set()
        with self.assertRaises(OperationCancelled):
            client.list_all_records(cancel_event=event)
        self.assertEqual(device.calls.count("list"), 0)
        # 加载一页后取消
        event2 = threading.Event()

        def progress(got, total):
            if got >= 2:
                event2.set()

        device.page_cap = 2
        with self.assertRaises(OperationCancelled):
            client.list_all_records(progress=progress, cancel_event=event2)
        self.assertEqual(device.calls.count("list"), 1)
        self.assertTrue(client.is_open)

    def test_list_malformed_responses(self):
        cases = [
            {"total": 3},                                  # 缺 records
            {"total": "x", "records": []},                 # total 非数字
            {"total": 5, "records": [{"id": "a"}], "limit": 1, "offset": 0},  # len(records)=1 不超
        ]
        client, transport = opened_client(lambda req: ok(req["id"], cases[0]))
        with self.assertRaises(PMError):
            client.list_records()
        client2, transport2 = opened_client(lambda req: ok(req["id"], cases[1]))
        with self.assertRaises(PMError):
            client2.list_records()
        # 设备返回超过请求 limit 的记录数
        client3, _ = opened_client(lambda req: ok(req["id"], {"total": 2, "offset": 0, "limit": 1,
                                                              "records": [{"id": "a"}, {"id": "b"}]}))
        with self.assertRaises(PMError) as ctx:
            client3.list_records(limit=1)
        self.assertIn("limit", str(ctx.exception))   # 设备返回条数超过请求上限，拒绝使用该页

    def test_corrupt_summary_normalized(self):
        device = self.seeded_device()
        device.corrupt_ids.add("00000001")
        client = make_client(device)
        client.connect_serial()
        page = client.list_records(0, 10)
        corrupt = [r for r in page["records"] if r["corrupt"]]
        self.assertEqual(len(corrupt), 1)
        self.assertEqual(corrupt[0]["title"], "")
        self.assertEqual(corrupt[0]["username"], "")
        with self.assertRaises(ProtocolError) as ctx:
            client.get_record(corrupt[0]["id"])
        self.assertEqual(ctx.exception.code, "corrupt")

    def test_get_record_and_not_found(self):
        device = self.seeded_device()
        device.records["00000002"]["notes"] = "第一行\n第二行，含中文与符号"
        device.records["00000002"]["url"] = "https://example.test/路径?q=1"
        client = make_client(device)
        client.connect_serial()
        rec = client.get_record("00000002")
        self.assertEqual(rec["id"], "00000002")
        self.assertEqual(rec["password"], FAKE_PASS_1 + "-01")
        self.assertEqual(rec["notes"], "第一行\n第二行，含中文与符号")
        self.assertEqual(rec["url"], "https://example.test/路径?q=1")
        for key in ("title", "username", "password", "url", "tags", "notes", "favorite", "created", "updated"):
            self.assertIn(key, rec)
        with self.assertRaises(ProtocolError) as ctx:
            client.get_record("ffffffff")
        self.assertEqual(ctx.exception.code, "not_found")
        with self.assertRaises(ValueError):
            client.get_record("")

    def test_get_malformed_record(self):
        client, _ = opened_client(lambda req: ok(req["id"], {"record": "oops"}))
        with self.assertRaises(PMError) as ctx:
            client.get_record("00000001")
        self.assertIn("格式异常", str(ctx.exception))

    def test_save_new_record_and_update_with_favorite(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        created = client.save_record({
            "title": "  新建站点  ", "username": "甲", "password": FAKE_PASS_1, "url": "https://example.test",
            "tags": "工作,测试", "notes": "含中文的备注\n换行", "favorite": True, "id": "",
        })
        rec_id = created["id"]
        self.assertRegex(rec_id, r"^[0-9a-f]{8}$")
        self.assertEqual(created["title"], "新建站点")           # 标题去除首尾空白
        self.assertIs(created["favorite"], True)
        saved_req = [w for w in device.transport.writes if w["cmd"] == "save"][0]
        self.assertNotIn("id", saved_req["record"])              # 新建不发送空 id
        self.assertIs(saved_req["record"]["favorite"], True)
        self.assertEqual(device.records[rec_id]["notes"], "含中文的备注\n换行")
        # 编辑：保留 id，改标题并取消收藏，显式发送 favorite=False
        updated = client.save_record({
            "id": rec_id, "title": "改名站点", "username": "乙", "password": FAKE_PASS_2,
            "url": "", "tags": "", "notes": "", "favorite": False,
        })
        self.assertEqual(updated["id"], rec_id)
        self.assertEqual(updated["title"], "改名站点")
        self.assertIs(updated["favorite"], False)
        self.assertEqual(device.records[rec_id]["password"], FAKE_PASS_2)
        save_reqs = [w for w in device.transport.writes if w["cmd"] == "save"]
        self.assertEqual(len(save_reqs), 2)
        self.assertEqual(save_reqs[1]["record"]["id"], rec_id)
        self.assertIs(save_reqs[1]["record"]["favorite"], False)
        # 记录数仍是 1（更新而非新增）
        self.assertEqual(len(device.records), 1)

    def test_save_local_validation_blocks_and_never_leaks_password(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        writes_before = len(device.transport.writes)
        bad_cases = [
            {"title": "   ", "password": "Ok-Pass-1"},                       # 标题必填
            {"title": "站点", "password": "中文密码-LeakProbe"},              # 非 ASCII 密码
            {"title": "站点", "password": "Bad\nPass-LeakProbe"},
            {"title": "站点", "password": "A" * 129},                         # 过长
            {"title": "站" * 43, "password": "Ok-Pass-1"},                    # 标题 129 字节
            {"title": "站点", "notes": "备注" * 400, "password": "Ok-Pass-1"},
            {"title": "站点", "favorite": "true"},
        ]
        for rec in bad_cases:
            with self.assertRaises(pm_model.RecordValidationError) as ctx:
                client.save_record(dict(rec))
            joined = " ".join(ctx.exception.errors)
            self.assertTrue(joined)
            self.assertNotIn("LeakProbe", joined)
            self.assertNotIn("A" * 129, joined)
        self.assertEqual(len(device.transport.writes), writes_before)   # 未发送任何 save
        # 空密码允许
        created = client.save_record({"title": "空密码站点", "username": "u", "password": ""})
        self.assertEqual(created["password"], "")

    def test_save_device_rejection(self):
        device = FakeDevice(capacity_total=64)
        client = make_client(device)
        client.connect_serial()
        device.fail_on["save"] = ("full", "空间不足")
        with self.assertRaises(ProtocolError) as ctx:
            client.save_record({"title": "新站点", "username": "u", "password": FAKE_PASS_1})
        self.assertEqual(ctx.exception.code, "full")
        self.assertIn("存储空间不足", str(ctx.exception))
        self.assertTrue(client.is_open)
        self.assertEqual(len(device.records), 0)

    def test_save_response_missing_record(self):
        device = FakeDevice()
        client = make_client(device)
        client.connect_serial()
        original = device._cmd_save
        device._cmd_save = lambda rid, request: {"id": rid, "ok": True, "data": {}}  # type: ignore[assignment]
        with self.assertRaises(PMError) as ctx:
            client.save_record({"title": "站点", "password": FAKE_PASS_1})
        self.assertIn("已保存的记录", str(ctx.exception))
        device._cmd_save = original

    def test_delete_record(self):
        device = self.seeded_device()
        client = make_client(device)
        client.connect_serial()
        target = sorted(device.records)[0]
        resp = client.delete_record(target)
        self.assertEqual(resp, {"deleted": True})
        self.assertNotIn(target, device.records)
        self.assertIn(target, device.deleted)
        with self.assertRaises(ProtocolError) as ctx:
            client.delete_record(target)
        self.assertEqual(ctx.exception.code, "not_found")
        with self.assertRaises(ValueError):
            client.delete_record("")

    def test_delete_requires_explicit_confirmation(self):
        device = self.seeded_device()
        client = make_client(device)
        client.connect_serial()
        original = device._cmd_delete
        device._cmd_delete = lambda rid, request: {"id": rid, "ok": True, "data": {"deleted": "yes"}}  # type: ignore[assignment]
        with self.assertRaises(PMError) as ctx:
            client.delete_record("00000001")
        self.assertIn("未确认删除", str(ctx.exception))
        device._cmd_delete = original


class BackupDownloadTests(unittest.TestCase):
    def make_device(self, **kw):
        device = FakeDevice(**kw)
        device.backup_bytes = make_fake_backup(record_count=4, generation=11, data_end=2500, active_slot=1)
        return device

    def test_download_saves_exact_binary_in_order(self):
        device = self.make_device()
        blob = device.backup_bytes
        self.assertGreater(len(blob), 2500)
        client = make_client(device)
        client.connect_serial()
        device.calls.clear()
        progress = []
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "加密备份.pmsv")
            total = client.download_backup(dest, progress=lambda got, t: progress.append((got, t)))
            self.assertEqual(total, len(blob))
            with open(dest, "rb") as fh:
                self.assertEqual(fh.read(), blob)
            self.assertFalse(os.path.exists(dest + ".part"))
            info = pm_model.inspect_backup_file(dest)
            self.assertEqual(info.record_count, 4)
            self.assertEqual(info.size, len(blob))
            # 分块顺序与参数：offset 严格递增，len ≤ 768，最后一块较短
            expected_chunks = (len(blob) + 767) // 768
            self.assertEqual(device.calls.count("backup_chunk"), expected_chunks)
            chunk_reqs = [w for w in device.transport.writes if w["cmd"] == "backup_chunk"]
            offset = 0
            for i, req in enumerate(chunk_reqs):
                self.assertEqual(req["offset"], offset)
                want = min(768, len(blob) - offset)
                self.assertEqual(req["len"], want)
                self.assertLessEqual(req["len"], 768)
                offset += want
            self.assertEqual(offset, len(blob))
            self.assertEqual(progress[-1], (len(blob), len(blob)))
            self.assertEqual(progress[0][0], 768)
            self.assertTrue(all(a[0] <= b[0] for a, b in zip(progress, progress[1:])))
            # 命令序列：backup_begin 开头、之后全是 backup_chunk
            self.assertEqual(device.calls[0], "backup_begin")
            self.assertEqual(set(device.calls[1:]), {"backup_chunk"})
            # 下载过程中没有任何明文/文本形式；文件仅包含加密备份二进制
            self.assertEqual(os.path.getsize(dest), len(blob))

    def test_download_custom_chunk_size(self):
        device = self.make_device()
        blob = device.backup_bytes
        client = make_client(device)
        client.connect_serial()
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "b.pmsv")
            total = client.download_backup(dest, chunk_size=500)
            self.assertEqual(total, len(blob))
            with open(dest, "rb") as fh:
                self.assertEqual(fh.read(), blob)
            chunk_reqs = [w for w in device.transport.writes if w["cmd"] == "backup_chunk"]
            self.assertTrue(all(req["len"] <= 500 for req in chunk_reqs))
            self.assertEqual(len(chunk_reqs), (len(blob) + 499) // 500)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                client.download_backup(os.path.join(tmp, "c.pmsv"), chunk_size=769)
            with self.assertRaises(ValueError):
                client.download_backup(os.path.join(tmp, "c.pmsv"), chunk_size=0)
            with self.assertRaises(ValueError):
                client.download_backup(os.path.join(tmp, "c.pmsv"), chunk_size=True)

    def test_backup_chunk_validation_against_malformed_device_data(self):
        cases = [
            lambda req: ok(req["id"], {"offset": req["offset"] + 1, "len": 4, "b64": base64.b64encode(b"1234").decode()}),
            lambda req: ok(req["id"], {"offset": req["offset"], "len": 4, "b64": "!!!!"}),
            lambda req: ok(req["id"], {"offset": req["offset"], "len": 8, "b64": base64.b64encode(b"1234").decode()}),
            lambda req: ok(req["id"], {"offset": req["offset"], "len": 4}),
            lambda req: ok(req["id"], {"offset": req["offset"], "len": 4, "b64": 123}),
        ]
        for make_resp in cases:
            client, _ = opened_client(make_resp)
            with self.assertRaises(PMError):
                client.backup_chunk(0, 8)
        client, _ = opened_client(lambda req: ok(req["id"], {"offset": 0, "len": 4, "b64": base64.b64encode(b"1234").decode()}))
        with self.assertRaises(ValueError):
            client.backup_chunk(-1, 4)
        with self.assertRaises(ValueError):
            client.backup_chunk(0, 0)
        with self.assertRaises(ValueError):
            client.backup_chunk(0, 769)
        with self.assertRaises(ValueError):
            client.backup_chunk(True, 4)

    def test_backup_begin_rejects_bad_total(self):
        for total in (0, 1, 191, 913537, "x", None, True):
            client, _ = opened_client(lambda req, t=total: ok(req["id"], {"total": t}))
            with self.assertRaises(PMError):
                client.backup_begin()

    def test_download_failure_leaves_no_partial_file_and_keeps_old_target(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "已有备份.pmsv")
            with open(dest, "wb") as fh:
                fh.write(b"OLD-BACKUP-CONTENT")
            # 第 2 块开始设备报错
            state = {"n": 0}
            original = device._cmd_backup_chunk

            def failing(rid, request):
                state["n"] += 1
                if state["n"] >= 2:
                    raise __import__("pc_test_support")._DeviceError("io", "Flash 读取失败")
                return original(rid, request)

            device._cmd_backup_chunk = failing  # type: ignore[assignment]
            with self.assertRaises(ProtocolError) as ctx:
                client.download_backup(dest)
            self.assertEqual(ctx.exception.code, "io")
            self.assertIn("设备存储读写失败", str(ctx.exception))
            self.assertFalse(os.path.exists(dest + ".part"))
            with open(dest, "rb") as fh:
                self.assertEqual(fh.read(), b"OLD-BACKUP-CONTENT")
            self.assertTrue(client.is_open)

    def test_download_cancel_midway(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "取消.pmsv")
            event = threading.Event()
            with self.assertRaises(OperationCancelled):
                client.download_backup(dest, progress=lambda got, total: event.set() if got >= 768 else None,
                                       cancel_event=event)
            self.assertFalse(os.path.exists(dest))
            self.assertFalse(os.path.exists(dest + ".part"))
            # 取消后会话仍可继续（设备未终止会话）
            self.assertTrue(client.is_open)
            self.assertEqual(client.ping(), {"pong": True})
            # 未取消时结果不受影响
            event2 = threading.Event()
            total = client.download_backup(dest, cancel_event=event2)
            self.assertEqual(total, len(device.backup_bytes))

    def test_download_empty_chunk_is_error(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        device._cmd_backup_chunk = lambda rid, request: ok(rid, {"offset": request["offset"], "len": 0, "b64": ""})  # type: ignore[assignment]
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "empty.pmsv")
            with self.assertRaises(PMError) as ctx:
                client.download_backup(dest)
            self.assertIn("空分块", str(ctx.exception))
            self.assertFalse(os.path.exists(dest))
            self.assertFalse(os.path.exists(dest + ".part"))

    def test_download_unwritable_destination(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        device.calls.clear()
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(PMError) as ctx:
                client.download_backup(tmp)     # 目标是目录
            self.assertEqual(ctx.exception.code, "io")
            self.assertIn("无法写入备份文件", str(ctx.exception))
        # backup_begin 已执行，但未请求任何分块，也没有写入；会话保持
        self.assertEqual(device.calls, ["backup_begin"])
        self.assertTrue(client.is_open)


class RestoreUploadTests(unittest.TestCase):
    def make_device(self):
        device = FakeDevice()
        device.add_record({"title": "原有记录", "username": "old", "password": FAKE_PASS_1, "favorite": True})
        device.backup_bytes = make_fake_backup(record_count=3, generation=5, data_end=2471)
        return device

    def test_upload_bytes_commit_success(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.expected_restore = blob
        client = make_client(device)
        client.connect_serial()
        device.calls.clear()
        progress = []
        result = client.upload_backup(blob, progress=lambda got, total: progress.append((got, total)))
        self.assertEqual(result, {"restored": True, "locked": True})
        self.assertEqual(device.restore_commit_count, 1)
        self.assertEqual(device.restore_abort_count, 0)
        self.assertEqual(bytes(device.restore_buf), blob)
        self.assertTrue(device.locked)
        self.assertFalse(client.is_open)                # 提交成功后本地也结束会话、关闭串口
        self.assertEqual(device.transport.close_count, 1)
        # 分块严格顺序、每块解码后 ≤768
        chunk_reqs = [w for w in device.transport.writes if w["cmd"] == "restore_chunk"]
        offset = 0
        for req in chunk_reqs:
            self.assertEqual(req["offset"], offset)
            raw = base64.b64decode(req["b64"], validate=True)
            self.assertEqual(req["len"], len(raw))
            self.assertLessEqual(req["len"], 768)
            offset += len(raw)
        self.assertEqual(offset, len(blob))
        self.assertEqual(len(chunk_reqs), (len(blob) + 767) // 768)
        self.assertEqual(device.calls[0], "restore_begin")
        self.assertEqual(device.calls[-1], "restore_commit")
        self.assertNotIn("restore_abort", device.calls)
        self.assertEqual(progress[-1], (len(blob), len(blob)))
        # 会话已结束：后续请求被拒绝，且不会向设备再发送任何内容
        writes_after = len(device.transport.writes)
        with self.assertRaises(ConnectionLostError):
            client.ping()
        self.assertEqual(len(device.transport.writes), writes_after)

    def test_upload_from_file_and_chunk_size(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.expected_restore = blob
        client = make_client(device)
        client.connect_serial()
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "恢复源.pmsv")
            with open(path, "wb") as fh:
                fh.write(blob)
            result = client.upload_backup(path, chunk_size=512)
            self.assertEqual(result["restored"], True)
            self.assertEqual(bytes(device.restore_buf), blob)
            chunk_reqs = [w for w in device.transport.writes if w["cmd"] == "restore_chunk"]
            self.assertTrue(all(req["len"] <= 512 for req in chunk_reqs))
            self.assertEqual(len(chunk_reqs), (len(blob) + 511) // 512)
            self.assertFalse(client.is_open)

    def test_restore_rejects_invalid_sizes_before_contacting_device(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        device.calls.clear()
        for bad in (b"", b"x" * 100, b"x" * 191, b"x" * 913537):
            with self.assertRaises(PMError) as ctx:
                client.upload_backup(bad)
            self.assertEqual(ctx.exception.code, "invalid_argument")
        self.assertEqual(device.calls, [])
        self.assertEqual(device.restore_commit_count, 0)
        with self.assertRaises(ValueError):
            client.upload_backup(device.backup_bytes, chunk_size=769)
        with self.assertRaises(ValueError):
            client.upload_backup(device.backup_bytes, chunk_size=0)
        self.assertEqual(device.calls, [])

    def test_restore_missing_file(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        device.calls.clear()
        with self.assertRaises(PMError) as ctx:
            client.upload_backup("Z:/不存在/的/备份文件.pmsv")
        self.assertEqual(ctx.exception.code, "io")
        self.assertIn("无法读取备份文件", str(ctx.exception))
        self.assertEqual(device.calls, [])
        self.assertTrue(client.is_open)

    def test_cancel_before_commit_aborts_and_keeps_session(self):
        device = self.make_device()
        blob = device.backup_bytes
        original_records = {k: dict(v) for k, v in device.records.items()}
        client = make_client(device)
        client.connect_serial()
        event = threading.Event()
        with self.assertRaises(OperationCancelled) as ctx:
            client.upload_backup(blob, progress=lambda got, total: event.set() if got >= 768 else None,
                                 cancel_event=event)
        self.assertIn("原保险库未被替换", str(ctx.exception))
        self.assertEqual(device.restore_commit_count, 0)
        self.assertEqual(device.restore_abort_count, 1)
        self.assertFalse(device.locked)
        self.assertEqual(device.records, original_records)   # 设备原记录未被改动
        self.assertTrue(client.is_open)                      # abort 成功，会话可继续
        self.assertEqual(client.ping(), {"pong": True})

    def test_cancel_when_abort_fails(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.fail_on["restore_abort"] = ("internal", "abort 失败")
        client = make_client(device)
        client.connect_serial()
        event = threading.Event()
        event.set()
        with self.assertRaises(OperationCancelled) as ctx:
            client.upload_backup(blob, cancel_event=event)
        self.assertFalse(ctx.exception.terminates_session)
        self.assertIn("原保险库未被替换", str(ctx.exception))
        self.assertIn("未能确认设备已放弃", str(ctx.exception))
        self.assertEqual(device.restore_commit_count, 0)
        self.assertEqual(device.restore_abort_count, 0)   # abort 请求本身失败
        self.assertFalse(device.locked)
        # 即便未取消，只要事件在发送前已置位，也不会发送任何恢复数据
        self.assertEqual([c for c in device.calls if c.startswith("restore_")], ["restore_begin", "restore_abort"])

    def test_restore_chunk_rejected_by_device(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.fail_on["restore_chunk"] = ("invalid_argument", "分块顺序错误")
        original_records = {k: dict(v) for k, v in device.records.items()}
        client = make_client(device)
        client.connect_serial()
        with self.assertRaises(PMError) as ctx:
            client.upload_backup(blob)
        self.assertIn("原保险库未被替换", str(ctx.exception))
        self.assertIn("参数无效", str(ctx.exception))
        self.assertEqual(device.restore_commit_count, 0)
        self.assertEqual(device.restore_abort_count, 1)
        self.assertFalse(device.locked)
        self.assertEqual(device.records, original_records)
        self.assertTrue(client.is_open)

    def test_commit_rejected_by_device_aborts(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.commit_fail = ("format", "备份校验失败")
        client = make_client(device)
        client.connect_serial()
        with self.assertRaises(PMError) as ctx:
            client.upload_backup(blob)
        self.assertIn("原保险库未被替换", str(ctx.exception))
        self.assertIn("数据格式校验失败", str(ctx.exception))
        self.assertEqual(device.restore_commit_count, 0)
        self.assertEqual(device.restore_abort_count, 1)
        self.assertFalse(device.locked)
        self.assertEqual(len(device.records), 1)
        self.assertNotEqual(getattr(ctx.exception, "code", None), "restore_uncertain")
        self.assertTrue(client.is_open)

    def test_commit_expected_disconnect_after_response(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.expected_restore = blob
        device.disconnect_after_commit = True
        client = make_client(device)
        client.connect_serial()
        result = client.upload_backup(blob, chunk_size=768)
        self.assertEqual(result, {"restored": True, "locked": True})
        self.assertFalse(client.is_open)
        self.assertEqual(device.restore_commit_count, 1)
        self.assertEqual(device.restore_abort_count, 0)
        self.assertTrue(device.locked)

    def test_commit_timeout_is_uncertain(self):
        device = self.make_device()
        blob = device.backup_bytes
        device._cmd_restore_commit = lambda rid, request: None  # type: ignore[assignment]  # 设备沉默
        client = make_client(device, request_timeout=0.3)
        client.connect_serial()
        with self.assertRaises(RestoreCommitUncertain) as ctx:
            client.upload_backup(blob)
        self.assertEqual(ctx.exception.title, "恢复结果未确认")
        self.assertTrue(ctx.exception.terminates_session)
        self.assertIn("创建该备份时的主密码", str(ctx.exception))
        self.assertFalse(client.is_open)
        self.assertEqual(device.restore_abort_count, 0)    # 结果不确定时不发送 abort
        self.assertFalse(device.locked)

    def test_commit_disconnect_is_uncertain(self):
        device = self.make_device()
        blob = device.backup_bytes

        def responder(request):
            if request["cmd"] == "restore_commit":
                raise TransportError("模拟：提交时掉线")
            return device.handle(request)

        transport = FakeTransport(responder=responder)
        device.transport = transport
        client = ProtocolClient(transport, request_timeout=0.3, chunk_timeout=0.3)
        client.connect_serial()
        with self.assertRaises(RestoreCommitUncertain) as ctx:
            client.upload_backup(blob)
        self.assertIn("未收到设备的确认", str(ctx.exception))
        self.assertIn("创建该备份时的主密码", str(ctx.exception))
        self.assertFalse(client.is_open)
        self.assertEqual(device.restore_abort_count, 0)

    def test_commit_locked_error_is_session_ended_not_uncertain(self):
        device = self.make_device()
        blob = device.backup_bytes
        device.commit_fail = ("locked", "已锁定")
        client = make_client(device)
        client.connect_serial()
        with self.assertRaises(SessionEndedError) as ctx:
            client.upload_backup(blob)
        self.assertFalse(client.is_open)
        self.assertFalse(isinstance(ctx.exception, RestoreCommitUncertain))
        self.assertFalse(device.locked)
        self.assertEqual(len(device.records), 1)

    def test_restore_chunk_protocol_validation(self):
        client, _ = opened_client(lambda req: ok(req["id"], {"received": 999}))
        with self.assertRaises(PMError) as ctx:
            client.restore_chunk(0, b"abcd")
        self.assertIn("不一致", str(ctx.exception))
        with self.assertRaises(ValueError):
            client.restore_chunk(0, b"")
        with self.assertRaises(ValueError):
            client.restore_chunk(0, b"x" * 769)
        with self.assertRaises(TypeError):
            client.restore_chunk(0, "text")
        with self.assertRaises(ValueError):
            client.restore_chunk(-1, b"x")

    def test_restore_begin_and_abort_direct(self):
        device = self.make_device()
        client = make_client(device)
        client.connect_serial()
        resp = client.restore_begin(len(device.backup_bytes))
        self.assertEqual(resp, {"total": len(device.backup_bytes)})
        aborted = client.restore_abort()
        self.assertEqual(aborted, {"aborted": True})
        self.assertEqual(device.restore_abort_count, 1)
        with self.assertRaises(ValueError):
            client.restore_begin("192")
        with self.assertRaises(PMError):
            client.restore_begin(10)
        self.assertTrue(client.is_open)


class SerialTransportOpenOrderTests(unittest.TestCase):
    def test_dtr_rts_are_low_before_serial_open(self):
        """回归：pyserial 默认 DTR/RTS=True，若 open() 后才置低会复位 Air10X。"""
        import types
        from unittest import mock

        instances = []

        class FakeSerial(object):
            def __init__(self):
                self.events = []
                self.dtr = True
                self.rts = True
                self.is_open = False

            def open(self):
                self.events.append(("open", self.dtr, self.rts))
                self.is_open = True

            def reset_input_buffer(self):
                self.events.append(("reset_input_buffer", self.dtr, self.rts))

            def close(self):
                self.is_open = False

        def make_serial():
            inst = FakeSerial()
            instances.append(inst)
            return inst

        fake = types.SimpleNamespace(EIGHTBITS=8, PARITY_NONE="N", STOPBITS_ONE=1, Serial=make_serial)
        with mock.patch.dict(sys.modules, {"serial": fake}):
            transport = pm_protocol.SerialTransport("COM_TEST")
            transport.open()
            self.assertTrue(transport.is_open)
            transport.close()
        self.assertEqual(len(instances), 1)
        self.assertEqual(instances[0].events[:2], [
            ("open", False, False),
            ("reset_input_buffer", False, False),
        ])


if __name__ == "__main__":
    unittest.main(verbosity=2)
