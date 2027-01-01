#!/usr/bin/env python3
"""静态检查板端字库与 UI 文案的一致性（不需要 ESP-IDF，默认也不需要 Pillow）。

检查项：
  1. firmware/main/fonts/fonts.h 声明的字体与 fonts.c 中的字形表一一对应；
  2. 每个字形表的码点升序且不重复，字形数、位图偏移/长度不越界（4bit 字节对齐）；
  3. UI 源码字符串字面量 + 可打印 ASCII + EXTRA_CHARS 的字符集，与每个字体的码点集合完全一致；
     —— 缺字会打印缺失码点；多出/过期字库会提示重新运行 gen_fonts.py。
  4. 若给出 --rebuild（需要 Pillow 与微软雅黑字体），用 gen_fonts.py 在内存中重新生成并与磁盘 font s.c/h 逐字节比较。

用法：
    python firmware/tools/check_glyphs.py
    python firmware/tools/check_glyphs.py --rebuild
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import gen_fonts  # noqa: E402

FONTS_DIR = HERE.parent / "main" / "fonts"


def parse_fonts_c(text: str):
    """返回 {ident: {"glyphs": [(cp, adv, off, w, h, x, y)], "bitmap_bytes": int, "font": (asc,desc,lh,count)}}。"""
    out = {}
    glyph_re = re.compile(r"static const gfx_glyph_t (\w+)_glyphs\[\] = \{(.*?)\n\};", re.S)
    bit_re = re.compile(r"static const uint8_t (\w+)_bitmap\[\] = \{(.*?)\n\};", re.S)
    font_re = re.compile(r"const gfx_font_t (\w+) = \{\s*(\d+),\s*(\d+),\s*(\d+),\s*\d+,\s*(\d+),")
    bitmaps = {m.group(1): len(re.findall(r"0x[0-9A-Fa-f]{2}", m.group(2))) for m in bit_re.finditer(text)}
    for m in glyph_re.finditer(text):
        ident = m.group(1)
        rows = re.findall(r"\{\s*(0x[0-9A-Fa-f]+|\d+),\s*(\d+)u?,\s*(\d+)u?,\s*(\d+)u?,\s*(\d+)u?,\s*(-?\d+),\s*(-?\d+)\s*\}", m.group(2))
        glyphs = [(int(cp, 0), int(adv), int(off), int(w), int(h), int(x), int(y)) for cp, adv, off, w, h, x, y in rows]
        out[ident] = {"glyphs": glyphs, "bitmap_bytes": bitmaps.get(ident, 0)}
    for m in font_re.finditer(text):
        ident = m.group(1)
        if ident in out:
            out[ident]["font"] = (int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)))
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="检查 UI 字库 coverage 与结构")
    ap.add_argument("--rebuild", action="store_true", help="用 gen_fonts 在内存中重新生成并与磁盘文件比较（需要 Pillow+微软雅黑）")
    ap.add_argument("--fonts-dir", default=str(FONTS_DIR))
    args = ap.parse_args()
    fonts_dir = Path(args.fonts_dir)
    fonts_c_path = fonts_dir / "fonts.c"
    fonts_h_path = fonts_dir / "fonts.h"
    errors: list[str] = []
    for p in (fonts_c_path, fonts_h_path):
        if not p.exists():
            print("ERROR: 找不到 %s，请先运行 gen_fonts.py" % p, file=sys.stderr)
            return 2
    fonts_c = fonts_c_path.read_text(encoding="utf-8")
    fonts_h = fonts_h_path.read_text(encoding="utf-8")

    declared = re.findall(r"extern const gfx_font_t (\w+);", fonts_h)
    tables = parse_fonts_c(fonts_c)
    if not declared:
        errors.append("fonts.h 未声明任何字体")
    for ident in declared:
        if ident not in tables:
            errors.append("fonts.h 声明的 %s 在 fonts.c 中没有字形表" % ident)
    for ident in tables:
        if ident not in declared:
            errors.append("fonts.c 中的 %s 未在 fonts.h 声明" % ident)

    chars, literals = gen_fonts.collect_charset()
    expected = sorted(chars)
    expected_set = set(expected)

    for ident in declared:
        t = tables.get(ident)
        if not t:
            continue
        glyphs = t["glyphs"]
        cps = [g[0] for g in glyphs]
        if cps != sorted(cps):
            errors.append("%s 码点未升序" % ident)
        if len(set(cps)) != len(cps):
            errors.append("%s 存在重复码点" % ident)
        got = set(cps)
        missing = sorted(expected_set - got)
        extra = sorted(got - expected_set)
        if missing:
            errors.append("%s 缺少 %d 个字符: %s" % (ident, len(missing), " ".join("U+%04X(%s)" % (cp, chr(cp)) for cp in missing[:20])))
        if extra:
            errors.append("%s 含 %d 个 UI 未使用字符（字库过期，请重跑 gen_fonts.py）: %s" % (ident, len(extra), " ".join("U+%04X(%s)" % (cp, chr(cp)) for cp in extra[:20])))
        bm = t["bitmap_bytes"]
        for cp, adv, off, w, h, x, y in glyphs:
            need = (w * h + 1) // 2
            if off < 0 or off + need > bm:
                errors.append("%s U+%04X 位图越界: off=%d need=%d bitmap=%d" % (ident, cp, off, need, bm))
                break
        if "font" in t:
            asc, desc, lh, count = t["font"]
            if lh != asc + desc:
                errors.append("%s line_height(%d) != ascent(%d)+descent(%d)" % (ident, lh, asc, desc))
            if count != len(glyphs):
                errors.append("%s glyph_count(%d) != 字形表项数(%d)" % (ident, count, len(glyphs)))
        else:
            errors.append("%s 缺少 const gfx_font_t 定义" % ident)
        print("  %-12s %3d 字形, 位图 %6d 字节, 字符集一致=%s" % (ident, len(glyphs), bm, "yes" if not (missing or extra) else "no"))

    print("UI 字符串字面量 %d 条，期望字符集 %d 码点" % (len(literals), len(expected)))

    # 只统计非 ASCII 的 UI 文案字符，便于人工核对
    non_ascii = sorted({ord(c) for _, text in literals for c in text if ord(c) > 0x7E})
    print("UI 非 ASCII 字符 %d 个（均须在以上每个字体中存在）" % len(non_ascii))

    if args.rebuild:
        try:
            fonts = {}
            for ident, path, size, bold, desc in gen_fonts.FONT_SPECS:
                if not Path(path).exists():
                    raise RuntimeError("找不到源字体 %s" % path)
                fonts[ident] = {"data": gen_fonts.build_font(path, size, expected), "desc": desc, "size": size}
            new_h = gen_fonts.emit_header(fonts)
            new_c = gen_fonts.emit_sources(fonts, expected)
            if new_h != fonts_h:
                errors.append("fonts.h 与 gen_fonts.py 重新生成的结果不一致（请重跑生成器）")
            if new_c != fonts_c:
                errors.append("fonts.c 与 gen_fonts.py 重新生成的结果不一致（请重跑生成器）")
            if new_h == fonts_h and new_c == fonts_c:
                print("  --rebuild: 磁盘 fonts.c/h 与生成器输出逐字节一致")
        except Exception as e:  # noqa: BLE001
            errors.append("--rebuild 失败: %s" % e)

    if errors:
        print("\n检查失败：%d 个问题" % len(errors), file=sys.stderr)
        for e in errors:
            print("  - " + e, file=sys.stderr)
        return 1
    print("字形检查通过。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
