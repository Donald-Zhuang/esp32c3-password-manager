# -*- coding: utf-8 -*-
"""PC 端本地数据模型（不访问串口，不依赖 Tkinter）。

包含：
- 记录字段校验（与固件 firmware/main/core/vault.h 的限制保持一致）；
- 生成密码（Python secrets 安全随机源）；
- CSV（RFC4180、UTF-8）解析、列映射与导入预览计划；
- .pmsv 加密备份文件的本地结构检查、影响摘要与原子写入。

安全约定：本模块不打印、不记录任何记录字段或密码；CSV 中的明文只存在于调用方传入的内存对象中。
"""
from __future__ import annotations

import csv
import errno
import io
import os
import re
import secrets
import struct
import zlib
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Tuple

# ---------------------------------------------------------------- 字段限制（与 vault.h 对齐）
TITLE_MAX_BYTES = 128
USERNAME_MAX_BYTES = 128
PASSWORD_MAX_BYTES = 128
URL_MAX_BYTES = 256
TAGS_MAX_BYTES = 128
NOTES_MAX_BYTES = 1024
RECORD_FIELDS = ("title", "username", "password", "url", "tags", "notes")
FIELD_LABELS = {
    "title": "标题",
    "username": "账号",
    "password": "密码",
    "url": "网址",
    "tags": "标签",
    "notes": "备注",
}
FIELD_LIMITS = {
    "title": TITLE_MAX_BYTES,
    "username": USERNAME_MAX_BYTES,
    "password": PASSWORD_MAX_BYTES,
    "url": URL_MAX_BYTES,
    "tags": TAGS_MAX_BYTES,
    "notes": NOTES_MAX_BYTES,
}

# ---------------------------------------------------------------- 备份格式常量（规格第 4 节）
SLOT_SIZE = 0xDF000
BACKUP_HEADER_SIZE = 128
SLOT_HEADER_SIZE = 64
MIN_BACKUP_SIZE = BACKUP_HEADER_SIZE + SLOT_HEADER_SIZE      # 192
MAX_BACKUP_SIZE = BACKUP_HEADER_SIZE + SLOT_SIZE             # 913536
BACKUP_MAGIC = b"PMSB0001"
SLOT_MAGIC = b"PMSLOT01"
RECORD_MIN_BYTES = 88
FORMAT_VERSION = 1


class RecordValidationError(ValueError):
    """记录字段校验失败；errors 为中文原因列表，绝不包含字段值本身。"""

    def __init__(self, errors):
        self.errors = list(errors)
        super().__init__("\n".join("· " + e for e in self.errors))

    def __str__(self):
        return "\n".join("· " + e for e in self.errors)


# ---------------------------------------------------------------- 通用小工具
def _as_nonneg_int(value) -> Optional[int]:
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value if value >= 0 else None
    if isinstance(value, float):
        return int(value) if value.is_integer() and value >= 0 else None
    if isinstance(value, str):
        try:
            number = int(value.strip(), 10)
        except (TypeError, ValueError):
            return None
        return number if number >= 0 else None
    return None


def _as_text(value) -> str:
    if value is None:
        return ""
    return value if isinstance(value, str) else str(value)


def utf8_byte_length(text: str) -> Optional[int]:
    try:
        return len(text.encode("utf-8"))
    except UnicodeEncodeError:
        return None


def describe_os_error(exc: BaseException) -> str:
    """把 OSError 转成不含任何敏感信息的中文短说明。"""
    if isinstance(exc, OSError):
        code = getattr(exc, "errno", None)
        mapping = {
            errno.EACCES: "没有访问权限（文件可能被占用或为只读）",
            errno.EPERM: "没有访问权限（文件可能被占用或为只读）",
            errno.ENOENT: "文件或目录不存在",
            errno.ENOSPC: "磁盘空间不足",
            errno.EROFS: "目标位置是只读的",
            errno.EEXIST: "目标文件已存在",
            errno.EISDIR: "目标是一个目录",
            errno.ENOTDIR: "路径中有一段不是目录",
            errno.EBUSY: "文件正被其他程序占用",
            errno.EMFILE: "打开的文件过多",
            errno.ENAMETOOLONG: "文件名或路径过长",
        }
        if code in mapping:
            return mapping[code]
        text = getattr(exc, "strerror", None) or str(exc)
        return text[:160]
    return str(exc)[:160]


def format_bytes(size: Any) -> str:
    """把字节数格式化为易读文本（字节 / KB / MB），用于容量显示。"""
    number = _as_nonneg_int(size)
    if number is None:
        return "—"
    if number < 1024:
        return "%d 字节" % number
    kb = number / 1024.0
    if kb < 1024.0:
        return "%.1f KB" % kb
    return "%.2f MB" % (kb / 1024.0)


# ---------------------------------------------------------------- 记录校验与规范化
def validate_record(record: Dict[str, Any]) -> List[str]:
    """按固件规则校验记录，返回中文错误列表（空列表表示合法）。不修改 record。"""
    errors: List[str] = []
    if not isinstance(record, dict):
        return ["记录数据格式错误：应为字段字典。"]
    favorite = record.get("favorite", False)
    if not isinstance(favorite, bool):
        errors.append("收藏标记必须是布尔值（是/否）。")
    rec_id = record.get("id")
    if rec_id is not None and not isinstance(rec_id, str):
        errors.append("记录 ID 必须是字符串。")

    values: Dict[str, Optional[str]] = {}
    for name in RECORD_FIELDS:
        raw = record.get(name, "")
        if raw is None:
            raw = ""
        if not isinstance(raw, str):
            errors.append("%s必须是文本。" % FIELD_LABELS[name])
            values[name] = None
            continue
        values[name] = raw

    title = values.get("title")
    if title is not None:
        stripped = title.strip()
        if not stripped:
            errors.append("标题不能为空（去掉首尾空白后仍需有内容）。")
        length = utf8_byte_length(stripped)
        if length is None:
            errors.append("标题包含无法编码为 UTF-8 的字符。")
        elif length > TITLE_MAX_BYTES:
            errors.append(
                "标题过长：最多 %d 字节（UTF-8，中文通常每字 3 字节），当前 %d 字节。"
                % (TITLE_MAX_BYTES, length)
            )

    for name in ("username", "url", "tags", "notes"):
        raw = values.get(name)
        if raw is None:
            continue
        length = utf8_byte_length(raw)
        limit = FIELD_LIMITS[name]
        label = FIELD_LABELS[name]
        if length is None:
            errors.append("%s包含无法编码为 UTF-8 的字符。" % label)
        elif length > limit:
            errors.append(
                "%s过长：最多 %d 字节（UTF-8，中文通常每字 3 字节），当前 %d 字节。"
                % (label, limit, length)
            )

    password = values.get("password")
    if password is not None:
        if any(not (0x20 <= ord(ch) <= 0x7E) for ch in password):
            errors.append(
                "密码只能包含可打印 ASCII 字符（0x20–0x7E：英文、数字、常见符号及空格），"
                "不能包含中文、控制字符或表情。"
            )
        if len(password) > PASSWORD_MAX_BYTES:
            errors.append(
                "密码过长：最多 %d 个字符，当前 %d 个。" % (PASSWORD_MAX_BYTES, len(password))
            )
    return errors


def prepare_record_payload(record: Dict[str, Any]) -> Dict[str, Any]:
    """校验并构造 save 命令的 record 参数。

    - 标题去除首尾空白（与校验一致）；其余文本原样发送；
    - favorite 必须显式发送：新建缺省为 false，更新时保留界面上的当前值；
    - 新建（无 id 或空 id）时不发送 id，由设备生成。
    """
    errors = validate_record(record)
    if errors:
        raise RecordValidationError(errors)
    payload: Dict[str, Any] = {}
    for name in RECORD_FIELDS:
        value = record.get(name, "")
        payload[name] = "" if value is None else str(value)
    payload["title"] = payload["title"].strip()
    payload["favorite"] = bool(record.get("favorite", False))
    rec_id = record.get("id")
    if isinstance(rec_id, str) and rec_id:
        payload["id"] = rec_id
    return payload


def normalize_summary(raw: Any) -> Dict[str, Any]:
    """规范化 list 返回的记录摘要（无需密码，列出绝不会包含密码字段）。"""
    if not isinstance(raw, dict):
        return {"id": "", "title": "", "username": "", "favorite": False, "updated": 0, "corrupt": True}
    updated = _as_nonneg_int(raw.get("updated"))
    return {
        "id": _as_text(raw.get("id")),
        "title": _as_text(raw.get("title")),
        "username": _as_text(raw.get("username")),
        "favorite": bool(raw.get("favorite", False)),
        "updated": updated if updated is not None else 0,
        "corrupt": bool(raw.get("corrupt", False)),
    }


def normalize_record(raw: Any) -> Dict[str, Any]:
    """规范化 get/save 返回的完整记录。"""
    if not isinstance(raw, dict):
        raw = {}
    record: Dict[str, Any] = {}
    for name in RECORD_FIELDS:
        record[name] = _as_text(raw.get(name))
    record["id"] = _as_text(raw.get("id"))
    record["favorite"] = bool(raw.get("favorite", False))
    created = _as_nonneg_int(raw.get("created"))
    updated = _as_nonneg_int(raw.get("updated"))
    record["created"] = created if created is not None else 0
    record["updated"] = updated if updated is not None else 0
    return record


def sort_summaries(records: List[Dict[str, Any]]) -> List[Dict[str, Any]]:
    """按最近修改（updated 逻辑序号）降序排序；序号相同保持设备返回顺序（稳定排序）。"""
    return sorted(records, key=lambda r: -(_as_nonneg_int(r.get("updated")) or 0))


def filter_summaries(records: List[Dict[str, Any]], query: str) -> List[Dict[str, Any]]:
    """按标题或账号做不区分大小写的子串过滤；空查询返回全部。仅处理已加载摘要。"""
    text = (query or "").strip().lower()
    if not text:
        return list(records)
    result = []
    for rec in records:
        if rec.get("corrupt"):
            # 损坏记录没有标题/账号；仅当搜索词命中占位文字时显示
            if text in "记录损坏":
                result.append(rec)
            continue
        title = str(rec.get("title") or "").lower()
        username = str(rec.get("username") or "").lower()
        if text in title or text in username:
            result.append(rec)
    return result


def _first_present_int(container: Dict[str, Any], keys) -> Optional[int]:
    for key in keys:
        if key in container:
            value = _as_nonneg_int(container.get(key))
            if value is not None:
                return value
    return None


def extract_capacity(data: Any) -> Optional[Dict[str, int]]:
    """读取固件响应中可选的容量字段。

    规格第 5 节没有强制容量字段；若固件在 hello 或 list 的响应里附带以下任一形式，
    本工具会显示完整容量，否则仅显示条数：
    - 顶层 capacity_used / capacity_total / capacity_free；
    - 嵌套对象 capacity（或 storage）中的 used / total / free（或 capacity_* 命名）。
    注意：list 顶层的 total 表示记录条数，绝不当成容量字节数。
    """
    if not isinstance(data, dict):
        return None
    used = _first_present_int(data, ("capacity_used",))
    total = _first_present_int(data, ("capacity_total",))
    free = _first_present_int(data, ("capacity_free",))
    nested = None
    for key in ("capacity", "storage"):
        sub = data.get(key)
        if isinstance(sub, dict):
            nested = sub
            break
    if nested is not None:
        if used is None:
            used = _first_present_int(nested, ("used", "capacity_used", "used_bytes"))
        if total is None:
            total = _first_present_int(nested, ("total", "capacity_total", "total_bytes"))
        if free is None:
            free = _first_present_int(nested, ("free", "capacity_free", "free_bytes"))
    if used is None or total is None:
        return None
    if total <= 0 or used > total:
        return None
    if free is None:
        free = total - used
    return {"used": used, "total": total, "free": free}


# ---------------------------------------------------------------- 密码生成器
GEN_LOWER = "abcdefghijklmnopqrstuvwxyz"
GEN_UPPER = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
GEN_DIGITS = "0123456789"
GEN_SYMBOLS = "!@#$%^&*()-_=+[]{};:,.<>?/"
GEN_MIN_LENGTH = 8
GEN_MAX_LENGTH = 64
GEN_DEFAULT_LENGTH = 20


def generate_password(length: int = GEN_DEFAULT_LENGTH, upper: bool = True, lower: bool = True,
                      digits: bool = True, symbols: bool = False) -> str:
    """生成密码：长度 8–64；至少启用一类；每类至少出现一次；只含非空白可打印 ASCII。

    随机性来自 secrets（操作系统 CSPRNG）；使用 secrets.randbelow 做 Fisher–Yates 洗牌。
    """
    if isinstance(length, bool) or not isinstance(length, int):
        raise ValueError("密码长度必须是整数。")
    if not (GEN_MIN_LENGTH <= length <= GEN_MAX_LENGTH):
        raise ValueError("密码长度必须在 %d–%d 之间。" % (GEN_MIN_LENGTH, GEN_MAX_LENGTH))
    classes: List[str] = []
    if upper:
        classes.append(GEN_UPPER)
    if lower:
        classes.append(GEN_LOWER)
    if digits:
        classes.append(GEN_DIGITS)
    if symbols:
        classes.append(GEN_SYMBOLS)
    if not classes:
        raise ValueError("至少需要选择一类字符（大写字母、小写字母、数字、符号）。")
    if length < len(classes):
        raise ValueError("密码长度不足以让每一类已选字符至少出现一次。")
    pool = "".join(classes)
    chars = [secrets.choice(cls) for cls in classes]
    while len(chars) < length:
        chars.append(secrets.choice(pool))
    for i in range(len(chars) - 1, 0, -1):
        j = secrets.randbelow(i + 1)
        chars[i], chars[j] = chars[j], chars[i]
    return "".join(chars)


# ---------------------------------------------------------------- CSV 导入（RFC4180 / UTF-8）
MAX_CSV_BYTES = 16 * 1024 * 1024
CSV_FIELDS = ("title", "username", "password", "url", "tags", "notes")
CSV_FIELD_LABELS = {name: FIELD_LABELS[name] for name in CSV_FIELDS}


class CsvImportError(ValueError):
    """CSV 解析或映射错误（中文说明，绝不包含密码等字段值）。"""


def _norm_header(text: str) -> str:
    value = (text or "").replace("\ufeff", "").strip().lower()
    return re.sub(r"[\s_\-]+", "", value)


CSV_FIELD_ALIASES = {
    "title": (
        "title", "name", "entry", "entryname", "item", "itemname", "accountname", "recordname",
        "标题", "名称", "条目", "条目名称", "凭据", "凭据名称", "项目名称", "项目", "记录名称",
    ),
    "username": (
        "username", "user", "userid", "login", "loginname", "account", "accountid", "loginid",
        "用户名", "账号", "帐号", "用户帐号", "用户账号", "登录名", "登录账号", "登录帐户",
    ),
    "password": (
        "password", "passwd", "pass", "pwd", "secret", "密码", "口令", "登录密码",
    ),
    "url": (
        "url", "website", "web", "site", "link", "weburl", "websiteurl", "loginurl", "uri",
        "网址", "网站", "链接", "站点", "网址链接", "登录网址", "网站地址", "地址",
    ),
    "tags": (
        "tags", "tag", "category", "categories", "group", "folder", "标签", "分类", "分组", "类别",
    ),
    "notes": (
        "notes", "note", "comment", "comments", "memo", "remark", "remarks", "description", "desc",
        "备注", "说明", "注释", "描述", "笔记",
    ),
}
_ALIAS_TO_FIELD = {}
for _field, _aliases in CSV_FIELD_ALIASES.items():
    for _alias in _aliases:
        _ALIAS_TO_FIELD.setdefault(_norm_header(_alias), _field)


@dataclass
class CsvTable:
    headers: List[str]
    rows: List[List[str]]
    row_numbers: List[int]
    warnings: List[str] = field(default_factory=list)


@dataclass
class ImportRow:
    line_no: int
    title: str
    username: str
    password_status: str
    status: str              # valid / conflict / invalid
    reason: str
    record: Optional[Dict[str, Any]] = None   # 仅 valid/conflict 行保存可提交记录（含明文密码，只在内存）


@dataclass
class ImportPlan:
    headers: List[str]
    mapping: Dict[str, Optional[int]]
    rows: List[ImportRow]
    stats: Dict[str, int]
    existing_count: int

    def rows_to_import(self, include_conflicts: bool = False) -> List[ImportRow]:
        """返回将被发送到设备的行：新增行；override 时另含与设备现有记录冲突的行。

        与 CSV 内前面行重复（duplicate）或无效（invalid）的行始终不导入。
        """
        allowed = {"valid", "conflict"} if include_conflicts else {"valid"}
        return [row for row in self.rows if row.status in allowed]


def parse_csv_bytes(raw: bytes) -> CsvTable:
    if not isinstance(raw, (bytes, bytearray)):
        raise CsvImportError("CSV 数据格式错误。")
    if len(raw) > MAX_CSV_BYTES:
        raise CsvImportError("CSV 文件过大（超过 16 MB），请拆分后再导入。")
    if not raw.strip():
        raise CsvImportError("CSV 文件为空。")
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError:
        raise CsvImportError(
            "CSV 文件不是有效的 UTF-8 编码。请在 Excel 中另存为“CSV UTF-8（逗号分隔）”后重试"
            "（本工具不接受 GBK/ANSI 或 UTF-16 编码）。"
        )
    if "\x00" in text:
        raise CsvImportError("CSV 文件包含二进制内容（NUL 字节），不是有效的文本 CSV。")
    return parse_csv_text(text)


def parse_csv_text(text: str) -> CsvTable:
    """按 RFC4180 解析（逗号分隔、双引号转义、引号内可含逗号与换行）。"""
    if not isinstance(text, str):
        raise CsvImportError("CSV 数据格式错误。")
    if text.startswith("\ufeff"):
        text = text[1:]
    reader = csv.reader(io.StringIO(text, newline=""), delimiter=",", quotechar='"', doublequote=True, strict=True)
    all_rows: List[Tuple[int, List[str]]] = []
    prev_line = 0
    try:
        for cells in reader:
            start_line = prev_line + 1
            prev_line = reader.line_num
            all_rows.append((start_line, list(cells)))
    except csv.Error as exc:
        raise CsvImportError("CSV 格式不符合 RFC4180（第 %d 行附近）：%s" % (prev_line + 1, exc))
    if not all_rows:
        raise CsvImportError("CSV 文件为空（缺少表头）。")
    _header_line, raw_headers = all_rows[0]
    headers = [str(cell).strip() for cell in raw_headers]
    if not any(headers):
        raise CsvImportError("CSV 第一行（表头）为空。")
    data_rows: List[List[str]] = []
    row_numbers: List[int] = []
    for start_line, cells in all_rows[1:]:
        if all(str(cell).strip() == "" for cell in cells):
            continue   # 跳过完全空白的行
        data_rows.append([str(cell) for cell in cells])
        row_numbers.append(start_line)
    if not data_rows:
        raise CsvImportError("CSV 文件只有表头，没有数据行。")
    warnings: List[str] = []
    if len(headers) != len(set(headers)):
        warnings.append("表头中存在重名列；映射时请以列序号区分。")
    return CsvTable(headers=headers, rows=data_rows, row_numbers=row_numbers, warnings=warnings)


def read_csv_file(path: str) -> CsvTable:
    try:
        with open(path, "rb") as handle:
            raw = handle.read(MAX_CSV_BYTES + 1)
    except OSError as exc:
        raise CsvImportError("无法读取 CSV 文件：%s。" % describe_os_error(exc))
    return parse_csv_bytes(raw)


def auto_map_columns(headers: List[str]) -> Tuple[Dict[str, Optional[int]], List[str]]:
    """按常见列名自动识别字段→列序号；无法识别的字段为 None。"""
    mapping: Dict[str, Optional[int]] = {name: None for name in CSV_FIELDS}
    warnings: List[str] = []
    for index, header in enumerate(headers):
        norm = _norm_header(header)
        if not norm:
            continue
        target = _ALIAS_TO_FIELD.get(norm)
        if target is None:
            continue
        if mapping[target] is not None:
            warnings.append(
                "列“%s”与前面的列重复对应“%s”，已忽略该列（可手工调整映射）。"
                % (header, CSV_FIELD_LABELS[target])
            )
            continue
        mapping[target] = index
    return mapping, warnings


def validate_mapping(headers: List[str], mapping: Dict[str, Optional[int]]) -> Dict[str, Optional[int]]:
    """检查字段映射合法性；返回规范化后的映射（越界/未知字段报错）。"""
    if not isinstance(mapping, dict):
        raise CsvImportError("列映射格式错误。")
    clean: Dict[str, Optional[int]] = {name: None for name in CSV_FIELDS}
    used: Dict[int, str] = {}
    for name in CSV_FIELDS:
        value = mapping.get(name)
        if value is None:
            continue
        if isinstance(value, bool) or not isinstance(value, int) or value < 0 or value >= len(headers):
            raise CsvImportError("列映射无效：“%s”指向了不存在的列。" % CSV_FIELD_LABELS[name])
        if value in used:
            raise CsvImportError(
                "同一列不能同时映射到多个字段（“%s”与“%s”）。" % (CSV_FIELD_LABELS[used[value]], CSV_FIELD_LABELS[name])
            )
        used[value] = name
        clean[name] = value
    if clean["title"] is None:
        raise CsvImportError("CSV 缺少标题列：请手工把一列映射为“标题”（必填）。")
    return clean


def build_import_plan(table: CsvTable, mapping: Dict[str, Optional[int]],
                      existing_records: List[Dict[str, Any]]) -> ImportPlan:
    """生成逐行导入预览计划。

    - invalid：字段校验失败（标题为空、超长、密码非 ASCII 等）；永远不导入，不显示密码明文/内容；
    - conflict：标题+账号与设备现有记录相同；默认跳过，可选“覆盖更新”
      （此时 record 带有现有记录的 id 与 favorite，保存时会显式发送 favorite）；
    - duplicate：与本 CSV 前面的行同标题+账号（同一批次内不重复处理，始终跳过）；
    - valid：可导入的新记录（未收藏）。
    预览只暴露密码“空/已填写（N 个字符）”，不暴露内容。
    """
    clean = validate_mapping(table.headers, mapping)
    headers = table.headers
    header_count = len(headers)
    title_idx = clean["title"]

    existing_keys: Dict[Tuple[str, str], Tuple[str, bool]] = {}
    for rec in existing_records or []:
        if not isinstance(rec, dict) or rec.get("corrupt"):
            continue
        title = str(rec.get("title") or "").strip()
        username = str(rec.get("username") or "")
        if title and (title, username) not in existing_keys:
            existing_keys[(title, username)] = (str(rec.get("id") or ""), bool(rec.get("favorite", False)))

    rows: List[ImportRow] = []
    seen_keys: Dict[Tuple[str, str], int] = {}
    existing_count = 0
    for line_no, cells in zip(table.row_numbers, table.rows):
        cells = list(cells)
        extra = cells[header_count:]
        if any(str(cell).strip() != "" for cell in extra):
            rows.append(ImportRow(line_no, "", "", "（未解析）", "invalid",
                                  "该行比表头多出非空单元格，无法可靠映射；请检查 CSV 是否有多余的逗号或列。", None))
            continue
        if len(cells) < header_count:
            cells += [""] * (header_count - len(cells))

        def cell(field_name):
            idx = clean.get(field_name)
            if idx is None:
                return ""
            return cells[idx]

        raw_title = cell("title")
        raw_username = cell("username")
        raw_password = cell("password")
        record: Dict[str, Any] = {
            "title": raw_title.strip(),
            "username": raw_username,
            "password": raw_password,
            "url": cell("url"),
            "tags": cell("tags"),
            "notes": cell("notes"),
            "favorite": False,
        }
        display_title = raw_title.strip()
        display_username = raw_username
        pwd_status = "空" if raw_password == "" else "已填写（%d 个字符）" % len(raw_password)
        errors = validate_record(record)
        if errors:
            rows.append(ImportRow(line_no, display_title, display_username, pwd_status, "invalid",
                                  "；".join(errors), None))
            continue
        key = (record["title"], record["username"])
        if key in seen_keys:
            rows.append(ImportRow(
                line_no, display_title, display_username, pwd_status, "duplicate",
                "与本 CSV 第 %d 行同标题+账号；同一批次内不重复处理（始终跳过）" % seen_keys[key], record))
            continue
        if key in existing_keys:
            existing_id, existing_favorite = existing_keys[key]
            if not existing_id:
                rows.append(ImportRow(
                    line_no, display_title, display_username, pwd_status, "duplicate",
                    "与设备现有记录同标题+账号，但现有记录缺少 ID，无法覆盖更新（跳过）", record))
                seen_keys.setdefault(key, line_no)
                continue
            existing_count += 1
            record["id"] = existing_id
            record["favorite"] = existing_favorite
            rows.append(ImportRow(
                line_no, display_title, display_username, pwd_status, "conflict",
                "与设备现有记录同标题+账号；默认跳过，可选“覆盖更新”（保留记录 ID 与原有收藏状态）", record))
        else:
            rows.append(ImportRow(line_no, display_title, display_username, pwd_status, "valid",
                                  "可导入为新记录（未收藏）", record))
        seen_keys.setdefault(key, line_no)
    stats = {
        "total": len(rows),
        "valid": sum(1 for r in rows if r.status == "valid"),
        "conflict": sum(1 for r in rows if r.status == "conflict"),
        "duplicate": sum(1 for r in rows if r.status == "duplicate"),
        "invalid": sum(1 for r in rows if r.status == "invalid"),
    }
    return ImportPlan(headers=headers, mapping=clean, rows=rows, stats=stats, existing_count=existing_count)


# ---------------------------------------------------------------- .pmsv 加密备份文件（本地）
class BackupFormatError(ValueError):
    """备份文件结构检查失败（中文说明）。"""


@dataclass
class BackupInfo:
    size: int
    version: int
    seq: int
    kdf_iter: int
    active_slot: int
    active_generation: int
    vault_id: str
    slot_generation: int
    record_count: int
    data_end: int


def validate_backup_size(size: int) -> None:
    if isinstance(size, bool) or not isinstance(size, int):
        raise BackupFormatError("备份大小格式错误。")
    if size < MIN_BACKUP_SIZE or size > MAX_BACKUP_SIZE:
        raise BackupFormatError(
            "备份文件大小（%s 字节）不在有效范围 %d–%d 字节内，可能不是 .pmsv 加密备份或文件不完整。"
            % (format(size, ","), MIN_BACKUP_SIZE, MAX_BACKUP_SIZE)
        )


def parse_backup_prefix(prefix: bytes, file_size: int) -> BackupInfo:
    """只解析文件头的超级块与槽头（不接触明文、不解密），用于恢复前展示影响摘要。"""
    validate_backup_size(file_size)
    if not isinstance(prefix, (bytes, bytearray)) or len(prefix) < MIN_BACKUP_SIZE:
        raise BackupFormatError("备份文件过短，缺少完整的超级块或槽头。")
    prefix = bytes(prefix[:MIN_BACKUP_SIZE])
    sb = prefix[:BACKUP_HEADER_SIZE]
    slot = prefix[BACKUP_HEADER_SIZE:MIN_BACKUP_SIZE]
    if sb[:8] != BACKUP_MAGIC:
        raise BackupFormatError("备份超级块标识不匹配：该文件不是本设备格式的加密备份。")
    version, seq, kdf_iter, active_slot, active_generation, _reserved = struct.unpack_from("<6I", sb, 8)
    stored_crc = struct.unpack_from("<I", sb, 124)[0]
    if (zlib.crc32(sb[:124]) & 0xFFFFFFFF) != stored_crc:
        raise BackupFormatError("备份超级块 CRC 校验失败：文件可能已损坏或被改动。")
    if version != FORMAT_VERSION:
        raise BackupFormatError("备份超级块版本（%d）不受支持。" % version)
    if active_slot not in (0, 1):
        raise BackupFormatError("备份超级块中的活动槽编号（%d）无效。" % active_slot)
    if slot[:8] != SLOT_MAGIC:
        raise BackupFormatError("备份槽头标识不匹配：文件可能已损坏。")
    slot_version, slot_generation, record_count, data_end = struct.unpack_from("<4I", slot, 8)
    slot_crc = struct.unpack_from("<I", slot, 60)[0]
    if (zlib.crc32(slot[:60]) & 0xFFFFFFFF) != slot_crc:
        raise BackupFormatError("备份槽头 CRC 校验失败：文件可能已损坏。")
    if slot_version != FORMAT_VERSION:
        raise BackupFormatError("备份槽头版本（%d）不受支持。" % slot_version)
    if not (SLOT_HEADER_SIZE <= data_end <= SLOT_SIZE):
        raise BackupFormatError("备份槽头记录的数据长度（%d 字节）超出范围。" % data_end)
    if slot_generation != active_generation:
        raise BackupFormatError("备份超级块与槽头的代数不一致，设备会拒绝该备份（format）。")
    expected = BACKUP_HEADER_SIZE + data_end
    if file_size != expected:
        raise BackupFormatError(
            "备份文件长度（%s 字节）与槽头声明的长度（%s 字节）不一致：文件可能不完整或已被改动。"
            % (format(file_size, ","), format(expected, ","))
        )
    if record_count > (data_end - SLOT_HEADER_SIZE) // RECORD_MIN_BYTES:
        raise BackupFormatError(
            "备份槽头声明的记录条数（%d）超过数据区可容纳的数量：文件可能已损坏。" % record_count
        )
    return BackupInfo(
        size=file_size,
        version=version,
        seq=seq,
        kdf_iter=kdf_iter,
        active_slot=active_slot,
        active_generation=active_generation,
        vault_id=sb[108:116].hex(),
        slot_generation=slot_generation,
        record_count=record_count,
        data_end=data_end,
    )


def inspect_backup_file(path: str) -> BackupInfo:
    try:
        size = os.path.getsize(path)
    except OSError as exc:
        raise BackupFormatError("无法读取备份文件：%s。" % describe_os_error(exc))
    validate_backup_size(size)
    try:
        with open(path, "rb") as handle:
            prefix = handle.read(MIN_BACKUP_SIZE)
    except OSError as exc:
        raise BackupFormatError("无法读取备份文件：%s。" % describe_os_error(exc))
    return parse_backup_prefix(prefix, size)


def inspect_backup_bytes(blob: bytes) -> BackupInfo:
    if not isinstance(blob, (bytes, bytearray)):
        raise BackupFormatError("备份数据格式错误。")
    return parse_backup_prefix(bytes(blob[:MIN_BACKUP_SIZE]), len(blob))


def backup_impact_lines(info: BackupInfo, current_record_count: Optional[int] = None) -> List[str]:
    """恢复前的影响摘要（中文）；不包含任何密钥或明文。"""
    lines = [
        "备份文件大小：%s 字节" % format(info.size, ","),
        "备份内记录条数：%d 条（来自备份槽头；损坏记录也计入条数）" % info.record_count,
    ]
    if current_record_count is not None:
        lines.append("设备当前记录数：%d 条（含损坏记录）" % current_record_count)
    lines.extend([
        "影响：设备上的全部现有记录将被该备份整体替换；备份中没有的现有记录会丢失，本工具无法撤销。",
        "备份可能来自另一台设备、旧版本或旧主密码：恢复后的库必须使用创建该备份时的主密码解锁。",
        "恢复提交成功后，设备会立即锁定并关闭 PC 串口管理；本工具随后的断开属于预期现象。",
        "请回设备用创建该备份时的主密码解锁，再重新从菜单开启“PC 串口管理”。",
    ])
    return lines


class BackupWriter:
    """备份文件的原子写入器：先写同目录的 .part 临时文件，成功后原子替换目标文件。

    - 取消或失败时删除 .part，不改动已有目标文件；
    - 备份内容为设备返回的原始密文字节，本类不做任何编码或日志输出。
    """

    def __init__(self, dest_path: str):
        dest = os.path.abspath(os.fspath(dest_path))
        if os.path.isdir(dest):
            raise IsADirectoryError(errno.EISDIR, "目标是目录")
        self.dest_path = dest
        self.part_path = dest + ".part"
        self._handle = open(self.part_path, "wb")
        self._committed = False
        self._closed = False

    def write(self, data: bytes) -> None:
        if self._handle is None:
            raise ValueError("备份写入器已关闭。")
        self._handle.write(data)

    def commit(self) -> None:
        if self._handle is None:
            raise ValueError("备份写入器已关闭。")
        handle, self._handle = self._handle, None
        try:
            handle.flush()
            os.fsync(handle.fileno())
        finally:
            handle.close()
        os.replace(self.part_path, self.dest_path)
        self._committed = True
        self._closed = True

    def discard(self) -> None:
        handle, self._handle = self._handle, None
        if handle is not None:
            try:
                handle.close()
            except OSError:
                pass
        if not self._committed:
            try:
                if os.path.exists(self.part_path):
                    os.remove(self.part_path)
            except OSError:
                pass
        self._closed = True
