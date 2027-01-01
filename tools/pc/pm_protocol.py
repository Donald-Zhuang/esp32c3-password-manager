# -*- coding: utf-8 -*-
"""PC 串口管理协议客户端（规格 docs/design/04-实现规格-M0-M3.md 第 5 节）。

本模块只实现“管理会话”内允许的命令：
hello / ping / list / get / save / delete / backup_begin / backup_chunk /
restore_begin / restore_chunk / restore_commit / restore_abort。

不包含、也不会发送解锁、创建库、修改主密码、清除库或开启管理的命令。
任何日志/异常文本都不包含记录字段、密码或主密码。

传输层抽象为 Transport：
- SerialTransport：真实串口（pyserial 延迟导入，未安装时给出友好中文提示）；
- FakeTransport：主机侧测试用的脚本化传输层（不访问任何真实串口）。
"""
from __future__ import annotations

import base64
import binascii
import json
import os
import threading
import time
from abc import ABC, abstractmethod
from collections import deque
from typing import Any, Callable, Dict, List, Optional

try:  # 作为包导入（tools.pc.pm_protocol）或直接运行（tools/pc 在 sys.path 中）均可
    from . import pm_model
except ImportError:  # pragma: no cover - 取决于导入方式
    import pm_model

PROTOCOL_VERSION = 1
BAUDRATE = 115200
BACKUP_CHUNK_SIZE = 768          # backup_chunk 的 len 上限（规格第 5 节）
RESTORE_CHUNK_SIZE = 768         # restore_chunk 解码后字节数上限
DEFAULT_TIMEOUT = 3.0
MAX_LINE_BYTES = 256 * 1024      # 串口单行上限，超过视为日志噪声并丢弃
LIST_PAGE_SIZE = 10              # 每页摘要条数：设备端每页上限 10，避免 ESP32-C3 堆不足
LIST_LIMIT_MAX = 10              # 设备端 list limit 上限（协议规格同步为 1..10）
MAX_PAGES_GUARD = 20000          # 分页拉取的防御上限（每页最多 10 条 → 20 万条）

MSG_MANAGEMENT_CLOSED = "会话已结束：设备已关闭 PC 串口管理。请回设备重新解锁并开启“PC 串口管理”后再连接。"
MSG_LOCKED = "会话已结束：设备已锁定。请回设备重新解锁并开启“PC 串口管理”后再连接。"
MSG_TIMEOUT = (
    "设备无响应：管理会话可能已经结束（设备锁定、超时、关闭了 PC 串口管理，或尚未开启管理）。"
    "请回设备确认仍处于解锁状态并已从菜单开启“PC 串口管理”，然后重新连接。"
)
MSG_CONNECTION_LOST = (
    "串口连接已断开。若设备仍处于 PC 串口管理，可重新选择串口并连接；"
    "若设备已锁定或已关闭管理，请回设备重新解锁并开启“PC 串口管理”。"
)

# 设备错误码 → 中文映射（不透传设备可能夹带的敏感信息）
ERROR_TEXT = {
    "invalid_argument": "参数无效：设备拒绝了本次输入，请检查字段内容与长度。",
    "not_found": "记录不存在：可能已被删除，或已被备份恢复替换。",
    "locked": MSG_LOCKED,
    "full": "设备存储空间不足：本次未保存。请先下载加密备份，再删除不需要的记录后重试。",
    "invalid_password": "记录密码不符合规则：只允许可打印 ASCII 字符（0x20–0x7E）或留空。",
    "corrupt": "记录已损坏，无法读取或编辑。",
    "crypto": "设备加密操作失败：未修改数据。请重试；若仍失败请重新连接。",
    "io": "设备存储读写失败：未修改数据。请重试。",
    "format": "数据格式校验失败：文件可能损坏、不完整或与设备不匹配；未修改数据。",
    "management_closed": MSG_MANAGEMENT_CLOSED,
    "not_supported": "设备固件不支持该命令或协议版本不兼容。",
    "internal": "设备内部错误：操作未完成。",
}


def friendly_error(code: Any, device_message: Any = None) -> str:
    """把设备错误码映射为中文说明。已知错误码不透传设备 message。"""
    code_text = str(code) if code not in (None, "") else "internal"
    text = ERROR_TEXT.get(code_text)
    if text is not None:
        return text
    result = "设备返回未识别的错误（%s）。" % code_text
    if device_message:
        result += " 设备说明：%s" % str(device_message)[:200]
    return result


# ---------------------------------------------------------------- 异常
class PMError(Exception):
    """本工具所有可预期错误的基类。str(exc) 即中文提示。"""

    code = "internal"
    title = "操作失败"
    terminates_session = False   # True 表示当前管理会话已不可继续，界面必须回到未连接并清空敏感数据

    def __init__(self, message: str, *, code: Optional[str] = None, terminates_session: Optional[bool] = None,
                 title: Optional[str] = None):
        super().__init__(message)
        self.message = message
        if code is not None:
            self.code = code
        if terminates_session is not None:
            self.terminates_session = bool(terminates_session)
        if title is not None:
            self.title = title


class ProtocolError(PMError):
    """设备明确返回 ok:false（非会话结束类错误）。"""

    def __init__(self, code: str, device_message: Any = None):
        self.device_message = device_message
        super().__init__(friendly_error(code, device_message), code=str(code) if code else "internal")


class SessionEndedError(PMError):
    """管理会话已结束：设备返回 locked/management_closed，或设备对请求不再响应（超时）。"""

    title = "会话已结束"
    terminates_session = True

    def __init__(self, message: Optional[str] = None, code: str = "management_closed"):
        super().__init__(message or (MSG_LOCKED if code == "locked" else MSG_MANAGEMENT_CLOSED),
                         code=code, terminates_session=True)


class TransportError(PMError):
    """串口打开失败、pyserial 缺失等本地传输错误。"""

    title = "连接失败"


class ConnectionLostError(TransportError):
    """串口读取/写入失败或已关闭：连接已断开，需要重新连接。"""

    title = "连接已断开"
    terminates_session = True

    def __init__(self, message: Optional[str] = None):
        super().__init__(message or MSG_CONNECTION_LOST, code="connection_lost", terminates_session=True)


class OperationCancelled(PMError):
    """用户在长操作进行中点击了取消。"""

    title = "操作已取消"

    def __init__(self, message: str = "操作已取消。", terminates_session: bool = False):
        super().__init__(message, code="cancelled", terminates_session=terminates_session)


class RestoreCommitUncertain(PMError):
    """已发出 restore_commit，但未收到可判定的响应（连接断开或超时）。"""

    title = "恢复结果未确认"
    terminates_session = True


def _new_protocol_error(text: str) -> PMError:
    return PMError(text, code="protocol")


# ---------------------------------------------------------------- 传输层
class Transport(ABC):
    """按行收发 UTF-8 JSON 的串口抽象。read_line 超时返回 None。"""

    @abstractmethod
    def open(self) -> None: ...

    @abstractmethod
    def close(self) -> None: ...

    @abstractmethod
    def write_line(self, data: bytes) -> None:
        """写入一行（data 不含换行符；实现负责追加换行并刷新）。"""

    @abstractmethod
    def read_line(self, timeout: float) -> Optional[bytes]:
        """读取一行（不含行尾）；在 timeout 秒内没有完整行时返回 None。"""

    @property
    @abstractmethod
    def is_open(self) -> bool: ...


def list_serial_ports() -> List[tuple]:
    """枚举可用串口 [(device, description), ...]。延迟导入 pyserial；只枚举，不打开任何串口。"""
    try:
        from serial.tools import list_ports
    except Exception as exc:  # pyserial 未安装
        raise TransportError("未安装 pyserial，无法枚举串口。请执行：python -m pip install pyserial") from exc
    try:
        ports = list(list_ports.comports())
    except Exception as exc:
        raise TransportError("枚举串口失败：%s" % str(exc)[:160]) from exc
    result: List[tuple] = []
    for item in sorted(ports, key=lambda p: str(getattr(p, "device", ""))):
        device = str(getattr(item, "device", "") or "").strip()
        if not device:
            continue
        description = str(getattr(item, "description", "") or "").strip()
        if description.lower() in ("n/a", "none"):
            description = ""
        result.append((device, description))
    return result


class SerialTransport(Transport):
    """真实串口（115200 8N1）。pyserial 只在 open() 内延迟导入。"""

    def __init__(self, port: str, baudrate: int = BAUDRATE):
        if not isinstance(port, str) or not port.strip():
            raise TransportError("未指定串口：请先手工选择一个串口。")
        self.port = port.strip()
        self.baudrate = int(baudrate)
        self._ser = None
        self._rx = bytearray()
        self._write_lock = threading.Lock()

    @property
    def is_open(self) -> bool:
        ser = self._ser
        try:
            return ser is not None and bool(ser.is_open)
        except Exception:
            return False

    def open(self) -> None:
        if self.is_open:
            return
        try:
            import serial  # 延迟导入：未安装 pyserial 时只影响真正打开串口的操作
        except Exception as exc:
            raise TransportError("未安装 pyserial，无法打开串口。请执行：python -m pip install pyserial") from exc
        try:
            ser = serial.Serial()
            ser.port = self.port
            ser.baudrate = self.baudrate
            ser.bytesize = serial.EIGHTBITS
            ser.parity = serial.PARITY_NONE
            ser.stopbits = serial.STOPBITS_ONE
            ser.timeout = 0.05
            ser.write_timeout = 2.0
            ser.rtscts = False
            ser.dsrdtr = False
            # pyserial 的 open() 会按当前状态配置 DTR/RTS，默认两者都是高电平。
            # 必须在 open() 前置低；否则 Air10X/CH343 的自动复位电路会被触发，
            # ESP32-C3 重启回锁定页（2026-12-31 实机探测已证实）。
            ser.dtr = False
            ser.rts = False
            ser.open()
        except Exception as exc:
            raise TransportError(
                "无法打开串口 %s：%s。请确认串口未被其他程序占用、设备已连接，并已手工选择了正确的串口。"
                % (self.port, str(exc)[:160])
            ) from exc
        try:
            ser.reset_input_buffer()
        except Exception:
            pass
        self._rx.clear()
        self._ser = ser

    def close(self) -> None:
        ser, self._ser = self._ser, None
        self._rx.clear()
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass

    def write_line(self, data: bytes) -> None:
        ser = self._ser
        if ser is None or not self.is_open:
            raise ConnectionLostError(MSG_CONNECTION_LOST)
        try:
            with self._write_lock:
                ser.write(bytes(data) + b"\n")
                ser.flush()
        except Exception as exc:
            self.close()
            raise ConnectionLostError(MSG_CONNECTION_LOST + "（写入串口失败）") from exc

    def read_line(self, timeout: float) -> Optional[bytes]:
        ser = self._ser
        if ser is None or not self.is_open:
            raise ConnectionLostError(MSG_CONNECTION_LOST)
        deadline = time.monotonic() + max(0.0, float(timeout))
        while True:
            index = self._rx.find(b"\n")
            if index >= 0:
                line = bytes(self._rx[:index])
                del self._rx[:index + 1]
                return line.rstrip(b"\r")
            if len(self._rx) > MAX_LINE_BYTES:
                self._rx.clear()   # 丢弃异常长的无换行数据（日志噪声）
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            try:
                waiting = int(getattr(ser, "in_waiting", 0) or 0)
                want = max(1, min(waiting if waiting > 0 else 1, 4096))
                chunk = ser.read(want)
            except Exception as exc:
                self.close()
                raise ConnectionLostError(MSG_CONNECTION_LOST + "（读取串口失败）") from exc
            if chunk:
                self._rx.extend(chunk)
        # 不会到达


class FakeTransport(Transport):
    """主机侧测试用的脚本化传输层：不访问任何真实串口。

    responder(request_dict) 可返回：
    - dict：作为一行 JSON 响应（自动补换行）；
    - str/bytes：原样作为一行加入接收缓冲（可用于注入启动日志/非 JSON 行）；
    - list：上述各项的列表，依次入队（可先放日志噪声再放响应）；
    - None：不响应（模拟设备不响应，客户端将超时）。
    responder 抛出 TransportError 时，错误会在下一次 read_line 抛出（模拟响应前掉线）。
    boot_lines 在 open() 时进入接收缓冲，模拟设备启动日志。
    """

    def __init__(self, responder: Optional[Callable[[Dict[str, Any]], Any]] = None,
                 boot_lines: Optional[List[Any]] = None):
        self.responder = responder
        self.boot_lines = list(boot_lines or [])
        self._rx: deque = deque()
        self._lock = threading.RLock()
        self._open = False
        self._pending_error: Optional[BaseException] = None
        self.writes: List[Dict[str, Any]] = []
        self.raw_writes: List[bytes] = []
        self.open_count = 0
        self.close_count = 0

    @property
    def is_open(self) -> bool:
        return self._open

    def open(self) -> None:
        with self._lock:
            if self._open:
                raise TransportError("模拟串口已经打开。")
            self._open = True
            self.open_count += 1
            self._pending_error = None
            self._rx.clear()
            for item in self.boot_lines:
                self._push(item)

    def close(self) -> None:
        with self._lock:
            if self._open:
                self.close_count += 1
            self._open = False
            self._rx.clear()
            self._pending_error = None

    def _push(self, item: Any) -> None:
        if isinstance(item, dict):
            self._rx.append(json.dumps(item, ensure_ascii=False, separators=(",", ":")).encode("utf-8") + b"\r\n")
        elif isinstance(item, str):
            self._rx.append(item.encode("utf-8"))
        elif isinstance(item, (bytes, bytearray)):
            self._rx.append(bytes(item))
        else:
            raise TypeError("FakeTransport 不支持该响应类型。")

    def simulate_disconnect(self) -> None:
        """模拟拔线：连接立即失效，后续读写抛出 ConnectionLostError。"""
        with self._lock:
            self._open = False
            self._rx.clear()
            self._pending_error = ConnectionLostError(MSG_CONNECTION_LOST)

    def write_line(self, data: bytes) -> None:
        with self._lock:
            if not self._open:
                raise ConnectionLostError(MSG_CONNECTION_LOST)
        if not isinstance(data, (bytes, bytearray)):
            raise TypeError("write_line 需要 bytes")
        if b"\n" in data or b"\r" in data:
            raise ValueError("write_line 的 data 不应包含换行符")
        try:
            request = json.loads(bytes(data).decode("utf-8"))
        except Exception as exc:
            raise ValueError("客户端未发送合法 UTF-8 JSON 行") from exc
        if not isinstance(request, dict) or "id" not in request or "cmd" not in request:
            raise ValueError("请求缺少 id 或 cmd")
        with self._lock:
            self.writes.append(request)
            self.raw_writes.append(bytes(data))
        if self.responder is None:
            return
        try:
            result = self.responder(request)
        except TransportError as exc:
            with self._lock:
                self._pending_error = exc
            return
        if result is None:
            return
        items = result if isinstance(result, (list, tuple)) else [result]
        with self._lock:
            for item in items:
                if item is None:
                    continue
                self._push(item)

    def read_line(self, timeout: float) -> Optional[bytes]:
        with self._lock:
            if self._pending_error is not None and not self._rx:
                exc, self._pending_error = self._pending_error, None
                raise exc
            if not self._open and not self._rx:
                raise ConnectionLostError(MSG_CONNECTION_LOST)
            if self._rx:
                return self._rx.popleft()
        # 没有可读数据：按 timeout 等待，让客户端自己的超时逻辑生效
        time.sleep(max(0.0, float(timeout)))
        with self._lock:
            if self._pending_error is not None:
                exc, self._pending_error = self._pending_error, None
                raise exc
            if self._rx:
                return self._rx.popleft()
            if not self._open:
                raise ConnectionLostError(MSG_CONNECTION_LOST)
        return None


# ---------------------------------------------------------------- 协议客户端
def validate_hello(info: Dict[str, Any]) -> None:
    """校验 hello 响应：协议版本必须为 1，管理模式必须为 serial。"""
    proto = info.get("protocol")
    if proto != PROTOCOL_VERSION:
        raise PMError(
            "设备协议版本不受支持（设备报告 %r，本工具需要 %d）。请确认 PC 工具与固件版本匹配。"
            % (proto, PROTOCOL_VERSION),
            code="not_supported",
        )
    mode = info.get("mode")
    if mode != "serial":
        raise PMError(
            "设备当前未处于“PC 串口管理”模式（设备报告模式：%s）。同一时刻只能开启一个管理入口，"
            "请回设备退出其他管理入口并开启“PC 串口管理”。" % (str(mode),),
            code="management_closed",
            terminates_session=True,
        )


def format_hello_info(info: Dict[str, Any]) -> str:
    """把 hello 信息排版为一行中文状态（不包含任何密钥）。"""
    def text(key, default="未知"):
        value = info.get(key)
        return default if value in (None, "") else str(value)

    parts = [
        "设备：%s" % text("device_id"),
        "固件：%s" % text("fw"),
        "协议：%s" % text("protocol"),
        "管理模式：串口" if info.get("mode") == "serial" else "管理模式：%s" % text("mode"),
    ]
    timeout_s = pm_model._as_nonneg_int(info.get("lock_timeout_s"))
    if timeout_s is not None:
        parts.append("空闲超时：%d 秒" % timeout_s)
    idle_s = pm_model._as_nonneg_int(info.get("idle_remaining_s"))
    if idle_s is not None:
        parts.append("连接时空闲剩余约 %d 秒" % idle_s)
    return " ｜ ".join(parts)


class ProtocolClient:
    """管理协议客户端。所有命令串行执行（RLock），可在后台线程调用。"""

    def __init__(self, transport: Transport, request_timeout: float = DEFAULT_TIMEOUT,
                 chunk_timeout: Optional[float] = None):
        self.transport = transport
        self.request_timeout = float(request_timeout)
        self.chunk_timeout = float(chunk_timeout if chunk_timeout is not None else request_timeout)
        self._lock = threading.RLock()
        self._next_id = 1
        self.hello_info: Optional[Dict[str, Any]] = None
        self.ignored_lines = 0
        self._terminated_reason: Optional[str] = None

    # ------------ 生命周期
    @property
    def is_open(self) -> bool:
        try:
            return bool(self.transport.is_open)
        except Exception:
            return False

    def _terminate(self, message: Optional[str] = None, code: str = "connection_lost") -> None:
        if message:
            self._terminated_reason = message
        try:
            self.transport.close()
        except Exception:
            pass

    def close(self) -> None:
        with self._lock:
            self._terminate(None, "closed")

    def connect_serial(self) -> Dict[str, Any]:
        """打开串口并发送 hello，确认设备处于 PC 串口管理模式。失败时关闭串口并抛出中文错误。"""
        with self._lock:
            if self.is_open:
                raise PMError("串口已经打开。", code="invalid_argument")
            self._terminated_reason = None
            try:
                self.transport.open()
            except TransportError:
                self._terminate(None)
                raise
            try:
                info = self.request("hello")
                validate_hello(info)
            except BaseException:
                self._terminate(self._terminated_reason, "connect_failed")
                raise
            self.hello_info = dict(info)
            return info

    # ------------ 底层请求
    def request(self, cmd: str, params: Optional[Dict[str, Any]] = None, timeout: Optional[float] = None) -> Dict[str, Any]:
        if not isinstance(cmd, str) or not cmd:
            raise ValueError("cmd 必须是非空字符串")
        if params is not None and not isinstance(params, dict):
            raise TypeError("params 必须是字典")
        with self._lock:
            if not self.is_open:
                raise ConnectionLostError(self._terminated_reason or MSG_CONNECTION_LOST)
            # 规格中 get/delete 的记录 id 就是顶层 "id" 字段，设备原样回显该值；
            # 其他命令没有显式 "id" 参数时使用自增整数作为请求 id。
            extra = dict(params) if params else {}
            if "id" in extra:
                req_id = extra.pop("id")
                if not isinstance(req_id, (str, int)) or isinstance(req_id, bool):
                    raise PMError("请求 id 必须是字符串或整数，未发送。", code="invalid_argument")
                if req_id is None or req_id == "":
                    raise PMError("请求 id 不能为空，未发送。", code="invalid_argument")
            else:
                req_id = self._next_id
            self._next_id += 1
            payload: Dict[str, Any] = {"id": req_id, "cmd": cmd}
            payload.update(extra)
            try:
                data = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
            except (TypeError, ValueError) as exc:
                raise PMError("请求参数无法序列化为 JSON，未发送。", code="invalid_argument") from exc
            if b"\n" in data or b"\r" in data:
                raise PMError("请求包含换行符，未发送。", code="invalid_argument")
            try:
                self.transport.write_line(data)
            except TransportError as exc:
                self._terminate(MSG_CONNECTION_LOST, "connection_lost")
                raise ConnectionLostError(MSG_CONNECTION_LOST) from exc
            except Exception as exc:
                self._terminate(MSG_CONNECTION_LOST, "connection_lost")
                raise ConnectionLostError(MSG_CONNECTION_LOST) from exc

            wait = float(timeout if timeout is not None else self.request_timeout)
            deadline = time.monotonic() + max(0.0, wait)
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    self._terminate(MSG_TIMEOUT, "timeout")
                    raise SessionEndedError(MSG_TIMEOUT, code="timeout")
                try:
                    raw = self.transport.read_line(remaining)
                except TransportError as exc:
                    self._terminate(MSG_CONNECTION_LOST, "connection_lost")
                    raise ConnectionLostError(MSG_CONNECTION_LOST) from exc
                except Exception as exc:
                    self._terminate(MSG_CONNECTION_LOST, "connection_lost")
                    raise ConnectionLostError(MSG_CONNECTION_LOST) from exc
                if raw is None:
                    continue
                if isinstance(raw, (bytes, bytearray)):
                    line = bytes(raw).strip()
                    if not line:
                        continue
                    try:
                        text = line.decode("utf-8")
                    except UnicodeDecodeError:
                        self.ignored_lines += 1
                        continue
                else:
                    text = str(raw).strip()
                    if not text:
                        continue
                try:
                    response = json.loads(text)
                except ValueError:
                    self.ignored_lines += 1     # 启动日志等非 JSON 行：忽略
                    continue
                if not isinstance(response, dict) or "ok" not in response:
                    self.ignored_lines += 1
                    continue
                if response.get("id") != req_id:
                    self.ignored_lines += 1     # 其他请求/过期响应：忽略
                    continue
                if response.get("ok") is True:
                    data_obj = response.get("data", {})
                    if not isinstance(data_obj, dict):
                        raise _new_protocol_error("设备响应格式异常：data 不是对象。")
                    return data_obj
                code = response.get("error")
                code_text = str(code) if code not in (None, "") else "internal"
                if code_text in ("locked", "management_closed"):
                    message = MSG_LOCKED if code_text == "locked" else MSG_MANAGEMENT_CLOSED
                    self._terminate(message, code_text)
                    raise SessionEndedError(message, code=code_text)
                raise ProtocolError(code_text, response.get("message"))

    # ------------ 基础命令
    def hello(self) -> Dict[str, Any]:
        info = self.request("hello")
        self.hello_info = dict(info)
        return info

    def ping(self) -> Dict[str, Any]:
        return self.request("ping")

    def list_records(self, offset: int = 0, limit: int = LIST_PAGE_SIZE) -> Dict[str, Any]:
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise ValueError("offset 必须是非负整数")
        if isinstance(limit, bool) or not isinstance(limit, int) or not (1 <= limit <= LIST_LIMIT_MAX):
            raise ValueError("limit 必须在 1..%d 之间" % LIST_LIMIT_MAX)
        data = self.request("list", {"offset": offset, "limit": limit})
        total = pm_model._as_nonneg_int(data.get("total"))
        raw_records = data.get("records")
        if total is None or not isinstance(raw_records, list):
            raise _new_protocol_error("设备返回的记录列表格式异常。")
        if len(raw_records) > limit:
            raise _new_protocol_error("设备返回的记录数超过了请求的 limit。")
        result = dict(data)
        result["total"] = total
        result["offset"] = pm_model._as_nonneg_int(data.get("offset")) if pm_model._as_nonneg_int(data.get("offset")) is not None else offset
        result["limit"] = pm_model._as_nonneg_int(data.get("limit")) if pm_model._as_nonneg_int(data.get("limit")) is not None else limit
        result["records"] = [pm_model.normalize_summary(item) for item in raw_records]
        return result

    def list_all_records(self, page_size: int = LIST_PAGE_SIZE, progress: Optional[Callable[[int, int], None]] = None,
                         cancel_event: Optional[threading.Event] = None) -> List[Dict[str, Any]]:
        """分页拉取全部记录摘要（不含密码）。按设备顺序返回；可随时取消。"""
        if isinstance(page_size, bool) or not isinstance(page_size, int) or not (1 <= page_size <= LIST_LIMIT_MAX):
            raise ValueError("page_size 必须在 1..%d 之间" % LIST_LIMIT_MAX)
        collected: List[Dict[str, Any]] = []
        offset = 0
        total = None
        for _ in range(MAX_PAGES_GUARD):
            if cancel_event is not None and cancel_event.is_set():
                raise OperationCancelled("已取消加载记录。")
            page = self.list_records(offset, page_size)
            page_total = page["total"]
            total = page_total
            records = page["records"]
            collected.extend(records)
            offset += len(records)
            if progress is not None:
                progress(len(collected), max(total, len(collected)))
            if not records or len(collected) >= total:
                break
        else:
            raise _new_protocol_error("分页加载记录次数超过上限，已停止。")
        return collected

    def get_record(self, record_id: str) -> Dict[str, Any]:
        record_id = self._require_id(record_id)
        data = self.request("get", {"id": record_id})
        # 固件（firmware/main/mgmt/command.c handle_get）直接把记录对象放在 data 下；
        # 同时兼容 {"record": {...}} 形式。两种情况都只接受对象。
        if "record" in data:
            record = data.get("record")
            if not isinstance(record, dict):
                raise _new_protocol_error("设备返回的记录格式异常。")
        else:
            record = data
            if not any(key in record for key in ("id", "title")):
                raise _new_protocol_error("设备返回的记录格式异常。")
        normalized = pm_model.normalize_record(record)
        if not normalized["id"]:
            normalized["id"] = record_id
        return normalized

    def save_record(self, record: Dict[str, Any]) -> Dict[str, Any]:
        """校验并逐条保存记录（新建 id 缺省；更新必须带 id，并显式发送 favorite）。"""
        payload = pm_model.prepare_record_payload(record)
        data = self.request("save", {"record": payload})
        # 固件 handle_save 直接把已保存的记录对象放在 data 下；同时兼容 {"record": {...}}。
        saved = data.get("record") if isinstance(data.get("record"), dict) else data
        if not isinstance(saved, dict) or not pm_model._as_text(saved.get("id")):
            raise _new_protocol_error("设备未返回已保存的记录（缺少 id）。")
        normalized = pm_model.normalize_record(saved)
        if not normalized["title"] and "title" not in saved:
            normalized["title"] = payload["title"]
        return normalized

    def delete_record(self, record_id: str) -> Dict[str, Any]:
        record_id = self._require_id(record_id)
        data = self.request("delete", {"id": record_id})
        if data.get("deleted") is not True:
            raise _new_protocol_error("设备未确认删除成功。")
        return data

    @staticmethod
    def _require_id(record_id: Any) -> str:
        if not isinstance(record_id, str) or not record_id:
            raise ValueError("记录 id 必须是非空字符串")
        return record_id

    # ------------ 备份
    def backup_begin(self) -> int:
        data = self.request("backup_begin")
        total = pm_model._as_nonneg_int(data.get("total"))
        if total is None:
            raise _new_protocol_error("设备返回的备份大小格式异常。")
        try:
            pm_model.validate_backup_size(total)
        except pm_model.BackupFormatError as exc:
            raise _new_protocol_error("设备返回的备份大小异常：%s" % exc)
        return total

    def backup_chunk(self, offset: int, length: int) -> bytes:
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise ValueError("backup_chunk 的 offset 必须是非负整数")
        if isinstance(length, bool) or not isinstance(length, int) or not (1 <= length <= BACKUP_CHUNK_SIZE):
            raise ValueError("backup_chunk 的 len 必须在 1..%d 之间" % BACKUP_CHUNK_SIZE)
        data = self.request("backup_chunk", {"offset": offset, "len": length}, timeout=self.chunk_timeout)
        resp_offset = pm_model._as_nonneg_int(data.get("offset"))
        resp_len = pm_model._as_nonneg_int(data.get("len"))
        b64 = data.get("b64")
        if resp_offset != offset or resp_len is None or resp_len > length:
            raise _new_protocol_error("设备返回的备份分块参数与请求不一致，已停止下载。")
        if not isinstance(b64, str):
            raise _new_protocol_error("设备返回的备份分块缺少 Base64 数据。")
        try:
            chunk = base64.b64decode(b64.encode("ascii"), validate=True)
        except (binascii.Error, ValueError, UnicodeEncodeError) as exc:
            raise _new_protocol_error("设备返回的备份分块 Base64 无法解码，已停止下载。") from exc
        if len(chunk) != resp_len:
            raise _new_protocol_error("设备返回的备份分块长度与声明不一致，已停止下载。")
        return chunk

    def download_backup(self, dest_path: str, progress: Optional[Callable[[int, int], None]] = None,
                        cancel_event: Optional[threading.Event] = None,
                        chunk_size: int = BACKUP_CHUNK_SIZE) -> int:
        """下载加密备份并按原始二进制顺序写入 dest_path（.part 临时文件，成功后原子替换）。

        返回写入的总字节数。取消/失败时不会留下半截目标文件，也不会改动已有目标文件。
        """
        if isinstance(chunk_size, bool) or not isinstance(chunk_size, int) or not (1 <= chunk_size <= BACKUP_CHUNK_SIZE):
            raise ValueError("chunk_size 必须在 1..%d 之间" % BACKUP_CHUNK_SIZE)
        total = self.backup_begin()
        try:
            writer = pm_model.BackupWriter(dest_path)
        except OSError as exc:
            raise PMError("无法写入备份文件：%s。未向设备请求数据。" % pm_model.describe_os_error(exc), code="io")
        received = 0
        try:
            while received < total:
                if cancel_event is not None and cancel_event.is_set():
                    raise OperationCancelled("已取消下载加密备份；未保存任何文件。")
                want = min(chunk_size, total - received)
                chunk = self.backup_chunk(received, want)
                if not chunk:
                    raise _new_protocol_error(
                        "设备在备份中途返回了空分块（已接收 %d/%d 字节），已停止下载。" % (received, total)
                    )
                try:
                    writer.write(chunk)
                except OSError as exc:
                    raise PMError("写入备份文件失败：%s。已停止下载。" % pm_model.describe_os_error(exc), code="io") from exc
                received += len(chunk)
                if progress is not None:
                    progress(received, total)
            if cancel_event is not None and cancel_event.is_set():
                raise OperationCancelled("已取消下载加密备份；未保存任何文件。")
            try:
                writer.commit()
            except OSError as exc:
                raise PMError("保存备份文件失败：%s。未生成备份文件。" % pm_model.describe_os_error(exc), code="io") from exc
            return total
        except BaseException:
            writer.discard()
            raise

    # ------------ 恢复
    def restore_begin(self, total: int) -> Dict[str, Any]:
        if isinstance(total, bool) or not isinstance(total, int):
            raise ValueError("total 必须是整数")
        try:
            pm_model.validate_backup_size(total)
        except pm_model.BackupFormatError as exc:
            raise PMError("备份文件大小无效，未发送恢复请求：%s" % exc, code="invalid_argument")
        return self.request("restore_begin", {"total": total})

    def restore_chunk(self, offset: int, chunk: bytes) -> Dict[str, Any]:
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise ValueError("restore_chunk 的 offset 必须是非负整数")
        if not isinstance(chunk, (bytes, bytearray)):
            raise TypeError("restore_chunk 的 chunk 必须是 bytes")
        chunk = bytes(chunk)
        if not (1 <= len(chunk) <= RESTORE_CHUNK_SIZE):
            raise ValueError("restore_chunk 单块解码后必须在 1..%d 字节之间" % RESTORE_CHUNK_SIZE)
        b64 = base64.b64encode(chunk).decode("ascii")
        data = self.request("restore_chunk", {"offset": offset, "len": len(chunk), "b64": b64}, timeout=self.chunk_timeout)
        received = pm_model._as_nonneg_int(data.get("received"))
        if received != offset + len(chunk):
            raise _new_protocol_error(
                "设备确认的接收进度与已发送字节数不一致（设备报告 %r，预期 %d），已停止恢复。"
                % (data.get("received"), offset + len(chunk))
            )
        return data

    def restore_commit(self) -> Dict[str, Any]:
        data = self.request("restore_commit", timeout=self.chunk_timeout)
        if data.get("restored") is not True:
            raise _new_protocol_error("设备未确认恢复成功（缺少 restored=true），无法确定恢复结果。")
        return data

    def restore_abort(self) -> Dict[str, Any]:
        return self.request("restore_abort", timeout=min(self.chunk_timeout, 1.5))

    def _best_effort_abort(self) -> bool:
        """在恢复失败/取消后尽力通知设备放弃临时状态；不掩盖原始错误。"""
        if not self.is_open:
            return False
        try:
            data = self.restore_abort()
            return data.get("aborted") is True
        except Exception:
            return False

    def upload_backup(self, source: Any, progress: Optional[Callable[[int, int], None]] = None,
                      cancel_event: Optional[threading.Event] = None,
                      chunk_size: int = RESTORE_CHUNK_SIZE) -> Dict[str, Any]:
        """把 .pmsv 备份发送到设备：restore_begin → restore_chunk(≤768 解码字节，严格顺序) → restore_commit。

        source 可以是文件路径，也可以是 bytes（测试/本地已校验的数据）。
        提交成功后设备会锁定并关闭管理入口；本方法会主动关闭串口并返回设备响应。
        """
        if isinstance(chunk_size, bool) or not isinstance(chunk_size, int) or not (1 <= chunk_size <= RESTORE_CHUNK_SIZE):
            raise ValueError("chunk_size 必须在 1..%d 之间" % RESTORE_CHUNK_SIZE)
        blob: Optional[bytes] = None
        if isinstance(source, (bytes, bytearray, memoryview)):
            blob = bytes(source)
            length = len(blob)
            path = None
        else:
            path = os.fspath(source)
            try:
                length = os.path.getsize(path)
            except OSError as exc:
                raise PMError("无法读取备份文件：%s。未向设备发送任何数据。" % pm_model.describe_os_error(exc), code="io")
        try:
            pm_model.validate_backup_size(length)
        except pm_model.BackupFormatError as exc:
            raise PMError("备份文件大小无效，未发送恢复请求：%s" % exc, code="invalid_argument")

        self.restore_begin(length)
        sent = 0

        def read_chunk(size: int) -> bytes:
            if blob is not None:
                return blob[sent:sent + size]
            handle = open(path, "rb")
            try:
                handle.seek(sent)
                return handle.read(size)
            finally:
                handle.close()

        try:
            while sent < length:
                if cancel_event is not None and cancel_event.is_set():
                    raise OperationCancelled("已取消恢复。")
                try:
                    piece = read_chunk(min(chunk_size, length - sent))
                except OSError as exc:
                    raise PMError("读取备份文件失败：%s。已停止恢复。" % pm_model.describe_os_error(exc), code="io") from exc
                if not piece:
                    raise PMError(
                        "备份文件在发送途中提前结束（已发送 %d/%d 字节）。文件可能被修改或删除。" % (sent, length),
                        code="io",
                    )
                self.restore_chunk(sent, piece)
                sent += len(piece)
                if progress is not None:
                    progress(sent, length)
            if cancel_event is not None and cancel_event.is_set():
                raise OperationCancelled("已取消恢复。")

            # ---- 提交：成功后设备立即锁定并关闭管理入口；连接断开属预期
            try:
                result = self.restore_commit()
            except (ConnectionLostError, RestoreCommitUncertain):
                self._terminate(
                    "已发送恢复提交，但连接中断，未收到设备确认。请回设备确认：若已锁定，使用创建备份时的主密码解锁。",
                    "restore_uncertain",
                )
                raise RestoreCommitUncertain(
                    "已发送恢复提交，但未收到设备的确认（串口连接断开或设备无响应）。恢复可能已经成功并使设备锁定；"
                    "请回设备确认：若设备已锁定，请使用创建该备份时的主密码解锁；若设备仍可管理，请重新连接并检查记录后再决定是否重试。"
                )
            except SessionEndedError as exc:
                if exc.code == "timeout":
                    self._terminate(
                        "已发送恢复提交，但设备未在限定时间内确认。请回设备确认是否已锁定，并使用创建备份时的主密码解锁。",
                        "restore_uncertain",
                    )
                    raise RestoreCommitUncertain(
                        "已发送恢复提交，但设备未在限定时间内返回确认（可能已成功提交并锁定）。请回设备确认："
                        "若设备已锁定，请使用创建该备份时的主密码解锁；若设备仍可管理，请重新连接并检查记录后再决定是否重试。"
                    ) from exc
                # 设备明确拒绝（locked / management_closed）：未提交，原保险库不受影响
                raise
            except ProtocolError as exc:
                # 设备明确拒绝提交：原库未变；尝试放弃设备上的恢复临时状态
                aborted = self._best_effort_abort()
                suffix = (
                    "已请求设备放弃本次恢复的临时数据，原保险库未被替换。"
                    if aborted else
                    "未能确认设备已放弃本次恢复的临时数据；原保险库未被替换，可重新连接后再试。"
                )
                wrapped = PMError("%s %s" % (exc.message, suffix), code=exc.code)
                wrapped._abort_done = True  # type: ignore[attr-defined]  # 外层不再重复发送 restore_abort
                raise wrapped from exc

            if result.get("locked") is not True:
                # 设备确认 restored=true 但未声明 locked：按成功处理，但仍结束本地会话
                result = dict(result)
            self._terminate("恢复已提交，设备已锁定并结束管理会话。", "restore_committed")
            return result

        except (OperationCancelled, PMError, OSError) as exc:
            if isinstance(exc, PMError) and (exc.code == "restore_uncertain" or getattr(exc, "_abort_done", False)):
                raise
            # 提交阶段之外（或明确拒绝）的失败：原保险库未被替换
            if isinstance(exc, RestoreCommitUncertain):
                raise
            aborted = self._best_effort_abort()
            if isinstance(exc, OperationCancelled):
                if aborted:
                    raise OperationCancelled(
                        "已取消恢复：设备上的原保险库未被替换，临时接收的数据已放弃。", terminates_session=False
                    ) from exc
                terminated = not self.is_open
                message = "已取消恢复：设备上的原保险库未被替换。"
                if terminated:
                    message += " 连接已断开或设备无响应，未能通知设备放弃临时恢复数据（重新开始恢复时会被覆盖，不影响原保险库）。"
                else:
                    message += " 未能确认设备已放弃临时恢复数据（不影响原保险库，重新开始恢复时会重新初始化）。"
                raise OperationCancelled(message, terminates_session=terminated) from exc
            if isinstance(exc, PMError) and exc.terminates_session:
                raise
            # 在错误信息后补充“原库未被替换”的结论，便于界面直接展示
            note = "（恢复未完成：设备上的原保险库未被替换。）" if not isinstance(exc, OSError) else ""
            if note and note not in str(exc):
                raise PMError("%s %s" % (str(exc), note), code=getattr(exc, "code", "internal"), title="恢复失败") from exc
            if isinstance(exc, OSError):
                raise PMError("读取备份文件失败：%s。已停止恢复。" % pm_model.describe_os_error(exc), code="io", title="恢复失败") from exc
            raise
