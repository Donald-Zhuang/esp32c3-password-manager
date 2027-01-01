# -*- coding: utf-8 -*-
"""Tkinter 中文图形界面：ESP32-C3硬件密码管理器 · PC 串口管理工具。

安全边界：
- 只发送管理会话允许的命令（hello/ping/list/get/save/delete/backup_*/restore_*），
  不提供解锁、创建库、修改主密码、清除库或开启管理的按钮或命令；
- 记录列表只保存设备返回的摘要（不含密码）；详情密码默认隐藏，显示 15 秒后自动遮回；
- 长操作（加载列表、备份下载、恢复上传、CSV 导入）在后台线程执行，经 queue 回到 Tk 主线程更新界面；
- 断开/会话结束/关闭窗口时取消后台操作并清空表单、详情、生成器结果、CSV 计划等敏感内存；
- 不写任何日志或临时文件，不记录密码/主密码。
"""
from __future__ import annotations

import queue
import threading
import time
import tkinter as tk
from tkinter import filedialog, font as tkfont, messagebox, ttk
from typing import Any, Dict, List, Optional, Tuple

try:
    from . import pm_model, pm_protocol
except ImportError:  # 作为脚本或直接从 tools/pc 目录导入
    import pm_model
    import pm_protocol

POLL_MS = 40
AUTO_HIDE_MS = 15000
LONG_OPS = ("backup", "restore", "import", "list")
MASK_TEXT = "••••••••（已隐藏）"
EMPTY_PASSWORD_TEXT = "（空）"
NO_MAPPING = "（不导入）"


# ================================================================ 小工具
def _safe_grab(dialog: tk.Toplevel) -> None:
    dialog.update_idletasks()
    try:
        dialog.grab_set()
    except tk.TclError:
        try:
            dialog.after(30, dialog.grab_set)
        except Exception:
            pass


def _short(text: Any, limit: int = 48) -> str:
    value = " ".join(str(text if text is not None else "").split())
    if len(value) <= limit:
        return value
    return value[: max(0, limit - 1)] + "…"


def _make_tree(parent: tk.Misc, columns: List[Tuple[str, str, int, str]], height: int = 8):
    """创建带纵向滚动条的 Treeview。columns: [(key, 标题, 宽度, anchor)]。"""
    frame = ttk.Frame(parent)
    tree = ttk.Treeview(frame, columns=[c[0] for c in columns], show="headings",
                        selectmode="browse", height=height)
    for key, heading, width, anchor in columns:
        tree.heading(key, text=heading)
        tree.column(key, width=width, minwidth=40, anchor=anchor, stretch=(key in ("title", "username", "reason", "note")))
    vsb = ttk.Scrollbar(frame, orient="vertical", command=tree.yview)
    tree.configure(yscrollcommand=vsb.set)
    tree.pack(side="left", fill="both", expand=True)
    vsb.pack(side="right", fill="y")
    return frame, tree


def _generate_or_error(length_text: Any, upper: bool, lower: bool, digits: bool, symbols: bool) -> Tuple[str, str]:
    try:
        length = int(str(length_text).strip())
    except (TypeError, ValueError):
        return "", "密码长度必须是 %d–%d 的整数。" % (pm_model.GEN_MIN_LENGTH, pm_model.GEN_MAX_LENGTH)
    try:
        return pm_model.generate_password(length, upper=upper, lower=lower, digits=digits, symbols=symbols), ""
    except ValueError as exc:
        return "", str(exc)


# ================================================================ 通用确认对话框（默认取消）
def confirm_dialog(parent: tk.Misc, title: str, message: str, confirm_text: str = "确定",
                   require_checkbox: Optional[str] = None, danger: bool = False) -> bool:
    """模态确认对话框：默认按钮与焦点都在“取消”，Esc/回车/关闭窗口均视为取消。"""
    dlg = tk.Toplevel(parent)
    dlg.title(title)
    dlg.resizable(False, False)
    dlg.transient(parent)
    state = {"ok": False}
    body = ttk.Frame(dlg, padding=14)
    body.pack(fill="both", expand=True)
    ttk.Label(body, text=message, justify="left", wraplength=600).pack(anchor="w", fill="x")
    check_var = tk.BooleanVar(value=False)
    confirm_btn: Optional[ttk.Button] = None
    if require_checkbox:
        ttk.Checkbutton(body, text=require_checkbox, variable=check_var, wraplength=580, justify="left",
                        command=lambda: _refresh()).pack(anchor="w", pady=(10, 0))

    def _cancel() -> None:
        state["ok"] = False
        try:
            dlg.grab_release()
        except tk.TclError:
            pass
        dlg.destroy()

    def _confirm() -> None:
        if require_checkbox and not check_var.get():
            return
        state["ok"] = True
        try:
            dlg.grab_release()
        except tk.TclError:
            pass
        dlg.destroy()

    def _refresh() -> None:
        if confirm_btn is not None:
            enabled = (not require_checkbox) or bool(check_var.get())
            confirm_btn.state(["!disabled"] if enabled else ["disabled"])

    buttons = ttk.Frame(body)
    buttons.pack(fill="x", pady=(14, 0))
    confirm_btn = ttk.Button(buttons, text=confirm_text, command=_confirm)
    confirm_btn.pack(side="right")
    if require_checkbox:
        confirm_btn.state(["disabled"])
    cancel_btn = ttk.Button(buttons, text="取消", command=_cancel)
    cancel_btn.pack(side="right", padx=(0, 8))
    dlg.protocol("WM_DELETE_WINDOW", _cancel)
    dlg.bind("<Escape>", lambda _e: _cancel())
    dlg.bind("<Return>", lambda _e: _cancel())
    dlg.bind("<KP_Enter>", lambda _e: _cancel())
    _safe_grab(dlg)
    cancel_btn.focus_set()
    parent.wait_window(dlg)
    return state["ok"]


# ================================================================ 新建/编辑记录对话框
class RecordDialog(tk.Toplevel):
    """新建/编辑记录（字段校验与固件一致；密码默认掩码）。"""

    def __init__(self, parent: tk.Misc, title: str, initial: Optional[Dict[str, Any]] = None,
                 on_generate=None, generator_options: Optional[Dict[str, Any]] = None):
        super().__init__(parent)
        self.title(title)
        self.resizable(True, False)
        self.transient(parent)
        self.result: Optional[Dict[str, Any]] = None
        self._on_generate = on_generate
        self._generator_options = dict(generator_options or {})
        init = dict(initial or {})
        self.var_title = tk.StringVar(value=str(init.get("title") or ""))
        self.var_username = tk.StringVar(value=str(init.get("username") or ""))
        self.var_password = tk.StringVar(value=str(init.get("password") or ""))
        self.var_url = tk.StringVar(value=str(init.get("url") or ""))
        self.var_tags = tk.StringVar(value=str(init.get("tags") or ""))
        self.var_favorite = tk.BooleanVar(value=bool(init.get("favorite", False)))
        self._pwd_show = tk.BooleanVar(value=False)
        self._record_id = str(init.get("id") or "")

        form = ttk.Frame(self, padding=12)
        form.pack(fill="both", expand=True)
        form.columnconfigure(1, weight=1)
        row = 0

        def label(text: str) -> None:
            nonlocal row
            ttk.Label(form, text=text).grid(row=row, column=0, sticky="w", padx=(0, 8), pady=4)

        label("标题（必填，≤128 字节 UTF-8）")
        self.entry_title = ttk.Entry(form, textvariable=self.var_title, width=50)
        self.entry_title.grid(row=row, column=1, sticky="ew", pady=4)
        row += 1

        label("账号（≤128 字节）")
        ttk.Entry(form, textvariable=self.var_username, width=50).grid(row=row, column=1, sticky="ew", pady=4)
        row += 1

        label("密码（≤128 字符，仅可打印 ASCII 或留空）")
        pwd_frame = ttk.Frame(form)
        pwd_frame.grid(row=row, column=1, sticky="ew", pady=4)
        pwd_frame.columnconfigure(0, weight=1)
        self.entry_password = ttk.Entry(pwd_frame, textvariable=self.var_password, show="•", width=34)
        self.entry_password.grid(row=0, column=0, sticky="ew")
        ttk.Checkbutton(pwd_frame, text="显示", variable=self._pwd_show, command=self._toggle_pwd).grid(row=0, column=1, padx=(8, 0))
        ttk.Button(pwd_frame, text="生成密码…", command=self._generate).grid(row=0, column=2, padx=(8, 0))
        row += 1

        label("网址（≤256 字节）")
        ttk.Entry(form, textvariable=self.var_url, width=50).grid(row=row, column=1, sticky="ew", pady=4)
        row += 1

        label("标签（≤128 字节）")
        ttk.Entry(form, textvariable=self.var_tags, width=50).grid(row=row, column=1, sticky="ew", pady=4)
        row += 1

        label("备注（≤1024 字节）")
        self.text_notes = tk.Text(form, height=5, width=50, wrap="word")
        self.text_notes.grid(row=row, column=1, sticky="ew", pady=4)
        notes = str(init.get("notes") or "")
        if notes:
            self.text_notes.insert("1.0", notes)
        row += 1

        ttk.Checkbutton(form, text="收藏", variable=self.var_favorite).grid(row=row, column=1, sticky="w", pady=4)
        row += 1
        ttk.Label(form, text="提示：文本按 UTF-8 字节计长（中文通常每字 3 字节）；密码只允许可打印 ASCII（0x20–0x7E）。",
                  wraplength=560, foreground="#555555").grid(row=row, column=0, columnspan=2, sticky="w", pady=(6, 8))
        row += 1
        buttons = ttk.Frame(form)
        buttons.grid(row=row, column=0, columnspan=2, sticky="e")
        ttk.Button(buttons, text="保存", command=self._save).pack(side="right")
        ttk.Button(buttons, text="取消", command=self._cancel).pack(side="right", padx=(0, 8))

        self.protocol("WM_DELETE_WINDOW", self._cancel)
        self.bind("<Escape>", lambda _e: self._cancel())
        _safe_grab(self)
        self.after(30, lambda: self._focus(self.entry_title))

    @staticmethod
    def _focus(widget: tk.Misc) -> None:
        try:
            widget.focus_set()
        except tk.TclError:
            pass

    def run(self) -> Optional[Dict[str, Any]]:
        self.master.wait_window(self)
        return self.result

    def _toggle_pwd(self) -> None:
        self.entry_password.configure(show="" if self._pwd_show.get() else "•")

    def _generate(self) -> None:
        if self._on_generate is None:
            return
        pwd = self._on_generate(self, self._generator_options)
        if pwd:
            self.var_password.set(pwd)
            self._pwd_show.set(False)
            self._toggle_pwd()

    def _collect(self) -> Dict[str, Any]:
        record: Dict[str, Any] = {
            "title": self.var_title.get(),
            "username": self.var_username.get(),
            "password": self.var_password.get(),
            "url": self.var_url.get(),
            "tags": self.var_tags.get(),
            "notes": self.text_notes.get("1.0", "end-1c"),
            "favorite": bool(self.var_favorite.get()),
        }
        if self._record_id:
            record["id"] = self._record_id
        return record

    def _save(self) -> None:
        record = self._collect()
        errors = pm_model.validate_record(record)
        if errors:
            messagebox.showerror("输入有误", "请修正以下问题：\n" + "\n".join("· " + e for e in errors), parent=self)
            return
        self.result = record
        self._dispose()

    def _cancel(self) -> None:
        self.result = None
        self._dispose()

    def _dispose(self) -> None:
        self.var_password.set("")
        self._on_generate = None
        try:
            self.grab_release()
        except tk.TclError:
            pass
        self.destroy()


# ================================================================ 密码生成器对话框
class GeneratorDialog(tk.Toplevel):
    """独立的密码生成器对话框（用于在记录对话框中生成密码）。"""

    def __init__(self, parent: tk.Misc, initial: Optional[Dict[str, Any]] = None):
        super().__init__(parent)
        self.title("生成密码")
        self.resizable(False, False)
        self.transient(parent)
        init = dict(initial or {})
        self.result: Optional[str] = None
        self._password = ""
        self.var_len = tk.StringVar(value=str(init.get("length", pm_model.GEN_DEFAULT_LENGTH)))
        self.var_upper = tk.BooleanVar(value=bool(init.get("upper", True)))
        self.var_lower = tk.BooleanVar(value=bool(init.get("lower", True)))
        self.var_digits = tk.BooleanVar(value=bool(init.get("digits", True)))
        self.var_symbols = tk.BooleanVar(value=bool(init.get("symbols", False)))
        self.var_show = tk.BooleanVar(value=False)
        self.var_result = tk.StringVar(value="")
        self.var_status = tk.StringVar(value="")

        body = ttk.Frame(self, padding=12)
        body.pack(fill="both", expand=True)
        row1 = ttk.Frame(body)
        row1.pack(fill="x")
        ttk.Label(row1, text="长度（%d–%d）：" % (pm_model.GEN_MIN_LENGTH, pm_model.GEN_MAX_LENGTH)).pack(side="left")
        tk.Spinbox(row1, from_=pm_model.GEN_MIN_LENGTH, to=pm_model.GEN_MAX_LENGTH, width=6,
                   textvariable=self.var_len, command=self._regenerate).pack(side="left", padx=(4, 0))
        row2 = ttk.Frame(body)
        row2.pack(fill="x", pady=(8, 0))
        for text, var in (("大写字母 A-Z", self.var_upper), ("小写字母 a-z", self.var_lower),
                          ("数字 0-9", self.var_digits), ("符号", self.var_symbols)):
            ttk.Checkbutton(row2, text=text, variable=var, command=self._regenerate).pack(side="left", padx=(0, 10))
        row3 = ttk.Frame(body)
        row3.pack(fill="x", pady=(8, 0))
        ttk.Label(row3, text="生成结果：").pack(side="left")
        self.entry_result = ttk.Entry(row3, textvariable=self.var_result, width=36, state="readonly", show="•")
        self.entry_result.pack(side="left", fill="x", expand=True)
        ttk.Checkbutton(row3, text="显示密码", variable=self.var_show, command=self._toggle_show).pack(side="left", padx=(8, 0))
        ttk.Label(body, textvariable=self.var_status, foreground="#b00020").pack(anchor="w", pady=(6, 0))
        buttons = ttk.Frame(body)
        buttons.pack(fill="x", pady=(10, 0))
        self.btn_use = ttk.Button(buttons, text="使用此密码", command=self._use)
        self.btn_use.pack(side="right")
        ttk.Button(buttons, text="取消", command=self._cancel).pack(side="right", padx=(0, 8))
        ttk.Button(buttons, text="重新生成", command=self._regenerate).pack(side="left")

        self.var_len.trace_add("write", lambda *_a: self._regenerate())
        self.protocol("WM_DELETE_WINDOW", self._cancel)
        self.bind("<Escape>", lambda _e: self._cancel())
        self._regenerate()
        _safe_grab(self)
        self.after(30, lambda: self._focus(self.btn_use))

    @staticmethod
    def _focus(widget: tk.Misc) -> None:
        try:
            widget.focus_set()
        except tk.TclError:
            pass

    def _regenerate(self) -> None:
        pwd, err = _generate_or_error(self.var_len.get(), self.var_upper.get(), self.var_lower.get(),
                                      self.var_digits.get(), self.var_symbols.get())
        self._password = pwd
        self.var_result.set(pwd)
        self.var_status.set(err)
        self.btn_use.state(["!disabled"] if pwd else ["disabled"])

    def _toggle_show(self) -> None:
        self.entry_result.configure(show="" if self.var_show.get() else "•")

    def run(self) -> Optional[str]:
        self.master.wait_window(self)
        return self.result

    def _use(self) -> None:
        if not self._password:
            return
        self.result = self._password
        self._dispose()

    def _cancel(self) -> None:
        self.result = None
        self._dispose()

    def _dispose(self) -> None:
        self._password = ""
        self.var_result.set("")
        try:
            self.grab_release()
        except tk.TclError:
            pass
        self.destroy()


# ================================================================ 主应用
class PasswordManagerApp:
    """PC 串口管理工具主窗口。"""

    def __init__(self, root: tk.Tk, transport_factory=None, port_lister=None):
        self.root = root
        self._transport_factory = transport_factory or (lambda port: pm_protocol.SerialTransport(port))
        self._port_lister = port_lister or pm_protocol.list_serial_ports
        self.client: Optional[pm_protocol.ProtocolClient] = None
        self.hello: Optional[Dict[str, Any]] = None
        self._connected_port: Optional[str] = None
        self._capacity: Optional[Dict[str, int]] = None
        self._summaries: List[Dict[str, Any]] = []
        self._record_total = 0
        self._list_loaded = False
        self._iid_map: Dict[str, Dict[str, Any]] = {}
        self._selected_id: Optional[str] = None
        self._selected_summary: Optional[Dict[str, Any]] = None
        self._selected_corrupt = False
        self._detail_record: Optional[Dict[str, Any]] = None
        self._detail_password: Optional[str] = None
        self._hide_after_id = None
        self._pending_select: Optional[str] = None
        self._port_display: Dict[str, str] = {}
        self._busy_kind: Optional[str] = None
        self._task_meta: Dict[str, Any] = {}
        self._cancel_event: Optional[threading.Event] = None
        self._worker: Optional[threading.Thread] = None
        self._queue: "queue.Queue" = queue.Queue()
        self._closing = False
        self._rendering = False
        self._pending_disconnect = False
        self._csv_table = None
        self._csv_plan = None
        self._csv_path: Optional[str] = None
        self._csv_warnings: List[str] = []
        self._csv_mapping_vars: Dict[str, tk.StringVar] = {}
        self._csv_option_maps: Dict[str, Dict[str, Optional[int]]] = {}
        self._csv_combos: List[ttk.Combobox] = []
        self._import_stats = {"total": 0, "success": 0, "failed": 0, "created": 0, "updated": 0, "skipped": 0}
        self._gen_password = ""
        self._gen_updating = False

        self._set_style()
        self._build_ui()
        self._refresh_ports(initial=True)
        self._generate_new_password(initial=True)
        self._reset_backup_ui()
        self._update_info_labels()
        self._update_buttons()
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        self._poll_after_id: Optional[str] = self.root.after(POLL_MS, self._poll_queue)

    # ---------------------------------------------------------------- 外观
    def _set_style(self) -> None:
        try:
            default_font = tkfont.nametofont("TkDefaultFont")
            families = set(tkfont.families(self.root))
            for family in ("Microsoft YaHei UI", "Microsoft YaHei", "PingFang SC", "Noto Sans CJK SC", "SimSun"):
                if family in families:
                    default_font.configure(family=family, size=10)
                    break
            for name in ("TkTextFont", "TkHeadingFont", "TkMenuFont"):
                try:
                    tkfont.nametofont(name).configure(family=default_font.cget("family"), size=10)
                except tk.TclError:
                    pass
        except Exception:
            pass
        self.root.title("ESP32-C3硬件密码管理器 · PC 串口管理工具")
        self.root.geometry("1000x800")
        self.root.minsize(900, 700)

    # ---------------------------------------------------------------- 构建界面
    def _build_ui(self) -> None:
        top = ttk.LabelFrame(self.root, text="连接（仅管理会话：请先在设备上解锁，并从设备菜单开启“PC 串口管理”）", padding=8)
        top.pack(fill="x", padx=10, pady=(10, 4))
        row1 = ttk.Frame(top)
        row1.pack(fill="x")
        ttk.Label(row1, text="串口：").pack(side="left")
        self.port_var = tk.StringVar(value="")
        self.port_combo = ttk.Combobox(row1, state="readonly", width=40, textvariable=self.port_var)
        self.port_combo.pack(side="left")
        self.btn_refresh = ttk.Button(row1, text="刷新串口", command=lambda: self._refresh_ports(initial=False))
        self.btn_refresh.pack(side="left", padx=(6, 0))
        self.btn_connect = ttk.Button(row1, text="连接", command=self._connect)
        self.btn_connect.pack(side="left", padx=(6, 0))
        self.btn_disconnect = ttk.Button(row1, text="断开", command=self._disconnect)
        self.btn_disconnect.pack(side="left", padx=(6, 0))
        self.btn_cancel = ttk.Button(row1, text="取消当前操作", command=self._cancel_current)
        self.btn_cancel.pack(side="left", padx=(18, 0))
        row2 = ttk.Frame(top)
        row2.pack(fill="x", pady=(6, 0))
        self.port_hint_var = tk.StringVar(value="请手工选择串口（本工具绝不自动选择或自动连接）。")
        ttk.Label(row2, textvariable=self.port_hint_var, foreground="#444444").pack(side="left")
        self.status_var = tk.StringVar(value="未连接")
        ttk.Label(row2, textvariable=self.status_var, foreground="#0b5394").pack(side="right")
        self.device_info_var = tk.StringVar(value="未连接：请手工选择串口并点击“连接”。")
        ttk.Label(top, textvariable=self.device_info_var, justify="left", wraplength=940, foreground="#333333").pack(fill="x", pady=(6, 0))

        self.notebook = ttk.Notebook(self.root)
        self.notebook.pack(fill="both", expand=True, padx=10, pady=(0, 10))
        self.tab_records = ttk.Frame(self.notebook, padding=6)
        self.tab_generator = ttk.Frame(self.notebook, padding=6)
        self.tab_backup = ttk.Frame(self.notebook, padding=6)
        self.tab_csv = ttk.Frame(self.notebook, padding=6)
        self.notebook.add(self.tab_records, text="记录管理")
        self.notebook.add(self.tab_generator, text="密码生成器")
        self.notebook.add(self.tab_backup, text="加密备份与恢复")
        self.notebook.add(self.tab_csv, text="CSV 导入")
        self._build_records_tab()
        self._build_generator_tab()
        self._build_backup_tab()
        self._build_csv_tab()

    def _build_records_tab(self) -> None:
        tab = self.tab_records
        self.records_info_var = tk.StringVar(value="记录：— ｜ 容量：—")
        ttk.Label(tab, textvariable=self.records_info_var, foreground="#0b5394").pack(anchor="w", pady=(0, 4))
        search_row = ttk.Frame(tab)
        search_row.pack(fill="x", pady=(0, 4))
        ttk.Label(search_row, text="搜索（标题/账号）：").pack(side="left")
        self.search_var = tk.StringVar(value="")
        ttk.Entry(search_row, textvariable=self.search_var, width=36).pack(side="left")
        ttk.Button(search_row, text="清空搜索", command=lambda: self.search_var.set("")).pack(side="left", padx=(6, 0))
        self.btn_reload = ttk.Button(search_row, text="刷新列表", command=self._reload_records)
        self.btn_reload.pack(side="left", padx=(6, 0))
        ttk.Label(search_row, text="列表按最近修改（updated 降序）显示；列表只含摘要，不含密码。",
                  foreground="#555555").pack(side="left", padx=(10, 0))

        columns = [("fav", "收藏", 46, "center"), ("title", "标题", 250, "w"),
                   ("username", "账号", 190, "w"), ("updated", "更新序号", 80, "center"),
                   ("state", "状态", 60, "center")]
        frame, self.records_tree = _make_tree(tab, columns, height=10)
        frame.pack(fill="both", expand=True)
        self.records_tree.bind("<<TreeviewSelect>>", self._on_select)

        detail = ttk.LabelFrame(tab, text="记录详情（密码默认隐藏，点击“显示密码”后 %d 秒自动遮回）" % (AUTO_HIDE_MS // 1000), padding=8)
        detail.pack(fill="x", pady=(8, 0))
        detail.columnconfigure(1, weight=1)
        detail.columnconfigure(3, weight=1)
        self.detail_vars: Dict[str, tk.StringVar] = {}
        for key in ("title", "username", "url", "tags", "notes", "favorite", "created", "updated", "password", "state"):
            self.detail_vars[key] = tk.StringVar(value="—")

        def put(label: str, key: str, r: int, c: int, span: int = 1, width: int = 60) -> None:
            ttk.Label(detail, text=label).grid(row=r, column=c, sticky="nw", padx=(0 if c == 0 else 14, 4), pady=2)
            ttk.Label(detail, textvariable=self.detail_vars[key], wraplength=width * 7, justify="left").grid(
                row=r, column=c + 1, columnspan=span, sticky="w", pady=2)

        put("标题：", "title", 0, 0, width=36)
        put("收藏：", "favorite", 0, 2, width=24)
        put("账号：", "username", 1, 0, width=36)
        put("网址：", "url", 1, 2, width=24)
        ttk.Label(detail, text="密码：").grid(row=2, column=0, sticky="nw", padx=(0, 4), pady=2)
        pwd_row = ttk.Frame(detail)
        pwd_row.grid(row=2, column=1, columnspan=3, sticky="w", pady=2)
        self.detail_password_label = ttk.Label(pwd_row, textvariable=self.detail_vars["password"], width=40, anchor="w")
        self.detail_password_label.pack(side="left")
        self.btn_show_pwd = ttk.Button(pwd_row, text="显示密码", command=self._toggle_password)
        self.btn_show_pwd.pack(side="left", padx=(8, 0))
        put("标签：", "tags", 3, 0, span=3)
        rules = [("创建：", "created", 4, 0), ("更新：", "updated", 4, 2)]
        for label, key, r, c in rules:
            put(label, key, r, c)
        put("状态：", "state", 5, 0, span=3)
        put("备注：", "notes", 6, 0, span=3)

        actions = ttk.Frame(detail)
        actions.grid(row=7, column=0, columnspan=4, sticky="w", pady=(6, 0))
        self.btn_new = ttk.Button(actions, text="新建记录…", command=lambda: self._new_record())
        self.btn_new.pack(side="left")
        self.btn_edit = ttk.Button(actions, text="编辑…", command=self._edit_record)
        self.btn_edit.pack(side="left", padx=(6, 0))
        self.btn_delete = ttk.Button(actions, text="删除…", command=self._delete_record)
        self.btn_delete.pack(side="left", padx=(6, 0))
        ttk.Label(actions, text="删除记录不可撤销，建议先下载加密备份。", foreground="#555555").pack(side="left", padx=(10, 0))

    def _build_generator_tab(self) -> None:
        tab = self.tab_generator
        info = ("本地生成强随机密码（使用系统安全随机源）。长度为 %d–%d，默认 %d；"
                "至少选择一类字符，每类至少出现一次；只生成非空白可打印 ASCII。" % (
                    pm_model.GEN_MIN_LENGTH, pm_model.GEN_MAX_LENGTH, pm_model.GEN_DEFAULT_LENGTH))
        ttk.Label(tab, text=info, wraplength=940, justify="left").pack(anchor="w", pady=(0, 10))
        row1 = ttk.Frame(tab)
        row1.pack(fill="x", pady=4)
        ttk.Label(row1, text="密码长度：").pack(side="left")
        self.gen_len_var = tk.StringVar(value=str(pm_model.GEN_DEFAULT_LENGTH))
        self.gen_len_spin = tk.Spinbox(row1, from_=pm_model.GEN_MIN_LENGTH, to=pm_model.GEN_MAX_LENGTH,
                                       width=6, textvariable=self.gen_len_var, command=self._generate_new_password)
        self.gen_len_spin.pack(side="left", padx=(4, 0))
        row2 = ttk.Frame(tab)
        row2.pack(fill="x", pady=4)
        self.gen_upper_var = tk.BooleanVar(value=True)
        self.gen_lower_var = tk.BooleanVar(value=True)
        self.gen_digits_var = tk.BooleanVar(value=True)
        self.gen_symbols_var = tk.BooleanVar(value=False)
        for text, var in (("大写字母 A-Z", self.gen_upper_var), ("小写字母 a-z", self.gen_lower_var),
                          ("数字 0-9", self.gen_digits_var), ("符号（!@#$…）", self.gen_symbols_var)):
            ttk.Checkbutton(row2, text=text, variable=var, command=self._generate_new_password).pack(side="left", padx=(0, 14))
        row3 = ttk.Frame(tab)
        row3.pack(fill="x", pady=(10, 4))
        ttk.Label(row3, text="生成结果：").pack(side="left")
        self.gen_result_var = tk.StringVar(value="")
        self.gen_show_var = tk.BooleanVar(value=False)
        self.gen_result_entry = ttk.Entry(row3, textvariable=self.gen_result_var, width=48, state="readonly", show="•")
        self.gen_result_entry.pack(side="left", fill="x", expand=True, padx=(4, 0))
        ttk.Checkbutton(row3, text="显示密码", variable=self.gen_show_var, command=self._toggle_gen_show).pack(side="left", padx=(8, 0))
        self.gen_status_var = tk.StringVar(value="结果默认掩码显示。")
        ttk.Label(tab, textvariable=self.gen_status_var, foreground="#b00020").pack(anchor="w", pady=(6, 0))
        row4 = ttk.Frame(tab)
        row4.pack(fill="x", pady=(10, 0))
        ttk.Button(row4, text="重新生成", command=self._generate_new_password).pack(side="left")
        ttk.Button(row4, text="复制密码到剪贴板", command=self._copy_gen_password).pack(side="left", padx=(6, 0))
        self.btn_gen_new = ttk.Button(row4, text="用此密码新建记录…", command=self._new_record_with_generated)
        self.btn_gen_new.pack(side="left", padx=(6, 0))
        ttk.Label(tab, text="更改长度或字符类别会自动重新生成。生成的密码只保留在内存中；断开连接、会话结束或退出时会清除并清空剪贴板。",
                  foreground="#555555", wraplength=940, justify="left").pack(anchor="w", pady=(12, 0))
        self.gen_len_var.trace_add("write", lambda *_a: self._generate_new_password())

    def _build_backup_tab(self) -> None:
        tab = self.tab_backup
        down = ttk.LabelFrame(tab, text="下载加密备份（.pmsv）", padding=10)
        down.pack(fill="x")
        ttk.Label(down, wraplength=920, justify="left", text=(
            "从设备分块读取加密备份（backup_begin / backup_chunk），按原始二进制顺序保存为 .pmsv。"
            "备份内容由设备加密，本工具不解析明文、不保存任何明文密码；下载失败或取消时不会留下半截文件，也不会改动已有目标文件。")).pack(anchor="w")
        self.backup_progress_var = tk.StringVar(value="尚未开始。")
        ttk.Label(down, textvariable=self.backup_progress_var).pack(anchor="w", pady=(8, 2))
        self.backup_bar = ttk.Progressbar(down, maximum=100, value=0, length=520)
        self.backup_bar.pack(anchor="w", pady=(0, 8))
        self.btn_backup = ttk.Button(down, text="下载加密备份…", command=self._backup_download)
        self.btn_backup.pack(anchor="w")
        ttk.Label(down, text="提示：请把备份文件与主密码分开保存；没有主密码无法从备份恢复。", foreground="#555555").pack(anchor="w", pady=(6, 0))

        restore = ttk.LabelFrame(tab, text="从加密备份恢复（整体替换设备上的全部记录）", padding=10)
        restore.pack(fill="x", pady=(10, 0))
        ttk.Label(restore, wraplength=920, justify="left", text=(
            "选择 .pmsv 文件后，本工具会先检查文件结构并显示文件大小、记录条数与影响摘要，需明确勾选确认后才开始上传"
            "（restore_begin / restore_chunk / restore_commit）。恢复会整体替换设备上的保险库；"
            "提交成功后设备立即锁定并关闭“PC 串口管理”，需要使用创建该备份时的原主密码解锁。"
            "本工具不会也不能代替你解锁，更不会写出主密码。")).pack(anchor="w")
        self.restore_progress_var = tk.StringVar(value="尚未开始。")
        ttk.Label(restore, textvariable=self.restore_progress_var).pack(anchor="w", pady=(8, 2))
        self.restore_bar = ttk.Progressbar(restore, maximum=100, value=0, length=520)
        self.restore_bar.pack(anchor="w", pady=(0, 8))
        self.btn_restore = ttk.Button(restore, text="选择备份并恢复…", command=self._restore_start)
        self.btn_restore.pack(anchor="w")

    def _build_csv_tab(self) -> None:
        tab = self.tab_csv
        ttk.Label(tab, wraplength=940, justify="left", text=(
            "导入本地 CSV（RFC4180，UTF-8；首行是表头，支持常见中英文列名，如 title/name/标题、username/账号、password/密码 等）。"
            "读取后在本地预览列映射与逐行影响，密码列只显示“空/已填写（N 个字符）”，不显示明文。"
            "只有点击“开始导入”并在确认对话框中确认后，才会逐条向设备 save：默认只新增记录；"
            "冲突行（与设备现有记录同标题+账号）默认跳过，也可勾选“覆盖更新”以保留记录 ID 与原有收藏状态更新已有记录；"
            "无效行与同批次重复行永不上传。")).pack(anchor="w", pady=(0, 6))
        top = ttk.Frame(tab)
        top.pack(fill="x")
        self.btn_csv_choose = ttk.Button(top, text="选择 CSV 文件…", command=self._csv_choose)
        self.btn_csv_choose.pack(side="left")
        self.btn_csv_import = ttk.Button(top, text="开始导入…", command=self._csv_start_import)
        self.btn_csv_import.pack(side="left", padx=(6, 0))
        self.csv_conflicts_var = tk.BooleanVar(value=False)
        self.chk_csv_conflicts = ttk.Checkbutton(top, text="覆盖更新设备上同标题+账号的已有记录（保留记录 ID 与原有收藏状态）",
                                                 variable=self.csv_conflicts_var, command=self._render_import_preview)
        self.chk_csv_conflicts.pack(side="left", padx=(10, 0))
        self.csv_source_var = tk.StringVar(value="尚未选择 CSV 文件。")
        ttk.Label(tab, textvariable=self.csv_source_var, foreground="#444444", wraplength=940, justify="left").pack(anchor="w", pady=(6, 0))
        self.csv_error_var = tk.StringVar(value="")
        ttk.Label(tab, textvariable=self.csv_error_var, foreground="#b00020", wraplength=940, justify="left").pack(anchor="w")

        map_box = ttk.LabelFrame(tab, text="列映射（可手工调整；同一列不能映射到多个字段；“标题”必填）", padding=6)
        map_box.pack(fill="x", pady=(4, 4))
        self.csv_map_frame = ttk.Frame(map_box)
        self.csv_map_frame.pack(fill="x")
        self.csv_stats_var = tk.StringVar(value="")
        ttk.Label(tab, textvariable=self.csv_stats_var, foreground="#0b5394", wraplength=940, justify="left").pack(anchor="w", pady=(2, 2))

        preview_box = ttk.LabelFrame(tab, text="导入预览（本地，尚未写入设备）", padding=4)
        preview_box.pack(fill="both", expand=True, pady=(2, 4))
        columns = [("line", "行号", 50, "center"), ("title", "标题", 190, "w"), ("username", "账号", 140, "w"),
                   ("pwd", "密码", 130, "w"), ("result", "结果", 120, "w"), ("reason", "说明", 300, "w")]
        frame, self.csv_preview_tree = _make_tree(preview_box, columns, height=7)
        frame.pack(fill="both", expand=True)
        self.csv_progress_var = tk.StringVar(value="")
        ttk.Label(tab, textvariable=self.csv_progress_var).pack(anchor="w")
        report_box = ttk.LabelFrame(tab, text="导入结果（逐行报告；不显示密码）", padding=4)
        report_box.pack(fill="both", expand=True, pady=(2, 0))
        rcols = [("line", "行号", 50, "center"), ("title", "标题", 200, "w"), ("status", "结果", 70, "center"),
                 ("reason", "原因", 430, "w")]
        rframe, self.csv_report_tree = _make_tree(report_box, rcols, height=5)
        rframe.pack(fill="both", expand=True)

    # ---------------------------------------------------------------- 状态与按钮
    def _status_connected(self, suffix: str = "") -> str:
        base_text = "已连接：%s" % (self._connected_port or "")
        return "%s ｜ %s" % (base_text, suffix) if suffix else base_text

    def _update_busy_visual(self) -> None:
        try:
            self.root.configure(cursor="watch" if self._busy_kind else "")
        except tk.TclError:
            pass

    def _update_info_labels(self) -> None:
        if self.client is None:
            self.records_info_var.set("记录：— ｜ 容量：—")
            self.device_info_var.set("未连接：请手工选择串口并点击“连接”。")
            return
        parts: List[str] = []
        if self._list_loaded:
            if self._record_total != len(self._summaries):
                parts.append("记录：%d 条（设备报告 %d 条）" % (len(self._summaries), self._record_total))
            else:
                parts.append("记录：%d 条" % len(self._summaries))
        else:
            parts.append("记录：尚未加载")
        cap_text = "容量：设备未提供容量信息"
        if self._capacity:
            cap = self._capacity
            pct = (100.0 * cap["used"] / cap["total"]) if cap["total"] else 0.0
            cap_text = "容量：已用 %s / 总量 %s（可用 %s，%.1f%%）" % (
                pm_model.format_bytes(cap["used"]), pm_model.format_bytes(cap["total"]),
                pm_model.format_bytes(cap["free"]), pct)
        parts.append(cap_text)
        self.records_info_var.set(" ｜ ".join(parts))
        hello_text = pm_protocol.format_hello_info(self.hello or {})
        self.device_info_var.set("%s\n%s。空闲超时后设备会自动锁定并结束本会话；会话结束后请回设备重新解锁并开启“PC 串口管理”。" % (hello_text, cap_text))

    def _update_buttons(self) -> None:
        connected = self.client is not None and not self._closing
        idle = self._busy_kind is None
        normal = ["!disabled"]
        disabled = ["disabled"]

        def set_state(widget: tk.Misc, enabled: bool) -> None:
            try:
                widget.state(normal if enabled else disabled)
            except tk.TclError:
                pass

        set_state(self.btn_refresh, idle and not connected)
        set_state(self.btn_connect, idle and not connected)
        set_state(self.btn_disconnect, connected)
        set_state(self.btn_cancel, self._busy_kind in LONG_OPS and not self._closing)
        try:
            self.port_combo.configure(state="readonly" if (idle and not connected) else "disabled")
        except tk.TclError:
            pass
        set_state(self.btn_reload, connected and idle)
        set_state(self.btn_new, connected and idle)
        has_sel = self._selected_summary is not None
        set_state(self.btn_edit, connected and idle and has_sel and not self._selected_corrupt)
        set_state(self.btn_delete, connected and idle and has_sel)
        set_state(self.btn_show_pwd, connected and idle and has_sel and not self._selected_corrupt)
        set_state(self.btn_backup, connected and idle)
        set_state(self.btn_restore, connected and idle)
        set_state(self.btn_csv_choose, connected and idle)
        plan_ok = False
        if connected and idle and self._csv_plan is not None:
            plan_ok = len(self._csv_plan.rows_to_import(bool(self.csv_conflicts_var.get()))) > 0
        set_state(self.btn_csv_import, plan_ok)
        set_state(self.btn_gen_new, idle and bool(self._gen_password))
        combo_state = "readonly" if (connected and idle and self._csv_table is not None) else "disabled"
        for combo in self._csv_combos:
            try:
                combo.configure(state=combo_state)
            except tk.TclError:
                pass
        try:
            self.chk_csv_conflicts.state(normal if (connected and idle and self._csv_plan is not None) else disabled)
        except tk.TclError:
            pass

    def _require_connected(self) -> bool:
        if self.client is None:
            messagebox.showinfo("未连接", "请先手工选择串口并点击“连接”；并确认设备已解锁且已从菜单开启“PC 串口管理”。", parent=self.root)
            return False
        return True

    def _require_ready(self) -> bool:
        if not self._require_connected():
            return False
        if self._busy_kind is not None:
            return False
        return True

    # ---------------------------------------------------------------- 串口枚举与连接
    def _refresh_ports(self, initial: bool = False) -> None:
        try:
            ports = self._port_lister()
        except Exception as exc:
            if isinstance(exc, pm_protocol.PMError):
                message = exc.message
            else:
                message = "枚举串口失败（%s）。" % type(exc).__name__
            self._port_display = {}
            try:
                self.port_combo["values"] = ()
                self.port_var.set("")
            except tk.TclError:
                pass
            self.port_hint_var.set(message)
            if not initial:
                messagebox.showerror("枚举串口失败", message, parent=self.root)
            return
        displays: List[str] = []
        mapping: Dict[str, str] = {}
        for item in ports or []:
            try:
                device = str(item[0] or "").strip()
                desc = str(item[1] or "").strip() if len(item) > 1 else ""
            except Exception:
                continue
            if not device:
                continue
            if desc.lower() in ("n/a", "none"):
                desc = ""
            display = "%s — %s" % (device, desc) if desc else device
            suffix = 2
            while display in mapping:
                display = "%s — %s (%d)" % (device, desc or "串口", suffix)
                suffix += 1
            mapping[display] = device
            displays.append(display)
        self._port_display = mapping
        previous = self.port_var.get()
        try:
            self.port_combo["values"] = displays
            if previous not in displays:
                self.port_var.set("")   # 绝不自动选择任何串口
        except tk.TclError:
            pass
        if displays:
            self.port_hint_var.set("可用串口：%d 个。请手工选择后点击“连接”（本工具绝不自动选择或自动连接）。" % len(displays))
        else:
            self.port_hint_var.set("未发现可用串口。请确认 USB 线已连接设备，然后点击“刷新串口”。")

    def _connect(self) -> None:
        if self._busy_kind is not None or self.client is not None:
            return
        display = self.port_var.get()
        device = self._port_display.get(display, "")
        if not device:
            messagebox.showinfo("请选择串口", "请先在“串口”下拉列表中手工选择一个串口，再点击“连接”。", parent=self.root)
            return

        def task(cancel: threading.Event, post):
            transport = self._transport_factory(device)
            client = pm_protocol.ProtocolClient(transport)
            info = client.connect_serial()
            return client, info

        self.status_var.set("正在连接 %s …" % device)
        started = self._start_task("connect", task, meta={"device": device})
        if not started:
            self.status_var.set("未连接")

    def _disconnect(self) -> None:
        if self.client is None:
            return
        if self._busy_kind is not None:
            self._pending_disconnect = True
            if self._cancel_event is not None:
                self._cancel_event.set()
            self.status_var.set("正在取消当前操作并断开…")
            return
        self._do_disconnect()

    def _do_disconnect(self) -> None:
        self._pending_disconnect = False
        self._clear_session()
        self.status_var.set("已断开")

    def _cancel_current(self) -> None:
        if self._busy_kind in LONG_OPS and self._cancel_event is not None:
            self._cancel_event.set()
            self.status_var.set(self._status_connected("正在取消当前操作…"))

    def _on_close(self) -> None:
        if self._closing:
            return
        self._closing = True
        if self._poll_after_id is not None:
            try:
                self.root.after_cancel(self._poll_after_id)
            except (tk.TclError, ValueError):
                pass
            self._poll_after_id = None
        if self._cancel_event is not None:
            self._cancel_event.set()
        client = self.client
        if client is not None:
            try:
                client.close()
            except Exception:
                pass
        try:
            self._clear_session()
        except Exception:
            pass
        worker = self._worker
        if worker is not None and worker.is_alive():
            worker.join(timeout=0.5)
        try:
            self.root.destroy()
        except tk.TclError:
            pass

    def _clear_clipboard(self) -> None:
        try:
            self.root.clipboard_clear()
        except tk.TclError:
            pass
        except Exception:
            pass

    # ---------------------------------------------------------------- 会话清理
    def _clear_session(self) -> None:
        self._cancel_hide_timer()
        client, self.client = self.client, None
        if client is not None:
            try:
                client.close()
            except Exception:
                pass
        self.hello = None
        self._connected_port = None
        self._capacity = None
        self._summaries = []
        self._record_total = 0
        self._list_loaded = False
        self._selected_id = None
        self._pending_select = None
        self._selected_summary = None
        self._selected_corrupt = False
        self._detail_record = None
        self._detail_password = None
        self._pending_disconnect = False
        self._iid_map = {}
        self._rendering = True
        try:
            self.records_tree.delete(*self.records_tree.get_children())
        except tk.TclError:
            pass
        self._rendering = False
        self._set_detail_blank()
        self._gen_password = ""
        self.gen_result_var.set("")
        self.gen_show_var.set(False)
        try:
            self.gen_result_entry.configure(show="•")
        except tk.TclError:
            pass
        self.gen_status_var.set("会话已结束，已清除生成的密码。点击“重新生成”可再次生成。")
        self._clear_clipboard()
        self._discard_csv_plan(keep_report=False)
        self._import_stats = {"total": 0, "success": 0, "failed": 0, "created": 0, "updated": 0, "skipped": 0}
        self._reset_backup_ui()
        self._update_info_labels()
        self.status_var.set("未连接")
        self._update_buttons()

    def _reset_backup_ui(self) -> None:
        try:
            self.backup_progress_var.set("尚未开始。")
            self.backup_bar.configure(value=0)
            self.restore_progress_var.set("尚未开始。")
            self.restore_bar.configure(value=0)
        except (tk.TclError, AttributeError):
            pass

    # ---------------------------------------------------------------- 后台任务
    def _start_task(self, kind: str, fn, meta: Optional[Dict[str, Any]] = None) -> bool:
        if self._busy_kind is not None or self._closing:
            return False
        self._busy_kind = kind
        self._task_meta = dict(meta or {})
        cancel = threading.Event()
        self._cancel_event = cancel
        q = self._queue

        def post(payload: Dict[str, Any]) -> None:
            q.put(("progress", kind, payload))

        def run() -> None:
            try:
                result = fn(cancel, post)
            except BaseException as exc:  # 异常对象只交给主线程处理，不打印任何内容
                q.put(("error", kind, exc))
            else:
                q.put(("done", kind, result))

        worker = threading.Thread(target=run, name="pm-worker-" + kind, daemon=True)
        self._worker = worker
        self._update_buttons()
        self._update_busy_visual()
        try:
            worker.start()
        except Exception:
            self._worker = None
            self._busy_kind = None
            self._cancel_event = None
            self._task_meta = {}
            self._update_buttons()
            self._update_busy_visual()
            raise
        return True

    def _poll_queue(self) -> None:
        if self._closing:
            return
        try:
            while True:
                msg = self._queue.get_nowait()
                kind_msg = msg[0]
                kind = msg[1]
                if kind_msg == "progress":
                    if kind == self._busy_kind:
                        self._handle_progress(kind, msg[2])
                    continue
                # done / error：先结束忙碌状态，再交给对应处理器（处理器可启动下一项任务）
                meta = self._task_meta
                self._busy_kind = None
                self._task_meta = {}
                self._cancel_event = None
                self._worker = None
                self._update_buttons()
                self._update_busy_visual()
                if kind_msg == "done":
                    self._on_task_done(kind, msg[2], meta)
                else:
                    self._on_task_error(kind, msg[2], meta)
                self._after_task_settled()
        except queue.Empty:
            pass
        if not self._closing:
            try:
                self._poll_after_id = self.root.after(POLL_MS, self._poll_queue)
            except tk.TclError:
                pass

    def _after_task_settled(self) -> None:
        if self._closing:
            return
        if self._pending_disconnect and self._busy_kind is None:
            self._do_disconnect()
            return
        if self._busy_kind is not None or self.client is None:
            return
        if self._pending_select:
            rid = self._pending_select
            self._pending_select = None
            if self._selected_id == rid and not self._selected_corrupt and not self._closing:
                self._load_detail(rid, "detail")

    def _make_list_task(self):
        client = self.client

        def task(cancel: threading.Event, post):
            collected: List[Dict[str, Any]] = []
            offset = 0
            total = 0
            capacity: Optional[Dict[str, int]] = None
            for _ in range(pm_protocol.MAX_PAGES_GUARD):
                if cancel.is_set():
                    raise pm_protocol.OperationCancelled("已取消加载记录。")
                page = client.list_records(offset, pm_protocol.LIST_PAGE_SIZE)
                cap = pm_model.extract_capacity(page)
                if cap is not None:
                    capacity = cap
                records = page["records"]
                total = page["total"]
                collected.extend(records)
                offset += len(records)
                post({"type": "progress", "done": len(collected), "total": max(total, len(collected))})
                if not records or len(collected) >= total:
                    break
            else:
                raise pm_protocol.PMError("分页加载记录次数超过上限，已停止加载。", code="protocol")
            return {"records": collected, "total": total if total >= len(collected) else len(collected),
                    "capacity": capacity}

        return task

    def _reload_records(self) -> None:
        if self.client is None or self._busy_kind is not None:
            return
        self._pending_select = None
        self._start_task("list", self._make_list_task(), meta={"select": None})

    # ---------------------------------------------------------------- 进度与结果处理
    def _handle_progress(self, kind: str, payload: Dict[str, Any]) -> None:
        if payload.get("type") == "row":
            self._on_import_row(payload)
            return
        done = int(payload.get("done", 0) or 0)
        total = int(payload.get("total", 0) or 0)
        pct = int(100 * done / total) if total > 0 else 0
        pct = max(0, min(100, pct))
        if kind == "list":
            self.status_var.set(self._status_connected("正在分页加载记录… %d / %d" % (done, total)))
        elif kind == "backup":
            self.backup_progress_var.set("正在下载加密备份：已接收 %s / %s 字节（%d%%）" % (format(done, ","), format(total, ","), pct))
            self.backup_bar.configure(value=pct)
            self.status_var.set(self._status_connected("正在下载加密备份… %d%%" % pct))
        elif kind == "restore":
            self.restore_progress_var.set("正在上传恢复数据：已发送 %s / %s 字节（%d%%）；请勿断开设备或关闭窗口。" % (format(done, ","), format(total, ","), pct))
            self.restore_bar.configure(value=pct)
            self.status_var.set(self._status_connected("正在恢复备份… %d%%" % pct))

    def _on_task_done(self, kind: str, result: Any, meta: Dict[str, Any]) -> None:
        if kind == "connect":
            client, info = result
            self.client = client
            self.hello = info
            self._connected_port = meta.get("device") or getattr(client.transport, "port", "")
            self._capacity = pm_model.extract_capacity(info)
            self._summaries = []
            self._record_total = 0
            self._list_loaded = False
            self.status_var.set(self._status_connected("正在加载记录…"))
            self._update_info_labels()
            self._update_buttons()
            if not self._pending_disconnect:
                self._start_task("list", self._make_list_task(), meta={"select": None})
            return
        if kind == "list":
            self._summaries = list(result.get("records") or [])
            self._record_total = int(result.get("total", len(self._summaries)))
            self._list_loaded = True
            if result.get("capacity"):
                self._capacity = result["capacity"]
            wanted = meta.get("select")
            if wanted:
                self._selected_id = wanted
            self._update_info_labels()
            self._render_list()
            self.status_var.set(self._status_connected("已加载 %d 条记录" % len(self._summaries)))
            self._update_buttons()
            if not self._pending_disconnect and self._selected_id and not self._selected_corrupt and self._detail_record is None:
                self._load_detail(self._selected_id, "detail")
            return
        if kind == "detail":
            self._on_detail_done(result, meta)
            return
        if kind == "show_password":
            self._on_show_password_done(result, meta)
            return
        if kind in ("save_new", "save_edit"):
            saved = result if isinstance(result, dict) else {}
            saved_id = str(saved.get("id") or "")
            saved["password"] = ""
            self._selected_id = saved_id or None
            self._detail_record = None
            self._detail_password = None
            self._pending_select = None
            self.status_var.set(self._status_connected("记录已保存"))
            if not self._pending_disconnect:
                self._start_task("list", self._make_list_task(), meta={"select": saved_id})
            return
        if kind == "delete":
            self._clear_detail()
            self._selected_id = None
            self.status_var.set(self._status_connected("记录已删除"))
            if not self._pending_disconnect:
                self._start_task("list", self._make_list_task(), meta={"select": None})
            return
        if kind == "backup":
            size = int(result or 0)
            path = meta.get("path") or ""
            self.backup_progress_var.set("下载完成：已保存 %s 字节。" % format(size, ","))
            self.backup_bar.configure(value=100)
            self.status_var.set(self._status_connected("加密备份已保存"))
            messagebox.showinfo(
                "备份完成",
                "加密备份已保存：\n%s\n大小：%s 字节\n\n文件内容为设备返回的加密数据，本工具未写入任何明文。\n请妥善保管备份文件，并与主密码分开保存。" % (
                    path, format(size, ",")),
                parent=self.root)
            return
        if kind == "restore":
            locked = isinstance(result, dict) and result.get("locked") is True
            self._clear_session()
            self.restore_bar.configure(value=100)
            self.restore_progress_var.set("恢复成功：设备已锁定并关闭管理会话。")
            self.status_var.set("未连接（恢复已完成，设备已锁定）")
            messagebox.showinfo(
                "恢复完成",
                "设备已确认恢复成功（restored=true）%s。\n\n"
                "设备随后已锁定并关闭“PC 串口管理”，本工具已断开连接并清空本地缓存和表单。\n\n"
                "请回设备：\n"
                "1. 使用创建该备份时的原主密码解锁（若与当前主密码不同，旧主密码才会生效）；\n"
                "2. 解锁后如需继续管理，请从设备菜单重新开启“PC 串口管理”，再回到本工具手工选择串口连接。" % (
                    "" if locked else "（设备未声明 locked 字段）"),
                parent=self.root)
            return
        if kind == "import":
            self._on_import_done(result)
            return

    def _handle_session_end(self, title: str, message: str, kind: str, meta: Dict[str, Any]) -> None:
        extra = ""
        if kind == "import":
            s = self._import_stats
            unprocessed = max(0, s["total"] - s["success"] - s["failed"])
            extra = "\n\nCSV 导入在完成前中断：已成功 %d 条，失败 %d 条，未处理 %d 条（未处理的行没有被发送）。" % (
                s["success"], s["failed"], unprocessed)
        self._clear_session()
        self.status_var.set("未连接（会话已结束）")
        full = message + extra
        if title == "操作已取消":
            messagebox.showinfo(title, full, parent=self.root)
            self.status_var.set("未连接（已取消，原保险库未被替换）")
        else:
            messagebox.showerror(title or "会话已结束", full, parent=self.root)

    def _on_task_error(self, kind: str, exc: BaseException, meta: Dict[str, Any]) -> None:
        if isinstance(exc, pm_protocol.PMError):
            title = exc.title or "操作失败"
            message = exc.message or str(exc)
            terminating = bool(exc.terminates_session)
        else:
            title = "操作失败"
            message = "发生未预期错误（%s），操作未完成。请重试；若持续出现，请重新连接设备。" % type(exc).__name__
            terminating = False

        if kind == "connect":
            if terminating:
                self._clear_session()
            messagebox.showerror("连接失败", message, parent=self.root)
            if not terminating:
                self.status_var.set("未连接")
            return
        if kind == "list":
            if isinstance(exc, pm_protocol.OperationCancelled):
                self.status_var.set(self._status_connected("已取消加载记录。"))
                return
            if terminating:
                self._handle_session_end(title, message, kind, meta)
                return
            messagebox.showerror("加载记录失败", message, parent=self.root)
            self.status_var.set(self._status_connected("加载记录失败"))
            return
        if terminating:
            self._handle_session_end(title, message, kind, meta)
            return

        if kind == "backup":
            self.backup_bar.configure(value=0)
            if isinstance(exc, pm_protocol.OperationCancelled):
                self.backup_progress_var.set("已取消下载：未生成备份文件。")
                self.status_var.set(self._status_connected("已取消下载加密备份"))
            else:
                self.backup_progress_var.set("下载未完成：未生成备份文件，已有文件未被改动。")
                self.status_var.set(self._status_connected("下载加密备份失败"))
                messagebox.showerror(title, message, parent=self.root)
            return
        if kind == "restore":
            self.restore_bar.configure(value=0)
            if isinstance(exc, pm_protocol.OperationCancelled):
                self.restore_progress_var.set("已取消恢复：设备上的原保险库未被替换。")
                self.status_var.set(self._status_connected("恢复已取消，原保险库未被替换"))
                messagebox.showinfo("已取消恢复", message, parent=self.root)
            else:
                self.restore_progress_var.set("恢复未完成：设备上的原保险库未被替换。")
                self.status_var.set(self._status_connected("恢复未完成，原保险库未被替换"))
                messagebox.showerror(title if title != "操作失败" else "恢复失败", message, parent=self.root)
            return
        if kind == "delete":
            messagebox.showerror(title, message, parent=self.root)
            if self.client is not None and not self._pending_disconnect:
                self._start_task("list", self._make_list_task(), meta={"select": None})
            return
        if kind in ("save_new", "save_edit"):
            messagebox.showerror(title, message, parent=self.root)
            record = meta.get("record")
            if isinstance(record, dict) and record:
                try:
                    self.root.after(30, lambda r=record: self._reopen_record_dialog(r))
                except tk.TclError:
                    pass
            return
        if kind == "import":
            s = self._import_stats
            unprocessed = max(0, s["total"] - s["success"] - s["failed"])
            self.csv_progress_var.set("导入中断：成功 %d 条，失败 %d 条，未处理 %d 条。" % (s["success"], s["failed"], unprocessed))
            messagebox.showerror("导入中断", "%s\n\n已成功 %d 条，失败 %d 条，未处理 %d 条。" % (
                message, s["success"], s["failed"], unprocessed), parent=self.root)
            self._discard_csv_plan(keep_report=True)
            self.status_var.set(self._status_connected("导入中断"))
            if self.client is not None and not self._pending_disconnect:
                self._start_task("list", self._make_list_task(), meta={"select": None})
            return
        if kind == "detail":
            if not isinstance(exc, pm_protocol.OperationCancelled):
                messagebox.showerror(title if title != "操作失败" else "读取详情失败", message, parent=self.root)
            return
        if kind == "show_password":
            if not isinstance(exc, pm_protocol.OperationCancelled):
                self._auto_hide_password()
                messagebox.showerror(title if title != "操作失败" else "无法显示密码", message, parent=self.root)
            return
        messagebox.showerror(title, message, parent=self.root)

    # ---------------------------------------------------------------- 密码生成器
    def _generate_new_password(self, initial: bool = False) -> None:
        if self._closing:
            return
        pwd, err = _generate_or_error(self.gen_len_var.get(), self.gen_upper_var.get(), self.gen_lower_var.get(),
                                      self.gen_digits_var.get(), self.gen_symbols_var.get())
        self._gen_password = pwd
        self.gen_result_var.set(pwd)
        self.gen_status_var.set(err if err else "结果默认掩码显示；更改选项会自动重新生成。")
        self._update_buttons()

    def _toggle_gen_show(self) -> None:
        try:
            self.gen_result_entry.configure(show="" if self.gen_show_var.get() else "•")
        except tk.TclError:
            pass

    def _copy_gen_password(self) -> None:
        if not self._gen_password:
            self.gen_status_var.set("当前没有可复制的密码（请至少选择一类字符并保证长度有效）。")
            return
        try:
            self.root.clipboard_clear()
            self.root.clipboard_append(self._gen_password)
            self.root.update_idletasks()
            self.gen_status_var.set("已复制到剪贴板。注意：其他程序可能读取剪贴板；会话结束或退出时会尝试清空。")
        except tk.TclError:
            self.gen_status_var.set("复制到剪贴板失败。")

    def _generator_options(self) -> Dict[str, Any]:
        return {"length": pm_model.GEN_DEFAULT_LENGTH, "upper": self.gen_upper_var.get(),
                "lower": self.gen_lower_var.get(), "digits": self.gen_digits_var.get(),
                "symbols": self.gen_symbols_var.get()}

    def _on_generate_in_dialog(self, parent: tk.Misc, options: Optional[Dict[str, Any]] = None) -> Optional[str]:
        try:
            length = int(str(self.gen_len_var.get()).strip())
        except (TypeError, ValueError):
            length = pm_model.GEN_DEFAULT_LENGTH
        initial = dict(options or {})
        initial["length"] = length
        dialog = GeneratorDialog(parent, initial)
        return dialog.run()

    def _new_record_with_generated(self) -> None:
        if self._busy_kind is not None or not self._gen_password:
            return
        if not self._require_connected():
            return
        self._new_record(prefill_password=self._gen_password, from_generator=True)

    # ---------------------------------------------------------------- 记录列表与详情
    def _render_list(self) -> None:
        if not hasattr(self, "records_tree"):
            return
        query = self.search_var.get()
        records = pm_model.sort_summaries(pm_model.filter_summaries(self._summaries, query))
        prev_id = self._selected_id
        prev_corrupt = self._selected_corrupt
        self._rendering = True
        found = False
        try:
            self.records_tree.delete(*self.records_tree.get_children())
            self._iid_map = {}
            for index, rec in enumerate(records):
                iid = "rec-%04d" % index
                corrupt = bool(rec.get("corrupt"))
                if corrupt:
                    values = ("", "（记录损坏）", "—", "—", "损坏")
                else:
                    values = ("★" if rec.get("favorite") else "",
                              rec.get("title") or "",
                              rec.get("username") or "",
                              str(rec.get("updated") or "—"),
                              "正常")
                self.records_tree.insert("", "end", iid=iid, values=values)
                self._iid_map[iid] = rec
                if prev_id and rec.get("id") == prev_id and bool(corrupt) == bool(prev_corrupt):
                    self.records_tree.selection_set(iid)
                    self.records_tree.focus(iid)
                    self.records_tree.see(iid)
                    found = True
                    break
        finally:
            self._rendering = False
        if prev_id and not found:
            self._clear_detail()
            self._selected_id = None
            self._pending_select = None
        self._update_buttons()

    def _on_select(self, _event=None) -> None:
        if self._rendering:
            return
        selection = self.records_tree.selection()
        if not selection:
            return
        rec = self._iid_map.get(selection[0])
        if rec is None:
            return
        rid = str(rec.get("id") or "")
        self._selected_summary = rec
        self._selected_id = rid or None
        self._selected_corrupt = bool(rec.get("corrupt"))
        if self._selected_corrupt:
            self._cancel_hide_timer()
            self._detail_password = None
            self._detail_record = None
            self._show_corrupt_detail(rec)
            self._update_buttons()
            return
        if self._busy_kind is not None:
            self._pending_select = rid
            return
        if self._detail_record is not None and self._detail_record.get("id") == rid:
            return
        self._load_detail(rid, "detail")

    def _set_detail_blank(self) -> None:
        for key, var in self.detail_vars.items():
            var.set("—")
        self.detail_vars["password"].set("—")
        try:
            self.btn_show_pwd.configure(text="显示密码")
        except tk.TclError:
            pass

    def _clear_detail(self) -> None:
        self._cancel_hide_timer()
        self._detail_record = None
        self._detail_password = None
        self._selected_summary = None
        self._selected_corrupt = False
        self._set_detail_blank()
        self._update_buttons()

    def _show_corrupt_detail(self, rec: Dict[str, Any]) -> None:
        self._detail_record = None
        self._detail_password = None
        self.detail_vars["title"].set("（记录损坏）")
        self.detail_vars["username"].set("—")
        self.detail_vars["url"].set("—")
        self.detail_vars["tags"].set("—")
        self.detail_vars["notes"].set("—")
        self.detail_vars["favorite"].set("—")
        self.detail_vars["created"].set("—")
        self.detail_vars["updated"].set(str(rec.get("updated") or "—"))
        self.detail_vars["password"].set("—")
        self.detail_vars["state"].set("记录损坏：无法读取或编辑（为避免覆盖，已禁用编辑）；可以删除。")
        try:
            self.btn_show_pwd.configure(text="显示密码")
        except tk.TclError:
            pass

    def _load_detail(self, rid: str, purpose: str) -> None:
        client = self.client
        if client is None or not rid:
            return

        def task(cancel: threading.Event, post):
            return client.get_record(rid)

        if not self._start_task(purpose, task, meta={"id": rid}):
            return

    def _on_detail_done(self, rec: Dict[str, Any], meta: Dict[str, Any]) -> None:
        rid = meta.get("id")
        pwd = str(rec.get("password") or "")
        rec["password"] = ""    # 详情缓存不保存密码；用户点击“显示密码”时再按需读取
        if self.client is None or self._selected_id != rid or self._selected_corrupt or self._closing:
            return
        self._detail_record = rec
        self._detail_password = None
        self._cancel_hide_timer()
        self.detail_vars["title"].set(rec.get("title") or "")
        self.detail_vars["username"].set(rec.get("username") or "")
        self.detail_vars["url"].set(rec.get("url") or "")
        self.detail_vars["tags"].set(rec.get("tags") or "")
        self.detail_vars["notes"].set(rec.get("notes") or "")
        self.detail_vars["favorite"].set("是（★）" if rec.get("favorite") else "否")
        self.detail_vars["created"].set(str(rec.get("created") or "—"))
        self.detail_vars["updated"].set(str(rec.get("updated") or "—"))
        self.detail_vars["state"].set("正常")
        self.detail_vars["password"].set(MASK_TEXT)
        try:
            self.btn_show_pwd.configure(text="显示密码")
        except tk.TclError:
            pass
        self._update_buttons()
        self.status_var.set(self._status_connected("已加载记录详情"))

    def _toggle_password(self) -> None:
        if self._selected_corrupt or not self._selected_id:
            return
        if self._detail_password is not None:
            self._auto_hide_password()
            self.status_var.set(self._status_connected("已隐藏密码"))
            return
        if self._busy_kind is not None or self.client is None:
            return
        self._load_detail(self._selected_id, "show_password")

    def _on_show_password_done(self, rec: Dict[str, Any], meta: Dict[str, Any]) -> None:
        rid = meta.get("id")
        pwd = str(rec.get("password") or "")
        rec["password"] = ""
        if self.client is None or self._selected_id != rid or self._selected_corrupt or self._closing:
            return
        if self._detail_record is None:
            self._detail_record = rec
        self._detail_password = pwd
        self.detail_vars["password"].set(pwd if pwd else EMPTY_PASSWORD_TEXT)
        try:
            self.btn_show_pwd.configure(text="隐藏密码")
        except tk.TclError:
            pass
        self.status_var.set(self._status_connected("密码已显示，%d 秒后自动隐藏" % (AUTO_HIDE_MS // 1000)))
        self._cancel_hide_timer()
        try:
            self._hide_after_id = self.root.after(AUTO_HIDE_MS, self._auto_hide_password)
        except tk.TclError:
            self._hide_after_id = None

    def _cancel_hide_timer(self) -> None:
        if self._hide_after_id is not None:
            try:
                self.root.after_cancel(self._hide_after_id)
            except (tk.TclError, ValueError):
                pass
            self._hide_after_id = None

    def _auto_hide_password(self) -> None:
        self._cancel_hide_timer()
        self._detail_password = None
        if self._selected_corrupt or self._detail_record is None:
            return
        try:
            self.detail_vars["password"].set(MASK_TEXT)
            self.btn_show_pwd.configure(text="显示密码")
        except tk.TclError:
            pass
        if self.client is not None and not self._closing:
            self.status_var.set(self._status_connected("密码已自动隐藏"))

    # ---------------------------------------------------------------- 新建 / 编辑 / 删除
    def _new_record(self, prefill_password: Optional[str] = None, from_generator: bool = False) -> None:
        if self._busy_kind is not None:
            return
        if not self._require_connected():
            return
        initial = {"favorite": False}
        if prefill_password is not None:
            initial["password"] = prefill_password
        dialog = RecordDialog(self.root, "新建记录", initial=initial, on_generate=self._on_generate_in_dialog)
        record = dialog.run()
        if record is None:
            return
        self._submit_save(record, False)

    def _edit_record(self) -> None:
        if self._busy_kind is not None or self._selected_summary is None or self._selected_corrupt:
            return
        if not self._require_connected():
            return
        rid = self._selected_id
        if not rid:
            return
        client = self.client

        def task(cancel: threading.Event, post):
            return client.get_record(rid)

        self._start_task("edit_fetch", task, meta={"id": rid})

    def _open_edit_dialog(self, record: Dict[str, Any]) -> None:
        edit_record = dict(record)
        dialog = RecordDialog(self.root, "编辑记录", initial=edit_record, on_generate=self._on_generate_in_dialog)
        result = dialog.run()
        record["password"] = ""
        edit_record["password"] = ""
        if result is None:
            return
        if self._busy_kind is not None:
            result["password"] = ""
            return
        self._submit_save(result, True)

    def _submit_save(self, record: Dict[str, Any], is_edit: bool) -> None:
        if self.client is None or self._busy_kind is not None:
            record["password"] = ""
            return
        client = self.client
        payload = dict(record)
        payload["password"] = str(record.get("password") or "")
        record["password"] = ""
        kind = "save_edit" if is_edit else "save_new"

        def task(cancel: threading.Event, post):
            return client.save_record(payload)

        started = self._start_task(kind, task, meta={"record": payload})
        if started:
            self.status_var.set(self._status_connected("正在保存记录…"))
        else:
            payload["password"] = ""

    def _reopen_record_dialog(self, record: Dict[str, Any]) -> None:
        if self._closing or self.client is None or self._busy_kind is not None:
            record["password"] = ""
            return
        edit = bool(record.get("id"))
        dialog = RecordDialog(self.root, "编辑记录" if edit else "新建记录", initial=record,
                              on_generate=self._on_generate_in_dialog)
        result = dialog.run()
        record["password"] = ""
        if result is None:
            return
        if self._busy_kind is not None:
            result["password"] = ""
            return
        self._submit_save(result, edit)

    def _delete_record(self) -> None:
        if self._busy_kind is not None or self._selected_summary is None:
            return
        if not self._require_connected():
            return
        summary = self._selected_summary
        rid = self._selected_id
        if not rid:
            return
        if summary.get("corrupt"):
            message = "确定要删除这条已损坏的记录吗？\n\n记录 ID：%s\n删除后无法撤销；建议先下载加密备份。" % rid
        else:
            message = "确定要删除记录《%s》（账号：%s）吗？\n\n记录 ID：%s\n删除后无法撤销；建议先下载加密备份。" % (
                summary.get("title") or "", summary.get("username") or "", rid)
        if not confirm_dialog(self.root, "确认删除记录", message, confirm_text="删除", danger=True):
            self.status_var.set(self._status_connected("已取消删除"))
            return
        client = self.client

        def task(cancel: threading.Event, post):
            return client.delete_record(rid)

        self.status_var.set(self._status_connected("正在删除记录…"))
        self._start_task("delete", task, meta={"id": rid})

    # ---------------------------------------------------------------- 备份与恢复
    def _backup_download(self) -> None:
        if not self._require_ready():
            return
        default_name = "passwords-%s.pmsv" % time.strftime("%Y%m%d-%H%M%S")
        path = filedialog.asksaveasfilename(
            parent=self.root, title="保存加密备份", defaultextension=".pmsv", initialfile=default_name,
            filetypes=[("加密备份文件 (*.pmsv)", "*.pmsv"), ("所有文件", "*.*")])
        if not path:
            return
        client = self.client

        def task(cancel: threading.Event, post):
            return client.download_backup(
                path, progress=lambda done, total: post({"type": "progress", "done": done, "total": total}),
                cancel_event=cancel)

        self.backup_bar.configure(value=0)
        self.backup_progress_var.set("正在准备下载加密备份…")
        if self._start_task("backup", task, meta={"path": path}):
            self.status_var.set(self._status_connected("正在下载加密备份…"))
        else:
            self.backup_progress_var.set("尚未开始。")

    def _restore_start(self) -> None:
        if not self._require_ready():
            return
        path = filedialog.askopenfilename(
            parent=self.root, title="选择要恢复的加密备份（.pmsv）",
            filetypes=[("加密备份文件 (*.pmsv)", "*.pmsv"), ("所有文件", "*.*")])
        if not path:
            return
        try:
            info = pm_model.inspect_backup_file(path)
        except pm_model.BackupFormatError as exc:
            messagebox.showerror("备份文件无效", "%s\n\n未向设备发送任何数据。" % exc, parent=self.root)
            return
        except Exception as exc:
            messagebox.showerror("备份文件无效", "无法检查备份文件（%s）。\n\n未向设备发送任何数据。" % type(exc).__name__, parent=self.root)
            return
        current = len(self._summaries) if self._list_loaded else None
        lines = ["文件：%s" % path, ""] + pm_model.backup_impact_lines(info, current_record_count=current) + [
            "", "确认要开始恢复吗？确认后本工具会立即开始向设备上传，提交成功后设备将锁定。"]
        if not confirm_dialog(
                self.root, "确认恢复（将替换设备上的全部记录）", "\n".join(lines),
                confirm_text="替换并恢复",
                require_checkbox="我已阅读以上影响摘要，明确同意用该备份整体替换设备上的全部记录，并知悉恢复后设备会锁定、需使用创建该备份时的原主密码解锁。"):
            self.status_var.set(self._status_connected("已取消恢复（未向设备发送任何数据）"))
            return
        client = self.client

        def task(cancel: threading.Event, post):
            return client.upload_backup(
                path, progress=lambda done, total: post({"type": "progress", "done": done, "total": total}),
                cancel_event=cancel)

        self.restore_bar.configure(value=0)
        self.restore_progress_var.set("正在准备恢复…")
        if self._start_task("restore", task, meta={"path": path}):
            self.status_var.set(self._status_connected("正在恢复备份…"))
        else:
            self.restore_progress_var.set("尚未开始。")

    # ---------------------------------------------------------------- CSV 导入
    def _csv_choose(self) -> None:
        if not self._require_ready():
            return
        path = filedialog.askopenfilename(
            parent=self.root, title="选择要导入的 CSV 文件（UTF-8，RFC4180）",
            filetypes=[("CSV 文件 (*.csv)", "*.csv"), ("所有文件", "*.*")])
        if not path:
            return
        try:
            table = pm_model.read_csv_file(path)
        except pm_model.CsvImportError as exc:
            messagebox.showerror("无法读取 CSV", str(exc), parent=self.root)
            return
        except Exception as exc:
            messagebox.showerror("无法读取 CSV", "发生未预期错误（%s）。" % type(exc).__name__, parent=self.root)
            return
        mapping, warnings = pm_model.auto_map_columns(table.headers)
        self._csv_table = table
        self._csv_path = path
        self._csv_warnings = list(table.warnings) + list(warnings)
        self._build_csv_mapping_ui(mapping)
        self._import_report_clear()
        self._import_stats = {"total": 0, "success": 0, "failed": 0, "created": 0, "updated": 0, "skipped": 0}
        self.csv_progress_var.set("")
        self.csv_source_var.set("已选择：%s\n共 %d 行数据、%d 列。表头：%s" % (
            path, len(table.rows), len(table.headers), "、".join(h or "（空）" for h in table.headers[:12])))
        self._csv_rebuild_plan(show_errors=False)
        if self._csv_plan is None:
            self.csv_stats_var.set("尚未就绪：请检查列映射错误并按提示调整。")

    def _build_csv_mapping_ui(self, mapping: Dict[str, Optional[int]]) -> None:
        for child in list(self.csv_map_frame.winfo_children()):
            child.destroy()
        self._csv_mapping_vars = {}
        self._csv_option_maps = {}
        self._csv_combos = []
        if self._csv_table is None:
            return
        headers = self._csv_table.headers
        options = [NO_MAPPING] + ["第%d列：%s" % (i + 1, headers[i] if headers[i] else "（空表头）") for i in range(len(headers))]
        labels = {"title": "标题（必填）", "username": "账号", "password": "密码", "url": "网址", "tags": "标签", "notes": "备注"}
        for position, name in enumerate(pm_model.CSV_FIELDS):
            r = position // 2
            c = (position % 2) * 2
            ttk.Label(self.csv_map_frame, text=labels[name] + "：").grid(row=r, column=c, sticky="e", padx=(0 if c == 0 else 14, 4), pady=3)
            var = tk.StringVar(value="")
            option_map: Dict[str, Optional[int]] = {}
            for i, text in enumerate(options):
                option_map[text] = None if i == 0 else i - 1
            idx = mapping.get(name)
            var.set(options[idx + 1] if idx is not None and 0 <= idx < len(headers) else NO_MAPPING)
            combo = ttk.Combobox(self.csv_map_frame, state="readonly", width=30, values=options, textvariable=var)
            combo.grid(row=r, column=c + 1, sticky="ew", pady=3)
            combo.bind("<<ComboboxSelected>>", lambda _e: self._csv_rebuild_plan(show_errors=False))
            self.csv_map_frame.columnconfigure(c + 1, weight=1)
            self._csv_mapping_vars[name] = var
            self._csv_option_maps[name] = option_map
            self._csv_combos.append(combo)

    def _current_mapping(self) -> Dict[str, Optional[int]]:
        mapping: Dict[str, Optional[int]] = {}
        for name in pm_model.CSV_FIELDS:
            var = self._csv_mapping_vars.get(name)
            option_map = self._csv_option_maps.get(name, {})
            mapping[name] = option_map.get(var.get() if var is not None else "", None)
        return mapping

    def _csv_rebuild_plan(self, show_errors: bool = False) -> None:
        if self._csv_table is None:
            self._csv_plan = None
            self._render_import_preview()
            return
        mapping = self._current_mapping()
        try:
            clean = pm_model.validate_mapping(self._csv_table.headers, mapping)
            plan = pm_model.build_import_plan(self._csv_table, clean, self._summaries)
        except pm_model.CsvImportError as exc:
            self._csv_plan = None
            self.csv_error_var.set("列映射有误：%s" % exc)
            self._render_import_preview()
            return
        self._csv_plan = plan
        notes = list(self._csv_warnings)
        self.csv_error_var.set(("提示：" + " ".join(notes)) if notes else "")
        self._render_import_preview()

    def _render_import_preview(self) -> None:
        tree = self.csv_preview_tree
        try:
            tree.delete(*tree.get_children())
        except tk.TclError:
            pass
        plan = self._csv_plan
        if plan is None:
            self.csv_stats_var.set("")
            self._update_buttons()
            return
        include_conflicts = bool(self.csv_conflicts_var.get())
        for row in plan.rows:
            if row.status == "valid":
                result_text = "可新增导入"
            elif row.status == "conflict":
                result_text = "冲突（将覆盖更新）" if include_conflicts else "冲突（默认跳过）"
            elif row.status == "duplicate":
                result_text = "重复（跳过）"
            else:
                result_text = "无效（不导入）"
            tree.insert("", "end", values=(
                row.line_no, _short(row.title, 40), _short(row.username, 26),
                row.password_status, result_text, row.reason))
        selected = plan.rows_to_import(include_conflicts)
        updates = plan.stats.get("conflict", 0) if include_conflicts else 0
        creates = plan.stats.get("valid", 0)
        skipped_conflicts = plan.stats.get("conflict", 0) - updates
        self.csv_stats_var.set(
            "共 %d 行：可新增 %d 行，可覆盖更新已有记录 %d 行，冲突跳过 %d 行，同批重复 %d 行，无效 %d 行；"
            "本次将写入 %d 条（新增 %d，更新 %d）。设备现有摘要 %d 条。" % (
                plan.stats.get("total", 0), creates, updates, skipped_conflicts,
                plan.stats.get("duplicate", 0), plan.stats.get("invalid", 0),
                len(selected), creates, updates, plan.existing_count))
        self._update_buttons()

    def _csv_start_import(self) -> None:
        if not self._require_ready() or self._csv_plan is None:
            return
        plan = self._csv_plan
        include_conflicts = bool(self.csv_conflicts_var.get())
        rows = plan.rows_to_import(include_conflicts)
        if not rows:
            messagebox.showinfo("没有可导入的行", "所有行均为无效或冲突（且未勾选导入冲突行），没有可导入的记录。", parent=self.root)
            return
        skipped_conflicts = plan.stats.get("conflict", 0) - (plan.stats.get("conflict", 0) if include_conflicts else 0)
        creates = plan.stats.get("valid", 0)
        updates = plan.stats.get("conflict", 0) if include_conflicts else 0
        skipped_rows = [row for row in plan.rows if row not in rows]
        skipped_duplicates = plan.stats.get("duplicate", 0)
        skipped_invalid = plan.stats.get("invalid", 0)
        message = (
            "即将向设备逐条保存 %d 条记录：\n"
            "· 新增记录 %d 条；\n"
            "· 覆盖更新已有记录 %d 条（保留记录 ID 与原有收藏状态，保存时显式带 favorite）%s；\n"
            "· 未勾选覆盖的冲突跳过 %d 条；同批重复 %d 条；无效 %d 条（均不上传）。\n\n"
            "在你点击确认之前，本工具没有向设备写入任何数据。" % (
                len(rows), creates, updates,
                "" if include_conflicts else "（当前未勾选，全部跳过）",
                skipped_conflicts, skipped_duplicates, skipped_invalid))
        if not confirm_dialog(self.root, "确认导入 CSV", message, confirm_text="开始导入", danger=True):
            self.status_var.set(self._status_connected("已取消导入（未向设备写入任何数据）"))
            return
        snapshot = [(row.line_no, row.title, dict(row.record or {})) for row in rows]
        total = len(snapshot)
        self._import_stats = {"total": total, "success": 0, "failed": 0, "created": 0, "updated": 0,
                              "skipped": len(skipped_rows)}
        self._import_report_clear()
        for row in skipped_rows:
            reason = row.reason
            if row.status == "invalid":
                reason = "无效行未导入（不上传）：" + reason
            elif row.status == "conflict":
                reason = "冲突行未覆盖（未勾选“覆盖更新”，未上传）：" + reason
            else:
                reason = "重复行未导入（未上传）：" + reason
            try:
                self.csv_report_tree.insert("", "end", values=(row.line_no, _short(row.title, 60), "跳过", reason))
            except tk.TclError:
                pass
        self.csv_progress_var.set("正在准备导入：0 / %d（另有 %d 行跳过，已列在下方结果中）" % (total, len(skipped_rows)))
        client = self.client

        def task(cancel: threading.Event, post):
            stats = {"total": total, "success": 0, "failed": 0, "cancelled": False, "created": 0, "updated": 0}
            for line_no, title, payload in snapshot:
                if cancel.is_set():
                    stats["cancelled"] = True
                    break
                is_update = bool(payload.get("id"))
                try:
                    saved = client.save_record(dict(payload))
                except pm_protocol.PMError as exc:
                    stats["failed"] += 1
                    post({"type": "row", "line_no": line_no, "title": title, "status": "失败", "reason": exc.message})
                    if exc.terminates_session:
                        raise
                    continue
                except Exception as exc:
                    stats["failed"] += 1
                    post({"type": "row", "line_no": line_no, "title": title, "status": "失败",
                          "reason": "未预期错误（%s），已停止导入。" % type(exc).__name__})
                    raise
                stats["success"] += 1
                if is_update:
                    stats["updated"] += 1
                    action = "已覆盖更新已有记录（保留 ID 与原有收藏状态）"
                    action_code = "updated"
                else:
                    stats["created"] += 1
                    action = "已保存为新记录"
                    action_code = "created"
                post({"type": "row", "line_no": line_no, "title": title, "status": "成功",
                      "reason": action, "action": action_code})
            return stats

        self.status_var.set(self._status_connected("正在导入 CSV… 0 / %d" % total))
        if not self._start_task("import", task, meta={"total": total}):
            self.csv_progress_var.set("")

    def _on_import_row(self, payload: Dict[str, Any]) -> None:
        line_no = payload.get("line_no", "")
        status = str(payload.get("status") or "")
        reason = str(payload.get("reason") or "")
        title = _short(payload.get("title"), 60)
        try:
            self.csv_report_tree.insert("", "end", values=(line_no, title, status, reason))
        except tk.TclError:
            pass
        action = str(payload.get("action") or "")
        if status == "成功":
            self._import_stats["success"] += 1
            if action == "updated":
                self._import_stats["updated"] += 1
            else:
                self._import_stats["created"] += 1
        else:
            self._import_stats["failed"] += 1
        s = self._import_stats
        processed = s["success"] + s["failed"]
        text = "正在导入：已处理 %d / %d（成功 %d：新增 %d、更新 %d；失败 %d）" % (
            processed, s["total"], s["success"], s.get("created", 0), s.get("updated", 0), s["failed"])
        self.csv_progress_var.set(text)
        self.status_var.set(self._status_connected(text))

    def _on_import_done(self, result: Any) -> None:
        stats = result if isinstance(result, dict) else {}
        total = int(stats.get("total", self._import_stats["total"]))
        success = int(stats.get("success", self._import_stats["success"]))
        failed = int(stats.get("failed", self._import_stats["failed"]))
        created = int(stats.get("created", self._import_stats.get("created", 0)))
        updated = int(stats.get("updated", self._import_stats.get("updated", 0)))
        skipped = int(self._import_stats.get("skipped", 0))
        cancelled = bool(stats.get("cancelled", False))
        unprocessed = max(0, total - success - failed)
        summary = ("导入%s：成功 %d 条（新增 %d，覆盖更新 %d），失败 %d 条，未处理 %d 条；另有 %d 行跳过未上传（共 %d 行待写入）。\n\n"
                   "逐行结果见“导入结果”列表（含跳过行）；失败原因已逐行列出，不显示密码。") % (
            "已取消" if cancelled else "完成", success, created, updated, failed, unprocessed, skipped, total)
        self.csv_progress_var.set("导入%s：成功 %d 条（新增 %d，覆盖更新 %d），失败 %d 条，未处理 %d 条，跳过 %d 条。" % (
            "已取消" if cancelled else "完成", success, created, updated, failed, unprocessed, skipped))
        self._discard_csv_plan(keep_report=True)
        self.status_var.set(self._status_connected("CSV 导入%s（成功 %d，失败 %d）" % ("已取消" if cancelled else "完成", success, failed)))
        if not self._pending_disconnect:
            self._start_task("list", self._make_list_task(), meta={"select": None})
        if cancelled:
            messagebox.showinfo("导入已取消", summary, parent=self.root)
        elif failed:
            messagebox.showwarning("导入完成（部分失败）", summary, parent=self.root)
        else:
            messagebox.showinfo("导入完成", summary, parent=self.root)

    def _import_report_clear(self) -> None:
        try:
            self.csv_report_tree.delete(*self.csv_report_tree.get_children())
        except (tk.TclError, AttributeError):
            pass

    def _discard_csv_plan(self, keep_report: bool = False) -> None:
        self._csv_table = None
        self._csv_plan = None
        self._csv_path = None
        self._csv_warnings = []
        self._csv_mapping_vars = {}
        self._csv_option_maps = {}
        try:
            for child in list(self.csv_map_frame.winfo_children()):
                child.destroy()
            self.csv_preview_tree.delete(*self.csv_preview_tree.get_children())
        except (tk.TclError, AttributeError):
            pass
        self._csv_combos = []
        try:
            self.csv_source_var.set("尚未选择 CSV 文件。")
            self.csv_error_var.set("")
            self.csv_stats_var.set("")
            self.csv_progress_var.set("")
            self.csv_conflicts_var.set(False)
        except (tk.TclError, AttributeError):
            pass
        if not keep_report:
            self._import_report_clear()
        self._update_buttons()


# ================================================================ 入口辅助
def run_gui(transport_factory=None, port_lister=None) -> int:
    """启动 Tk 主循环（供 main.py 与测试调用）。"""
    try:
        root = tk.Tk()
    except tk.TclError as exc:
        print("无法创建图形界面窗口（Tkinter 不可用或没有图形环境）：%s" % exc)
        return 1
    try:
        app = PasswordManagerApp(root, transport_factory=transport_factory, port_lister=port_lister)
    except Exception as exc:
        try:
            root.destroy()
        except Exception:
            pass
        print("启动图形界面失败：%s" % type(exc).__name__)
        return 1
    root.mainloop()
    return 0
