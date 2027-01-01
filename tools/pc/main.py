#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ESP32-C3硬件密码管理器 · Windows PC 串口管理工具入口。

运行：
    python tools/pc/main.py

本工具只通过设备的“PC 串口管理”会话工作，不提供解锁、创建库、修改主密码、
清除库或开启管理的功能。
"""
from __future__ import annotations

import os
import sys
from typing import Optional, Sequence


def _bootstrap_path() -> None:
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)


def main(argv: Optional[Sequence[str]] = None) -> int:
    _bootstrap_path()
    try:
        import pm_gui
    except ImportError as exc:
        sys.stderr.write("启动失败：无法加载界面模块（%s）。\n" % exc)
        return 1
    try:
        return int(pm_gui.run_gui())
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
