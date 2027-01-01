# -*- coding: utf-8 -*-
"""主机侧测试支持：纯内存的 FakeDevice 与合成的 .pmsv 备份样例。

- 不访问真实串口、不读写用户数据、不使用任何真实密码；
- FakeDevice 按 docs/design/04-实现规格-M0-M3.md 第 5 节的 JSON 行协议响应；
- 备份样例是确定性的伪随机字节（仅结构合法，不含真实密钥或明文）。
"""
from __future__ import annotations

import base64
import copy
import struct
import sys
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional

ROOT = Path(__file__).resolve().parents[2]
PC_DIR = ROOT / "tools" / "pc"
if str(PC_DIR) not in sys.path:
    sys.path.insert(0, str(PC_DIR))

import pm_protocol  # noqa: E402

BACKUP_MAGIC = b"PMSB0001"
SLOT_MAGIC = b"PMSLOT01"
SLOT_SIZE = 0xDF000


def make_fake_backup(record_count: int = 3, generation: int = 7, data_end: Optional[int] = None,
                     active_slot: int = 0, seq: int = 42, kdf_iter: int = 200000,
                     vault_id: bytes = b"TESTVLT1") -> bytes:
    """构造结构合法的 .pmsv 合成备份（仅头与长度/CRC 可信，载荷是伪随机填充）。"""
    if data_end is None:
        data_end = max(64 + record_count * 88, 2500)
    if not (64 <= data_end <= SLOT_SIZE):
        raise ValueError("data_end 超出槽范围")
    sb = bytearray(128)
    sb[0:8] = BACKUP_MAGIC
    struct.pack_into("<6I", sb, 8, 1, seq, kdf_iter, active_slot, generation, 0)
    sb[32:48] = bytes(range(16))
    sb[48:60] = bytes(range(12))
    sb[60:92] = bytes((i * 3 + 1) & 0xFF for i in range(32))
    sb[92:108] = bytes((i * 5 + 7) & 0xFF for i in range(16))
    sb[108:116] = vault_id
    sb[116:124] = bytes((i * 11) & 0xFF for i in range(8))
    struct.pack_into("<I", sb, 124, zlib.crc32(bytes(sb[:124])) & 0xFFFFFFFF)
    slot = bytearray(data_end)
    slot[0:8] = SLOT_MAGIC
    struct.pack_into("<4I", slot, 8, 1, generation, record_count, data_end)
    slot[32:44] = bytes((i + 20) & 0xFF for i in range(12))
    slot[44:60] = bytes((i * 2 + 9) & 0xFF for i in range(16))
    struct.pack_into("<I", slot, 60, zlib.crc32(bytes(slot[:60])) & 0xFFFFFFFF)
    for i in range(64, data_end):
        slot[i] = (i * 13 + 17) & 0xFF
    return bytes(sb) + bytes(slot)


def make_client(device: "FakeDevice", *, request_timeout: float = 0.4,
                boot_lines: Optional[List[Any]] = None) -> pm_protocol.ProtocolClient:
    """创建连接到 FakeDevice 的 ProtocolClient（不调用 connect_serial/open）。"""
    transport = pm_protocol.FakeTransport(responder=device.handle, boot_lines=boot_lines)
    device.transport = transport
    return pm_protocol.ProtocolClient(transport, request_timeout=request_timeout,
                                      chunk_timeout=request_timeout)


class _DeviceError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


class FakeDevice:
    """内存中的密码管理器设备（仅实现管理与测试需要的协议子集）。"""

    RECORD_TEXT_FIELDS = ("title", "username", "password", "url", "tags", "notes")

    def __init__(self, records: Optional[List[Dict[str, Any]]] = None, *,
                 capacity_total: int = 1048576, page_cap: Optional[int] = None,
                 mode: str = "serial", fw: str = "test-fw-0.1",
                 device_id: str = "TEST-DEVICE-0001"):
        self.records: Dict[str, Dict[str, Any]] = {}
        self._counter = 0
        self._tick = 0
        self.capacity_total = capacity_total
        self.page_cap = page_cap
        self.mode = mode
        self.fw = fw
        self.device_id = device_id
        self.locked = False          # True：设备锁定后不再响应（表现为超时）
        self.locked_error = False    # True：直接返回 locked 错误
        self.drop_commands = set()   # 命令名集合：这些命令不响应（模拟超时/丢弃）
        self.fail_on: Dict[str, Any] = {}  # cmd -> (code, message)
        self.corrupt_ids = set()
        self.backup_bytes: bytes = make_fake_backup()
        self.restore_total: Optional[int] = None
        self.restore_buf = bytearray()
        self.restore_offset = 0
        self.restore_commit_count = 0
        self.restore_abort_count = 0
        self.commit_fail: Optional[Any] = None     # (code, message)
        self.expected_restore: Optional[bytes] = None
        self.disconnect_after_commit = True
        self.transport = None
        self.calls: List[str] = []   # 只记录命令名，不记录参数
        self.saved: List[Dict[str, Any]] = []
        self.deleted: List[str] = []
        for rec in records or []:
            self.add_record(rec)

    # ------------------------------------------------------------ 测试辅助
    def add_record(self, rec: Dict[str, Any], *, preserve_id: bool = False) -> Dict[str, Any]:
        self._tick += 1
        if preserve_id and rec.get("id"):
            rec_id = str(rec["id"])
        else:
            self._counter += 1
            rec_id = "%08x" % self._counter
        record = {
            "id": rec_id,
            "title": str(rec.get("title", "测试记录")),
            "username": str(rec.get("username", "")),
            "password": str(rec.get("password", "")),
            "url": str(rec.get("url", "")),
            "tags": str(rec.get("tags", "")),
            "notes": str(rec.get("notes", "")),
            "favorite": bool(rec.get("favorite", False)),
            "created": self._tick,
            "updated": self._tick,
        }
        self.records[rec_id] = record
        return copy.deepcopy(record)

    def capacity(self) -> Dict[str, int]:
        used = 0
        for rec in self.records.values():
            used += 96
            for name in self.RECORD_TEXT_FIELDS:
                used += len(str(rec.get(name, "")).encode("utf-8"))
        used = min(used, self.capacity_total)
        return {"capacity_used": used, "capacity_total": self.capacity_total,
                "capacity_free": self.capacity_total - used}

    @staticmethod
    def _ok(rid: Any, data: Dict[str, Any]) -> Dict[str, Any]:
        return {"id": rid, "ok": True, "data": data}

    @staticmethod
    def _err(rid: Any, code: str, message: str) -> Dict[str, Any]:
        return {"id": rid, "ok": False, "error": code, "message": message}

    def _validate(self, record: Dict[str, Any]) -> None:
        title = str(record.get("title", "")).strip()
        if not title:
            raise _DeviceError("invalid_argument", "标题不能为空")
        if len(title.encode("utf-8")) > 128:
            raise _DeviceError("invalid_argument", "标题过长")
        pwd = str(record.get("password", ""))
        if any(not (0x20 <= ord(ch) <= 0x7E) for ch in pwd):
            raise _DeviceError("invalid_argument", "密码只能包含可打印 ASCII")
        if len(pwd) > 128:
            raise _DeviceError("invalid_argument", "密码过长")

    # ------------------------------------------------------------ 协议分发
    def handle(self, request: Dict[str, Any]) -> Any:
        cmd = request.get("cmd")
        rid = request.get("id")
        self.calls.append(cmd if isinstance(cmd, str) else "?")
        if self.locked or self.mode != "serial":
            return None
        if cmd in self.drop_commands:
            self.drop_commands.discard(cmd)
            return None
        if self.locked_error:
            return self._err(rid, "locked", "设备已锁定")
        if cmd in self.fail_on:
            code, message = self.fail_on[cmd]
            return self._err(rid, code, message)
        handler = getattr(self, "_cmd_" + str(cmd), None)
        if handler is None:
            return self._err(rid, "not_supported", "设备不支持该命令")
        try:
            return handler(rid, request)
        except _DeviceError as exc:
            return self._err(rid, exc.code, exc.message)

    def _cmd_hello(self, rid, request):
        data = {
            "protocol": 1, "fw": self.fw, "device_id": self.device_id, "mode": self.mode,
            "lock_timeout_s": 60, "idle_remaining_s": 42,
        }
        data.update(self.capacity())
        return self._ok(rid, data)

    def _cmd_ping(self, rid, request):
        return self._ok(rid, {"pong": True})

    def _cmd_list(self, rid, request):
        offset = request.get("offset", 0)
        limit = request.get("limit", 10)
        for value, name in ((offset, "offset"), (limit, "limit")):
            if isinstance(value, bool) or not isinstance(value, int):
                raise _DeviceError("invalid_argument", "%s 必须是整数" % name)
        if offset < 0:
            raise _DeviceError("invalid_argument", "offset 不能为负")
        if not (1 <= limit <= 10):
            raise _DeviceError("invalid_argument", "limit 必须在 1..10 之间")
        if self.page_cap is not None and limit > self.page_cap:
            limit = self.page_cap
        ordered = sorted(self.records.values(), key=lambda r: -int(r["updated"]))
        page = ordered[offset:offset + limit]
        summaries = []
        for rec in page:
            if rec["id"] in self.corrupt_ids:
                summaries.append({"id": rec["id"], "title": "", "username": "", "favorite": False,
                                  "updated": rec["updated"], "corrupt": True})
            else:
                summaries.append({"id": rec["id"], "title": rec["title"], "username": rec["username"],
                                  "favorite": rec["favorite"], "updated": rec["updated"], "corrupt": False})
        data = {"total": len(ordered), "offset": offset, "limit": limit, "records": summaries}
        data.update(self.capacity())
        return self._ok(rid, data)

    def _cmd_get(self, rid, request):
        rec_id = request.get("id")
        if rec_id not in self.records:
            raise _DeviceError("not_found", "记录不存在")
        if rec_id in self.corrupt_ids:
            raise _DeviceError("corrupt", "记录损坏")
        # 与固件 handle_get 一致：data 直接是记录对象
        return self._ok(rid, copy.deepcopy(self.records[rec_id]))

    def _cmd_save(self, rid, request):
        record = request.get("record")
        if not isinstance(record, dict):
            raise _DeviceError("invalid_argument", "缺少 record")
        self._validate(record)
        rec_id = record.get("id") or ""
        if rec_id:
            existing = self.records.get(rec_id)
            if existing is None:
                raise _DeviceError("not_found", "记录不存在")
            if "favorite" not in record:
                raise _DeviceError("invalid_argument", "更新记录时必须显式提供 favorite")
            self._tick += 1
            updated = dict(existing)
            for name in self.RECORD_TEXT_FIELDS:
                if name in record:
                    updated[name] = str(record[name])
            updated["title"] = updated["title"].strip()
            updated["favorite"] = bool(record["favorite"])
            updated["updated"] = self._tick
            self.records[rec_id] = updated
            self.saved.append(copy.deepcopy(updated))
            # 与固件 handle_save 一致：data 直接是已保存的记录对象
            return self._ok(rid, copy.deepcopy(updated))
        new = self.add_record({
            **{name: record.get(name, "") for name in self.RECORD_TEXT_FIELDS},
            "favorite": bool(record.get("favorite", False)),
        })
        self.saved.append(copy.deepcopy(new))
        return self._ok(rid, copy.deepcopy(new))

    def _cmd_delete(self, rid, request):
        rec_id = request.get("id")
        if rec_id not in self.records:
            raise _DeviceError("not_found", "记录不存在")
        del self.records[rec_id]
        self.deleted.append(rec_id)
        return self._ok(rid, {"deleted": True})

    def _cmd_backup_begin(self, rid, request):
        return self._ok(rid, {"total": len(self.backup_bytes)})

    def _cmd_backup_chunk(self, rid, request):
        offset = request.get("offset")
        length = request.get("len")
        for value, name in ((offset, "offset"), (length, "len")):
            if isinstance(value, bool) or not isinstance(value, int):
                raise _DeviceError("invalid_argument", "%s 必须是整数" % name)
        if offset < 0 or not (1 <= length <= 768):
            raise _DeviceError("invalid_argument", "offset/len 超出范围")
        chunk = self.backup_bytes[offset:offset + length]
        return self._ok(rid, {"offset": offset, "len": len(chunk),
                              "b64": base64.b64encode(chunk).decode("ascii")})

    def _cmd_restore_begin(self, rid, request):
        total = request.get("total")
        if isinstance(total, bool) or not isinstance(total, int):
            raise _DeviceError("invalid_argument", "total 必须是整数")
        if not (192 <= total <= 913536):
            raise _DeviceError("invalid_argument", "备份大小超出范围")
        self.restore_total = total
        self.restore_buf = bytearray()
        self.restore_offset = 0
        return self._ok(rid, {"total": total})

    def _cmd_restore_chunk(self, rid, request):
        if self.restore_total is None:
            raise _DeviceError("invalid_argument", "尚未 restore_begin")
        offset = request.get("offset")
        length = request.get("len")
        b64 = request.get("b64")
        if isinstance(offset, bool) or not isinstance(offset, int) or offset != self.restore_offset:
            raise _DeviceError("invalid_argument", "恢复分块必须严格顺序")
        if isinstance(length, bool) or not isinstance(length, int) or not (1 <= length <= 768):
            raise _DeviceError("invalid_argument", "恢复分块长度必须在 1..768")
        if not isinstance(b64, str):
            raise _DeviceError("invalid_argument", "缺少 b64")
        try:
            raw = base64.b64decode(b64.encode("ascii"), validate=True)
        except Exception:
            raise _DeviceError("invalid_argument", "b64 无效")
        if len(raw) != length:
            raise _DeviceError("invalid_argument", "len 与解码长度不一致")
        if self.restore_offset + length > self.restore_total:
            raise _DeviceError("invalid_argument", "分块超出声明的 total")
        self.restore_buf.extend(raw)
        self.restore_offset += length
        return self._ok(rid, {"received": self.restore_offset})

    def _cmd_restore_commit(self, rid, request):
        if self.restore_total is None:
            raise _DeviceError("invalid_argument", "尚未 restore_begin")
        if len(self.restore_buf) != self.restore_total:
            raise _DeviceError("format", "备份长度与声明不一致")
        if self.commit_fail is not None:
            code, message = self.commit_fail
            raise _DeviceError(code, message)
        if self.expected_restore is not None and bytes(self.restore_buf) != self.expected_restore:
            raise _DeviceError("format", "备份校验失败")
        self.restore_commit_count += 1
        self.locked = True
        if self.disconnect_after_commit and self.transport is not None:
            # 先让响应进入接收缓冲，再让“下一次读取”触发掉线（模拟提交后设备锁定并关闭串口）。
            self.transport._pending_error = pm_protocol.ConnectionLostError(
                "模拟：恢复提交后设备锁定并断开串口")
        return self._ok(rid, {"restored": True, "locked": True})

    def _cmd_restore_abort(self, rid, request):
        self.restore_total = None
        self.restore_buf = bytearray()
        self.restore_offset = 0
        self.restore_abort_count += 1
        return self._ok(rid, {"aborted": True})
