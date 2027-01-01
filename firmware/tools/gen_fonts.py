#!/usr/bin/env python3
"""生成板端中文 UI 专用字库（fonts.c / fonts.h）。

只收录 firmware/main/ui 下 UI 源码字符串里实际出现的字符 + 可打印 ASCII + 少量格式符号。
微软雅黑（msyh.ttc 常规 / msyhbd.ttc 粗体）作为源字体；输出 4bit 灰度、按码点升序、每字形字节对齐，
与 gfx.h 的 gfx_font_t / gfx_glyph_t 布局一致。

用法：
    python firmware/tools/gen_fonts.py            # 生成到 firmware/main/fonts
    python firmware/tools/gen_fonts.py --check    # 只报告统计与缺字，不写文件
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

from PIL import ImageFont

HERE = Path(__file__).resolve().parent
FW_MAIN = HERE.parent / "main"
UI_DIR = FW_MAIN / "ui"
OUT_DIR = FW_MAIN / "fonts"
UI_SOURCES = [UI_DIR / "ui.c", UI_DIR / "ui.h"]

REGULAR_FONT = "C:/Windows/Fonts/msyh.ttc"
BOLD_FONT = "C:/Windows/Fonts/msyhbd.ttc"

# (C 标识符, 字体文件, 像素大小, 是否粗体, 说明)
FONT_SPECS = [
    ("ui_font_9r", REGULAR_FONT, 9, False, "提示/标签"),
    ("ui_font_10r", REGULAR_FONT, 10, False, "正文/值"),
    ("ui_font_11b", BOLD_FONT, 11, True, "列表项/按钮"),
    ("ui_font_12b", BOLD_FONT, 12, True, "页头/标题"),
]

# UI 里可能经 snprintf 拼出的格式/装饰符号，统一补入（都需字体存在）。
# 管理入口失败诊断会从固件阶段名（web.c/app.c）拼到消息页，阶段名用字也一并收录。
EXTRA_CHARS = ("…•□「」『』：；，。！？（）《》、—·“”‘’↑↓←→★×"
               "阶段参数检查状态停止旧热点设置模式启动等待就绪网页服务注册路由"
               "初始化事件组网络循环创建接口存储关闭前未知")

# ---------------------------------------------------------------------------
# C 字符串字面量提取
# ---------------------------------------------------------------------------

def strip_c_comments(src: str) -> str:
    """去掉 // 与 /* */ 注释，保留字符串/字符字面量原样（换行符替换为空格）。"""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == '"':
            j = i + 1
            while j < n:
                if src[j] == '\\':
                    j += 2
                    continue
                if src[j] == '"':
                    break
                j += 1
            out.append(src[i:j + 1])
            i = j + 1
        elif c == "'":
            j = i + 1
            while j < n:
                if src[j] == '\\':
                    j += 2
                    continue
                if src[j] == "'":
                    break
                j += 1
            out.append(src[i:j + 1])
            i = j + 1
        elif src.startswith("//", i):
            j = src.find("\n", i)
            if j < 0:
                break
            out.append(" ")
            i = j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            if j < 0:
                break
            out.append(" ")
            i = j + 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


_STRING_RE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


def decode_c_string(body: str) -> str:
    """把 C 字符串字面量内容（不含引号）按常见转义解码为文本。"""
    out = []
    i, n = 0, len(body)
    while i < n:
        c = body[i]
        if c != '\\':
            out.append(c)
            i += 1
            continue
        i += 1
        if i >= n:
            break
        e = body[i]
        simple = {"n": "\n", "t": "\t", "r": "\r", "\\": "\\", '"': '"', "'": "'", "?": "?", "a": "\a", "b": "\b", "f": "\f", "v": "\v"}
        if e in simple:
            out.append(simple[e])
            i += 1
        elif e == "x":
            j = i + 1
            while j < n and j < i + 3 and body[j] in "0123456789abcdefABCDEF":
                j += 1
            out.append(chr(int(body[i + 1:j], 16)) if j > i + 1 else "x")
            i = j
        elif e in "01234567":
            j = i
            while j < n and j < i + 3 and body[j] in "01234567":
                j += 1
            out.append(chr(int(body[i:j], 8)))
            i = j
        elif e == "u":
            j = i + 5
            out.append(chr(int(body[i + 1:j], 16)) if j <= n else "")
            i = j
        elif e == "U":
            j = i + 9
            out.append(chr(int(body[i + 1:j], 16)) if j <= n else "")
            i = j
        else:
            out.append(e)
            i += 1
    return "".join(out)


def ui_string_literals() -> list[tuple[str, str]]:
    """返回 [(源文件, 解码后的字面量)]，按源文件顺序。"""
    items = []
    for path in UI_SOURCES:
        if not path.exists():
            continue
        src = strip_c_comments(path.read_text(encoding="utf-8"))
        for m in _STRING_RE.finditer(src):
            items.append((path.name, decode_c_string(m.group(1))))
    return items


def collect_charset() -> tuple[set[int], list[tuple[str, str]]]:
    chars: set[int] = set(range(0x20, 0x7F))
    chars.update(ord(c) for c in EXTRA_CHARS)
    for _, text in ui_string_literals():
        chars.update(ord(c) for c in text)
    # 控制字符与空白不是字形
    chars = {cp for cp in chars if cp >= 0x20 and cp != 0x7F}
    return chars, ui_string_literals()

# ---------------------------------------------------------------------------
# 字形生成
# ---------------------------------------------------------------------------

def pack_4bpp(mask_bytes: bytes) -> bytes:
    out = bytearray()
    for i in range(0, len(mask_bytes), 2):
        hi = (mask_bytes[i] * 15 + 127) // 255
        lo = 0
        if i + 1 < len(mask_bytes):
            lo = (mask_bytes[i + 1] * 15 + 127) // 255
        out.append(((hi & 0x0F) << 4) | (lo & 0x0F))
    return bytes(out)


def build_font(font_path: str, size: int, codepoints: list[int]) -> dict:
    font = ImageFont.truetype(font_path, size, index=0)
    ascent, descent = font.getmetrics()
    glyphs = []
    bitmap = bytearray()
    missing = []
    for cp in codepoints:
        ch = chr(cp)
        try:
            bbox = font.getbbox(ch, anchor="ls")
            mask = font.getmask(ch, mode="L", anchor="ls")
        except Exception:
            missing.append(cp)
            continue
        w, h = mask.size
        if w == 0 or h == 0 or bbox is None:
            # 空白/无墨迹字符（例如空格）：无位图，仅前进宽度
            try:
                advance = int(round(font.getlength(ch) * 16))
            except Exception:
                advance = size * 8
            glyphs.append({"cp": cp, "adv": advance, "w": 0, "h": 0, "x": 0, "y": 0, "off": len(bitmap)})
            continue
        data = pack_4bpp(bytes(mask))
        glyphs.append({
            "cp": cp,
            "adv": int(round(font.getlength(ch) * 16)),
            "w": w,
            "h": h,
            "x": int(bbox[0]),
            "y": int(bbox[1]),
            "off": len(bitmap),
        })
        bitmap.extend(data)
    return {
        "ascent": ascent,
        "descent": descent,
        "glyphs": glyphs,
        "bitmap": bytes(bitmap),
        "missing": missing,
    }

# ---------------------------------------------------------------------------
# 输出
# ---------------------------------------------------------------------------

def fmt_bytes(data: bytes, per_line: int = 24) -> list[str]:
    lines = []
    for i in range(0, len(data), per_line):
        chunk = data[i:i + per_line]
        lines.append("    " + ", ".join("0x%02X" % b for b in chunk) + ",")
    if not lines:
        lines.append("    0x00,")
    return lines


def emit_sources(fonts: dict[str, dict], codepoints: list[int]) -> str:
    c = []
    c.append("/* 自动生成：firmware/tools/gen_fonts.py；请勿手工编辑。 */")
    c.append("/* 源字体：微软雅黑 (msyh.ttc / msyhbd.ttc)。仅包含板端 UI 实际用到的字符。 */")
    c.append('#include "fonts.h"')
    c.append("#include <stddef.h>")
    c.append("")
    total_glyphs = 0
    total_bits = 0
    for ident, spec in fonts.items():
        data = spec["data"]
        glyphs = data["glyphs"]
        total_glyphs += len(glyphs)
        total_bits += len(data["bitmap"])
        c.append("/* %s：%d 个字形，位图 %d 字节 */" % (ident, len(glyphs), len(data["bitmap"])))
        c.append("static const gfx_glyph_t %s_glyphs[] = {" % ident)
        for g in glyphs:
            c.append("    { 0x%04X, %d, %du, %u, %u, %d, %d }," % (
                g["cp"], g["adv"], g["off"], g["w"], g["h"], g["x"], g["y"]))
        c.append("};");
        c.append("static const uint8_t %s_bitmap[] = {" % ident)
        c.extend(fmt_bytes(data["bitmap"]))
        c.append("};");
        c.append("")
    for ident, spec in fonts.items():
        data = spec["data"]
        c.append("const gfx_font_t %s = { %d, %d, %d, 0, %d, %s_glyphs, %s_bitmap };" % (
            ident, data["ascent"], data["descent"], data["ascent"] + data["descent"], len(data["glyphs"]), ident, ident))
    c.append("")
    c.append("bool ui_font_has_glyph(const gfx_font_t *font, uint32_t cp)")
    c.append("{")
    c.append("    uint32_t lo = 0, hi;")
    c.append("    if (font == NULL || font->glyphs == NULL) {")
    c.append("        return false;")
    c.append("    }")
    c.append("    hi = font->glyph_count;")
    c.append("    while (lo < hi) {")
    c.append("        uint32_t mid = lo + (hi - lo) / 2;")
    c.append("        uint32_t cur = font->glyphs[mid].codepoint;")
    c.append("        if (cur == cp) {")
    c.append("            return true;")
    c.append("        }")
    c.append("        if (cur < cp) {")
    c.append("            lo = mid + 1;")
    c.append("        } else {")
    c.append("            hi = mid;")
    c.append("        }")
    c.append("    }")
    c.append("    return false;")
    c.append("}")
    c.append("")
    return "\n".join(c)


def emit_header(fonts: dict[str, dict]) -> str:
    h = []
    h.append("#pragma once")
    h.append("/* 自动生成：firmware/tools/gen_fonts.py；请勿手工编辑。 */")
    h.append("/* 板端 UI 专用中文字库：仅含界面实际用到的字符（ASCII + 中文符号）。 */")
    h.append('#include <stdbool.h>')
    h.append('#include <stdint.h>')
    h.append('#include "gfx.h"')
    h.append("")
    h.append("#ifdef __cplusplus")
    h.append("extern \"C\" {")
    h.append("#endif")
    h.append("")
    for ident, spec in fonts.items():
        h.append("/* %s：%s，%d 个字形 */" % (ident, spec["desc"], len(spec["data"]["glyphs"])))
        h.append("extern const gfx_font_t %s;" % ident)
    h.append("")
    h.append("/* 字库是否包含某码点（按码点升序二分查找）。 */")
    h.append("bool ui_font_has_glyph(const gfx_font_t *font, uint32_t cp);")
    h.append("")
    h.append("#ifdef __cplusplus")
    h.append("}")
    h.append("#endif")
    h.append("")
    return "\n".join(h)


def main() -> int:
    global UI_DIR, UI_SOURCES, OUT_DIR
    ap = argparse.ArgumentParser(description="Generate UI fonts for ESP32-C3 password manager")
    ap.add_argument("--check", action="store_true", help="只检查统计/缺字，不写文件")
    ap.add_argument("--ui-dir", default=str(UI_DIR), help="UI 源码目录")
    ap.add_argument("--out-dir", default=str(OUT_DIR), help="输出目录")
    args = ap.parse_args()

    UI_DIR = Path(args.ui_dir)
    UI_SOURCES = [UI_DIR / "ui.c", UI_DIR / "ui.h"]
    OUT_DIR = Path(args.out_dir)

    chars, literals = collect_charset()
    codepoints = sorted(chars)
    if not (UI_DIR / "ui.c").exists():
        print("ERROR: 找不到 %s" % (UI_DIR / "ui.c"), file=sys.stderr)
        return 2
    print("扫描 UI 字符串 %d 条，字符集 %d 个码点（含全部可打印 ASCII）" % (len(literals), len(codepoints)))

    fonts: dict[str, dict] = {}
    all_missing: list[int] = []
    for ident, path, size, bold, desc in FONT_SPECS:
        if not Path(path).exists():
            print("ERROR: 找不到字体文件 %s" % path, file=sys.stderr)
            return 2
        data = build_font(path, size, codepoints)
        fonts[ident] = {"data": data, "desc": desc, "size": size}
        all_missing.extend(data["missing"])
        print("  %-12s %2dpx %s: %3d 字形, 位图 %6d 字节" % (ident, size, desc, len(data["glyphs"]), len(data["bitmap"])))
        if data["missing"]:
            print("    缺字：%s" % " ".join("U+%04X(%s)" % (cp, chr(cp)) for cp in data["missing"]))

    if all_missing:
        print("ERROR: 源字体缺少 %d 个 UI 字符，请修改 UI 文案或 EXTRA_CHARS。" % len(set(all_missing)), file=sys.stderr)
        return 1

    total_bits = sum(len(f["data"]["bitmap"]) for f in fonts.values())
    total_glyphs = sum(len(f["data"]["glyphs"]) for f in fonts.values())
    print("合计：%d 字形，位图 %d 字节" % (total_glyphs, total_bits))
    if args.check:
        return 0

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    header = emit_header(fonts)
    source = emit_sources(fonts, codepoints)
    (OUT_DIR / "fonts.h").write_text(header, encoding="utf-8", newline="\n")
    (OUT_DIR / "fonts.c").write_text(source, encoding="utf-8", newline="\n")
    print("已写入 %s" % (OUT_DIR / "fonts.h"))
    print("已写入 %s（%d 字节）" % (OUT_DIR / "fonts.c", len(source.encode("utf-8"))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
