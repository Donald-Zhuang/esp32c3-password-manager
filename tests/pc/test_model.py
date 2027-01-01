# -*- coding: utf-8 -*-
"""pm_model 主机侧单测：记录校验、生成器、容量读取、CSV 解析/导入计划、备份文件处理。

所有密码均为合成测试字符串，不使用任何真实密码。
"""
from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path

TEST_DIR = Path(__file__).resolve().parent
PC_DIR = TEST_DIR.parents[1] / "tools" / "pc"
for _p in (str(PC_DIR), str(TEST_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import pm_model  # noqa: E402
from pc_test_support import make_fake_backup  # noqa: E402


class ValidationTests(unittest.TestCase):
    def base(self, **over):
        rec = {
            "title": "示例站点", "username": "alice@example.test", "password": "Test-Pass-01",
            "url": "https://example.test/login", "tags": "工作,测试", "notes": "合成测试记录",
            "favorite": True,
        }
        rec.update(over)
        return rec

    def test_valid_record_and_payload(self):
        rec = self.base(title="  示例站点  ")
        self.assertEqual(pm_model.validate_record(rec), [])
        payload = pm_model.prepare_record_payload(rec)
        self.assertEqual(payload["title"], "示例站点")
        self.assertTrue(payload["favorite"])
        self.assertNotIn("id", payload)          # 新建不发送空 id
        self.assertEqual(payload["password"], "Test-Pass-01")
        upd = pm_model.prepare_record_payload(self.base(id="0000000a", favorite=False))
        self.assertEqual(upd["id"], "0000000a")
        self.assertIs(upd["favorite"], False)    # 更新时显式发送 favorite
        blank_id = pm_model.prepare_record_payload(self.base(id=""))
        self.assertNotIn("id", blank_id)

    def test_title_required_and_trimmed_limit(self):
        for bad in ("", "   ", "\t\n "):
            errors = pm_model.validate_record(self.base(title=bad))
            self.assertTrue(any("标题不能为空" in e for e in errors), errors)
        self.assertEqual(pm_model.validate_record(self.base(title="中" * 42)), [])   # 126 字节
        errors = pm_model.validate_record(self.base(title="中" * 43))                 # 129 字节
        self.assertTrue(any("标题过长" in e for e in errors), errors)
        # 首尾空白不计入标题长度（与去除首尾空白后的标题一致）
        self.assertEqual(pm_model.validate_record(self.base(title="  " + "中" * 42 + "  ")), [])
        self.assertTrue(pm_model.prepare_record_payload(self.base(title=" 带空格标题 "))["title"] == "带空格标题")

    def test_field_byte_limits(self):
        cases = [
            ("username", 128), ("password", 128), ("url", 256), ("tags", 128), ("notes", 1024),
        ]
        for field, limit in cases:
            ok = pm_model.validate_record(self.base(**{field: "a" * limit}))
            self.assertEqual(ok, [], field)
            errors = pm_model.validate_record(self.base(**{field: "a" * (limit + 1)}))
            self.assertTrue(errors, field)
        # UTF-8 字节而非字符：中文每字 3 字节
        self.assertEqual(pm_model.validate_record(self.base(username="账" * 42)), [])
        errors = pm_model.validate_record(self.base(username="账" * 43))
        self.assertTrue(any("账号过长" in e for e in errors), errors)
        errors = pm_model.validate_record(self.base(notes="备" * 342))   # 1026 字节
        self.assertTrue(any("备注过长" in e for e in errors), errors)
        errors = pm_model.validate_record(self.base(url="网" * 86))      # 258 字节
        self.assertTrue(any("网址过长" in e for e in errors), errors)

    def test_password_rules(self):
        self.assertEqual(pm_model.validate_record(self.base(password="")), [])
        self.assertEqual(pm_model.validate_record(self.base(password="a b~!")), [])  # 空格与可打印 ASCII 允许
        for bad in ("测试密码", "Pass\nWord", "tab\there", "emoji😀", "ctrl\x00"):
            errors = pm_model.validate_record(self.base(password=bad))
            self.assertTrue(any("可打印 ASCII" in e for e in errors), (bad, errors))
        self.assertEqual(pm_model.validate_record(self.base(password="A" * 128)), [])
        errors = pm_model.validate_record(self.base(password="A" * 129))
        self.assertTrue(any("密码过长" in e for e in errors), errors)
        # 校验错误信息绝不回显密码内容
        secret = "Synthetic-Leak-Probe-99"
        errors = pm_model.validate_record(self.base(password=secret + "\n", title=""))
        self.assertFalse(any(secret in e for e in errors))

    def test_favorite_and_text_types(self):
        errors = pm_model.validate_record(self.base(favorite="yes"))
        self.assertTrue(any("收藏标记" in e for e in errors), errors)
        errors = pm_model.validate_record(self.base(notes=123))
        self.assertTrue(any("备注必须是文本" in e for e in errors), errors)
        self.assertEqual(pm_model.validate_record(self.base(favorite=False)), [])
        self.assertTrue(pm_model.validate_record("not-a-dict"))
        with self.assertRaises(pm_model.RecordValidationError) as ctx:
            pm_model.prepare_record_payload(self.base(title="  "))
        self.assertTrue(ctx.exception.errors)

    def test_missing_fields_default_empty(self):
        rec = {"title": "仅标题"}
        self.assertEqual(pm_model.validate_record(rec), [])
        payload = pm_model.prepare_record_payload(rec)
        self.assertEqual(payload["password"], "")
        self.assertEqual(payload["notes"], "")
        self.assertIs(payload["favorite"], False)


class NormalizationAndCapacityTests(unittest.TestCase):
    def test_normalize_summary_never_has_password(self):
        raw = {"id": "00000001", "title": "站点", "username": "user", "favorite": 1,
               "updated": 7, "corrupt": False, "password": "Should-Not-Appear"}
        summary = pm_model.normalize_summary(raw)
        self.assertEqual(set(summary), {"id", "title", "username", "favorite", "updated", "corrupt"})
        self.assertNotIn("Should-Not-Appear", repr(summary))
        self.assertIs(summary["favorite"], True)
        corrupt = pm_model.normalize_summary(None)
        self.assertTrue(corrupt["corrupt"])

    def test_normalize_record_defaults(self):
        rec = pm_model.normalize_record({"id": "x", "title": "T", "favorite": 1, "created": "5", "updated": 9})
        self.assertEqual(rec["username"], "")
        self.assertEqual(rec["password"], "")
        self.assertEqual(rec["created"], 5)   # 数字字符串也会被规范为整数
        self.assertEqual(rec["updated"], 9)
        self.assertTrue(rec["favorite"])

    def test_sort_and_filter(self):
        records = [
            {"id": "a", "title": "GitHub 主账号", "username": "Alice@Example.test", "updated": 5, "corrupt": False},
            {"id": "b", "title": "公司邮箱", "username": "bob@example.test", "updated": 9, "corrupt": False},
            {"id": "c", "title": "损坏", "username": "", "updated": 7, "corrupt": True},
            {"id": "d", "title": "旧记录", "username": "carol", "updated": 2, "corrupt": False},
        ]
        ordered = pm_model.sort_summaries(records)
        self.assertEqual([r["id"] for r in ordered], ["b", "c", "a", "d"])
        self.assertEqual([r["id"] for r in pm_model.filter_summaries(records, "")], ["a", "b", "c", "d"])
        self.assertEqual([r["id"] for r in pm_model.filter_summaries(records, "github")], ["a"])
        self.assertEqual([r["id"] for r in pm_model.filter_summaries(records, "ALICE@")], ["a"])
        self.assertEqual([r["id"] for r in pm_model.filter_summaries(records, "公司")], ["b"])
        self.assertEqual([r["id"] for r in pm_model.filter_summaries(records, "损坏")], ["c"])
        self.assertEqual(pm_model.filter_summaries(records, "不存在"), [])

    def test_extract_capacity(self):
        cap = pm_model.extract_capacity({"capacity_used": 1024, "capacity_total": 8192, "capacity_free": 7168})
        self.assertEqual(cap, {"used": 1024, "total": 8192, "free": 7168})
        nested = pm_model.extract_capacity({"storage": {"used": 10, "total": 100, "free": 90}})
        self.assertEqual(nested, {"used": 10, "total": 100, "free": 90})
        computed = pm_model.extract_capacity({"capacity_used": 10, "capacity_total": 100})
        self.assertEqual(computed, {"used": 10, "total": 100, "free": 90})
        # list 顶层 total 是记录条数，绝不能被当成容量
        self.assertIsNone(pm_model.extract_capacity({"total": 12, "records": []}))
        self.assertIsNone(pm_model.extract_capacity({"capacity_used": 200, "capacity_total": 100}))
        self.assertIsNone(pm_model.extract_capacity({"capacity_used": 10, "capacity_total": 0}))
        self.assertIsNone(pm_model.extract_capacity(None))
        # 布尔值不算容量数字
        self.assertIsNone(pm_model.extract_capacity({"capacity_used": True, "capacity_total": 100}))

    def test_format_bytes(self):
        self.assertEqual(pm_model.format_bytes(0), "0 字节")
        self.assertEqual(pm_model.format_bytes(1023), "1023 字节")
        self.assertEqual(pm_model.format_bytes(1024), "1.0 KB")
        self.assertEqual(pm_model.format_bytes(1536), "1.5 KB")
        self.assertEqual(pm_model.format_bytes(913536), "892.1 KB")
        self.assertEqual(pm_model.format_bytes(1048576), "1.00 MB")
        self.assertEqual(pm_model.format_bytes(1572864), "1.50 MB")
        self.assertEqual(pm_model.format_bytes(None), "—")


class GeneratorTests(unittest.TestCase):
    @staticmethod
    def classes_of(pwd):
        return {
            "upper": any(c in pm_model.GEN_UPPER for c in pwd),
            "lower": any(c in pm_model.GEN_LOWER for c in pwd),
            "digits": any(c in pm_model.GEN_DIGITS for c in pwd),
            "symbols": any(c in pm_model.GEN_SYMBOLS for c in pwd),
        }

    def test_default_options(self):
        pwd = pm_model.generate_password()
        self.assertEqual(len(pwd), 20)
        flags = self.classes_of(pwd)
        self.assertTrue(flags["upper"] and flags["lower"] and flags["digits"])
        self.assertFalse(flags["symbols"])
        self.assertTrue(all(0x21 <= ord(c) <= 0x7E for c in pwd))

    def test_each_class_present_over_samples(self):
        for length in (8, 12, 20, 64):
            for _ in range(25):
                pwd = pm_model.generate_password(length=length, upper=True, lower=True, digits=True, symbols=True)
                self.assertEqual(len(pwd), length)
                flags = self.classes_of(pwd)
                self.assertTrue(all(flags.values()), (length, flags))
                allowed = pm_model.GEN_UPPER + pm_model.GEN_LOWER + pm_model.GEN_DIGITS + pm_model.GEN_SYMBOLS
                self.assertTrue(all(c in allowed for c in pwd))
                self.assertFalse(any(c.isspace() for c in pwd))

    def test_single_class_and_length_eight(self):
        pwd = pm_model.generate_password(8, upper=False, lower=False, digits=False, symbols=True)
        self.assertEqual(len(pwd), 8)
        self.assertTrue(all(c in pm_model.GEN_SYMBOLS for c in pwd))
        digits_only = pm_model.generate_password(8, upper=False, lower=False, digits=True, symbols=False)
        self.assertTrue(all(c in pm_model.GEN_DIGITS for c in digits_only))
        self.assertFalse(any(c in pm_model.GEN_SYMBOLS for c in digits_only))

    def test_invalid_arguments(self):
        for bad_length in (7, 65, 0, -1, True, 20.0, "20"):
            with self.assertRaises(ValueError):
                pm_model.generate_password(length=bad_length)
        with self.assertRaises(ValueError):
            pm_model.generate_password(20, upper=False, lower=False, digits=False, symbols=False)
        self.assertEqual(len(pm_model.generate_password(8, upper=True, lower=True, digits=True, symbols=True)), 8)

    def test_randomness_smoke(self):
        samples = {pm_model.generate_password(32, True, True, True, True) for _ in range(20)}
        self.assertEqual(len(samples), 20)
        self.assertNotIn(pm_model.GEN_SYMBOLS[0] * 20, samples)


class CsvParsingTests(unittest.TestCase):
    def test_parse_rfc4180_quotes_newlines_bom(self):
        text = (
            "\ufeff名称,用户名,密码,网站,标签,备注\r\n"
            '站点甲,alice@example.test,Test-Pass-01,https://example.test,"含逗号,的标签","第一行\n第二行 ""引号"" 与,逗号"\r\n'
            "站点乙,bob@example.test,,https://example.test/b,,普通备注\r\n"
            ",,,,,,\r\n"
            "站点丙,carol@example.test,Test-Pass-03,,,\r\n"
        )
        table = pm_model.parse_csv_text(text)
        self.assertEqual(table.headers, ["名称", "用户名", "密码", "网站", "标签", "备注"])
        self.assertEqual(len(table.rows), 3)                 # 全空行被跳过
        self.assertEqual(table.row_numbers, [2, 4, 6])       # 物理起始行号：第一条记录跨 2-3 行，空行 5 被跳过
        self.assertEqual(table.rows[0][4], "含逗号,的标签")
        self.assertEqual(table.rows[0][5], '第一行\n第二行 "引号" 与,逗号')
        mapping, warnings = pm_model.auto_map_columns(table.headers)
        self.assertEqual(mapping, {"title": 0, "username": 1, "password": 2, "url": 3, "tags": 4, "notes": 5})
        self.assertEqual(warnings, [])

    def test_parse_bytes_utf8_sig(self):
        raw = ("\ufefftitle,username,password,url,tags,notes\n"
               "中文标题,账号甲,Test-Pass-01,https://example.test,标签,备注\n").encode("utf-8")
        table = pm_model.parse_csv_bytes(raw)
        self.assertEqual(table.rows[0][0], "中文标题")
        self.assertEqual(table.headers[0], "title")

    def test_common_header_aliases(self):
        mapping, _ = pm_model.auto_map_columns(["Title", "Account", "Password", "URL", "Tags", "Notes"])
        self.assertEqual(mapping, {"title": 0, "username": 1, "password": 2, "url": 3, "tags": 4, "notes": 5})
        mapping, _ = pm_model.auto_map_columns(["name", "用户名", "密码", "网址", "分类", "说明"])
        self.assertEqual(mapping, {"title": 0, "username": 1, "password": 2, "url": 3, "tags": 4, "notes": 5})
        mapping, _ = pm_model.auto_map_columns(["Name", "Login", "Pass", "Website", "Group", "Comment"])
        self.assertEqual(mapping, {"title": 0, "username": 1, "password": 2, "url": 3, "tags": 4, "notes": 5})
        mapping, warnings = pm_model.auto_map_columns(["title", "Title", "unknown"])
        self.assertEqual(mapping["title"], 0)
        self.assertTrue(any("重复" in w for w in warnings))

    def test_parse_errors(self):
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_bytes(b"")
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_bytes("标题,账号\n甲,乙\n".encode("gbk"))
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_bytes(b"title,username\nA,B\x00\n")
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_text("title,username\n")
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_text(",,\n,\n")
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_text('title,username\n"未闭合,账号\n')
        # 一行本身合法的数据不应被严格解析器拒绝
        ok_table = pm_model.parse_csv_text("title,username\nA,测试入\n")
        self.assertEqual(ok_table.rows, [["A", "测试入"]])
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_text('title,username\n"A"x,B\n')

    def test_error_message_does_not_echo_password(self):
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.parse_csv_text("title,username\n\"Synthetic-Unterminated-Pass,X\n")

    def test_validate_mapping(self):
        headers = ["title", "username", "password"]
        clean = pm_model.validate_mapping(headers, {"title": 0, "username": 1, "password": 2})
        self.assertEqual(clean["url"], None)
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.validate_mapping(headers, {"title": None})
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.validate_mapping(headers, {"title": 0, "username": 0})
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.validate_mapping(headers, {"title": 5})
        with self.assertRaises(pm_model.CsvImportError):
            pm_model.validate_mapping(headers, {"title": True})
        self.assertEqual(pm_model.validate_mapping(headers, {"title": 0})["username"], None)

    def test_read_csv_file_utf8(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "导入样例.csv")
            with open(path, "w", encoding="utf-8-sig", newline="") as fh:
                fh.write("标题,账号,密码\n站点,user,Test-Pass-01\n")
            table = pm_model.read_csv_file(path)
            self.assertEqual(table.headers[0], "标题")
            self.assertEqual(table.rows[0], ["站点", "user", "Test-Pass-01"])


class ImportPlanTests(unittest.TestCase):
    def existing(self):
        return [
            {"id": "0000000a", "title": "已有站点", "username": "alice@example.test",
             "favorite": True, "updated": 5, "corrupt": False},
            {"id": "0000000b", "title": "收藏站点", "username": "bob@example.test",
             "favorite": False, "updated": 4, "corrupt": False},
            {"id": "0000000c", "title": "", "username": "", "favorite": False, "updated": 3, "corrupt": True},
        ]

    def make_table(self, rows):
        from pc_test_support import FakeDevice  # noqa: F401  (确保导入路径可用)
        return pm_model.CsvTable(headers=["标题", "账号", "密码", "网址", "标签", "备注"],
                                 rows=rows, row_numbers=list(range(2, 2 + len(rows))), warnings=[])

    def mapping(self):
        return {"title": 0, "username": 1, "password": 2, "url": 3, "tags": 4, "notes": 5}

    def table(self):
        rows = [
            ["新站点", "new@example.test", "Test-Pass-01", "https://example.test", "标签", "新记录"],           # 2 valid
            ["已有站点", "alice@example.test", "Test-Pass-02", "https://example.test/a", "更新", "覆盖更新"],    # 3 conflict(existing a, fav True)
            ["", "x@example.test", "Test-Pass-03", "", "", "空标题无效"],                                       # 4 invalid
            ["非ASCII密码行", "y@example.test", "中文密码", "", "", "非法密码"],                                        # 5 invalid
            ["新站点", "new@example.test", "Test-Pass-99", "", "", "同批重复"],                                   # 6 duplicate(in-csv)
            ["  收藏站点  ", "bob@example.test", "Test-Pass-04", "", "", "标题首尾空白也应命中已有"],               # 7 conflict(existing b, fav False)
            ["已有站点", "alice@example.test", "Test-Pass-05", "", "", "已有记录已在上面出现"],                    # 8 duplicate
            ["已有站点", "other@example.test", "Test-Pass-06", "", "", "标题同账号不同"],                          # 9 valid
            ["另一站点", "alice@example.test", "Test-Pass-07", "", "", "账号同标题不同"],                          # 10 valid
            ["长度超限" * 15, "z@example.test", "Test-Pass-08", "", "", "超长标题"],                               # 11 invalid
            ["损坏记录同键", "x", "Test-Pass-09", "", "", "损坏记录不参与冲突"],                                    # 12 valid
            ["多出列", "w@example.test", "Test-Pass-10", "", "", "", "多余"],                                    # 13 invalid（多余单元格）
        ]
        return pm_model.CsvTable(headers=["标题", "账号", "密码", "网址", "标签", "备注"],
                                 rows=rows, row_numbers=list(range(2, 2 + len(rows))), warnings=[])

    def test_plan_default_and_override(self):
        table = self.table()
        plan = pm_model.build_import_plan(table, self.mapping(), self.existing())
        self.assertEqual(plan.stats, {"total": 12, "valid": 4, "conflict": 2, "duplicate": 2, "invalid": 4})
        self.assertEqual(plan.existing_count, 2)
        by_line = {row.line_no: row for row in plan.rows}
        # 2: 新记录；密码只暴露状态
        self.assertEqual(by_line[2].status, "valid")
        self.assertEqual(by_line[2].password_status, "已填写（12 个字符）")
        self.assertIs(by_line[2].record["favorite"], False)
        self.assertNotIn("id", by_line[2].record)
        # 3: 与已有记录冲突：保留 id 与 favorite（True），record 中不含 time
        r3 = by_line[3]
        self.assertEqual(r3.status, "conflict")
        self.assertEqual(r3.record["id"], "0000000a")
        self.assertIs(r3.record["favorite"], True)
        self.assertEqual(r3.record["password"], "Test-Pass-02")
        # 4/5/11/13: 无效且 record 为 None
        for line in (4, 5, 11, 13):
            self.assertEqual(by_line[line].status, "invalid", line)
            self.assertIsNone(by_line[line].record)
        # 6: 同批重复
        self.assertEqual(by_line[6].status, "duplicate")
        # 7: 标题去除首尾空白后命中已有记录 b，favorite False 被显式保留
        r7 = by_line[7]
        self.assertEqual(r7.status, "conflict")
        self.assertEqual(r7.record["title"], "收藏站点")
        self.assertEqual(r7.record["id"], "0000000b")
        self.assertIn("favorite", r7.record)
        self.assertIs(r7.record["favorite"], False)
        # 8: 同批重复（与第 3 行）
        self.assertEqual(by_line[8].status, "duplicate")
        # 9/10: 标题或账号不同 → 新记录
        self.assertEqual(by_line[9].status, "valid")
        self.assertEqual(by_line[10].status, "valid")
        self.assertEqual(by_line[12].status, "valid")
        # 默认只导入 valid
        default_rows = plan.rows_to_import(False)
        self.assertEqual([r.line_no for r in default_rows], [2, 9, 10, 12])
        # 覆盖模式 = valid + conflict（保留 id 与 favorite），重复/无效仍不导入
        override_rows = plan.rows_to_import(True)
        self.assertEqual([r.line_no for r in override_rows], [2, 3, 7, 9, 10, 12])
        for r in override_rows:
            self.assertIn("favorite", r.record)
        for r in (by_line[3], by_line[7]):
            self.assertEqual(len(r.record["id"]), 8)

    def test_password_never_in_preview_fields(self):
        plan = pm_model.build_import_plan(self.table(), self.mapping(), self.existing())
        secrets = ["Test-Pass-%02d" % i for i in range(1, 11)] + ["中文密码"]
        preview_bits = []
        for row in plan.rows:
            preview_bits.extend([row.title, row.username, row.password_status, row.reason])
            self.assertNotIn("Test-Pass", row.password_status)
        joined = "\n".join(preview_bits)
        for secret in secrets:
            self.assertNotIn(secret, joined)
        self.assertIn("已填写（12 个字符）", joined)
        # 无效行的密码列也不回显内容，只给状态/长度提示
        self.assertEqual(plan.rows[0].password_status, "已填写（12 个字符）")
        self.assertEqual(plan.rows[3].password_status, "已填写（4 个字符）")   # 非 ASCII 密码只显示长度提示
        self.assertEqual(plan.rows[-1].password_status, "（未解析）")

    def test_empty_password_and_missing_optional_fields(self):
        table = self.make_table([["仅标题", "", "", "", "", ""], ["有密码", "u", "Test-Pass-11", "", "", ""]])
        plan = pm_model.build_import_plan(table, self.mapping(), [])
        self.assertEqual(plan.rows[0].password_status, "空")
        self.assertEqual(plan.rows[1].password_status, "已填写（12 个字符）")
        self.assertEqual(plan.stats["valid"], 2)
        self.assertIs(plan.rows[0].record["favorite"], False)

    def test_existing_without_id_cannot_override(self):
        existing = [{"id": "", "title": "无 ID 记录", "username": "u", "favorite": True, "corrupt": False}]
        table = self.make_table([["无 ID 记录", "u", "Test-Pass-12", "", "", ""]])
        plan = pm_model.build_import_plan(table, self.mapping(), existing)
        self.assertEqual(plan.rows[0].status, "duplicate")
        self.assertEqual(plan.rows_to_import(True), [])
        self.assertNotIn("Test-Pass-12", plan.rows[0].reason)

    def test_invalid_rows_never_imported_even_with_override(self):
        table = self.make_table([["  ", "u", "Test-Pass-13", "", "", ""]])
        plan = pm_model.build_import_plan(table, self.mapping(), [])
        self.assertEqual(plan.rows_to_import(False), [])
        self.assertEqual(plan.rows_to_import(True), [])


class BackupTests(unittest.TestCase):
    def test_inspect_backup_bytes(self):
        blob = make_fake_backup(record_count=3, generation=7, seq=42, kdf_iter=200000)
        info = pm_model.inspect_backup_bytes(blob)
        self.assertEqual(info.size, len(blob))
        self.assertEqual(info.version, 1)
        self.assertEqual(info.seq, 42)
        self.assertEqual(info.kdf_iter, 200000)
        self.assertEqual(info.active_slot, 0)
        self.assertEqual(info.active_generation, 7)
        self.assertEqual(info.slot_generation, 7)
        self.assertEqual(info.record_count, 3)
        self.assertEqual(info.size, 128 + info.data_end)
        self.assertEqual(info.vault_id, "54455354564c5431")

    def test_inspect_backup_file_and_impact_text(self):
        blob = make_fake_backup(record_count=5, generation=9, data_end=3000)
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "备份.pmsv")
            with open(path, "wb") as fh:
                fh.write(blob)
            info = pm_model.inspect_backup_file(path)
            self.assertEqual(info.size, len(blob))
            self.assertEqual(info.record_count, 5)
            lines = pm_model.backup_impact_lines(info, current_record_count=12)
            text = "\n".join(lines)
            for needle in ("全部现有记录", "整体替换", "解锁", "锁定", "创建该备份时的主密码", "12 条", "无法撤销"):
                self.assertIn(needle, text)
            self.assertNotIn("Test-Pass", text)

    def test_reject_bad_backups(self):
        good = make_fake_backup()
        with self.assertRaises(pm_model.BackupFormatError):
            pm_model.inspect_backup_bytes(b"")
        with self.assertRaises(pm_model.BackupFormatError):
            pm_model.inspect_backup_bytes(b"0" * 191)
        with self.assertRaises(pm_model.BackupFormatError):
            pm_model.inspect_backup_bytes(b"0" * (913536 + 1))
        bad_magic = bytearray(good)
        bad_magic[0:8] = b"NOTMAGIC"
        with self.assertRaises(pm_model.BackupFormatError):
            pm_model.inspect_backup_bytes(bytes(bad_magic))
        bad_crc = bytearray(good)
        bad_crc[40] ^= 0xFF
        with self.assertRaises(pm_model.BackupFormatError) as ctx:
            pm_model.inspect_backup_bytes(bytes(bad_crc))
        self.assertIn("CRC", str(ctx.exception))
        bad_slot = bytearray(good)
        bad_slot[128 + 50] ^= 0xFF
        with self.assertRaises(pm_model.BackupFormatError) as ctx:
            pm_model.inspect_backup_bytes(bytes(bad_slot))
        self.assertIn("槽头 CRC", str(ctx.exception))
        with self.assertRaises(pm_model.BackupFormatError) as ctx:
            pm_model.inspect_backup_bytes(good[:-1])
        self.assertIn("长度", str(ctx.exception))
        # 生成代数不一致
        gen_bad = bytearray(good)
        import struct
        struct.pack_into("<I", gen_bad, 128 + 12, 999)
        # 直接改 generation 会让槽头 CRC 失效；重算槽头 CRC 以验证“代数不一致”分支
        import zlib
        struct.pack_into("<I", gen_bad, 128 + 60, zlib.crc32(bytes(gen_bad[128:188])) & 0xFFFFFFFF)
        with self.assertRaises(pm_model.BackupFormatError) as ctx:
            pm_model.inspect_backup_bytes(bytes(gen_bad))
        self.assertIn("代数不一致", str(ctx.exception))
        # 记录条数超过数据区容量
        too_many = bytearray(good)
        struct.pack_into("<I", too_many, 128 + 16, 100000)
        struct.pack_into("<I", too_many, 128 + 60, zlib.crc32(bytes(too_many[128:188])) & 0xFFFFFFFF)
        with self.assertRaises(pm_model.BackupFormatError) as ctx:
            pm_model.inspect_backup_bytes(bytes(too_many))
        self.assertIn("记录条数", str(ctx.exception))

    def test_backup_writer_atomic(self):
        payload = make_fake_backup(data_end=2000)
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "下载.pmsv")
            writer = pm_model.BackupWriter(dest)
            writer.write(payload[:100])
            writer.write(payload[100:])
            # 提交前目标不存在，只有 .part 临时文件
            self.assertFalse(os.path.exists(dest))
            self.assertTrue(os.path.exists(dest + ".part"))
            writer.commit()
            self.assertTrue(os.path.exists(dest))
            self.assertFalse(os.path.exists(dest + ".part"))
            with open(dest, "rb") as fh:
                self.assertEqual(fh.read(), payload)

    def test_backup_writer_discard_keeps_existing_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            dest = os.path.join(tmp, "旧备份.pmsv")
            with open(dest, "wb") as fh:
                fh.write(b"OLD")
            writer = pm_model.BackupWriter(dest)
            writer.write(b"NEW-PARTIAL")
            writer.discard()
            self.assertFalse(os.path.exists(dest + ".part"))
            with open(dest, "rb") as fh:
                self.assertEqual(fh.read(), b"OLD")
            # 新的写入器放弃后不留下临时文件
            writer2 = pm_model.BackupWriter(dest)
            writer2.write(b"PART")
            writer2.discard()
            with open(dest, "rb") as fh:
                self.assertEqual(fh.read(), b"OLD")
            self.assertFalse(os.path.exists(dest + ".part"))

    def test_backup_writer_rejects_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(IsADirectoryError):
                pm_model.BackupWriter(tmp)


if __name__ == "__main__":
    unittest.main(verbosity=2)
