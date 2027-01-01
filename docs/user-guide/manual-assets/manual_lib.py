# -*- coding: utf-8 -*-
"""Reusable layout helpers for the illustrated password-manager manual."""
from pathlib import Path
import re
from docx import Document
from docx.shared import Cm, Pt, RGBColor
from docx.enum.text import WD_ALIGN_PARAGRAPH, WD_TAB_ALIGNMENT, WD_TAB_LEADER
from docx.enum.table import WD_TABLE_ALIGNMENT, WD_ALIGN_VERTICAL
from docx.enum.section import WD_SECTION
from docx.oxml import OxmlElement
from docx.oxml.ns import qn

BODY_FONT = "Microsoft YaHei"
CODE_FONT = "Consolas"
NAVY = "0B1F33"
TEAL = "0F766E"
TEAL_BRIGHT = "0D9488"
AMBER = "B45309"
RED = "B91C1C"
GRAY = "475569"
TEXT = "1F2937"
LIGHT = "F1F5F9"
BORDER = "D8E0E8"

PAGE_W = 16.6  # cm usable width


def _set_rfonts(rpr, font):
    rfonts = rpr.find(qn("w:rFonts"))
    if rfonts is None:
        rfonts = OxmlElement("w:rFonts")
        rpr.insert(0, rfonts)
    for key in ("w:ascii", "w:hAnsi", "w:eastAsia", "w:cs"):
        rfonts.set(qn(key), font)


def style_run(run, size=None, bold=None, color=None, font=None, italic=None):
    font = font or BODY_FONT
    run.font.name = font
    _set_rfonts(run._element.get_or_add_rPr(), font)
    if size is not None:
        run.font.size = Pt(size)
    if bold is not None:
        run.bold = bold
    if italic is not None:
        run.italic = italic
    if color is not None:
        run.font.color.rgb = RGBColor.from_string(color)
    return run


TOKEN_RE = re.compile(r"(\*\*[^*]+\*\*|\x60[^\x60]+\x60)")


def add_rich(paragraph, text, size=None, color=None, bold=False, font=None):
    for token in TOKEN_RE.split(str(text)):
        if not token:
            continue
        if token.startswith("**") and token.endswith("**") and len(token) > 4:
            inner = token[2:-2]
            if "\x60" in inner:
                add_rich(paragraph, inner, size=size, color=color, bold=True, font=font)
            else:
                r = paragraph.add_run(inner)
                style_run(r, size=size, bold=True, color=color, font=font)
        elif token.startswith("\x60") and token.endswith("\x60") and len(token) > 2:
            r = paragraph.add_run(token[1:-1])
            style_run(r, size=(size - 0.5 if size else 9.5), bold=bold, color=TEAL, font=CODE_FONT)
        else:
            r = paragraph.add_run(token)
            style_run(r, size=size, bold=bold, color=color, font=font)
    return paragraph


def shade(element, fill):
    """Apply w:shd to a tcPr or pPr element."""
    shd = element.find(qn("w:shd"))
    if shd is None:
        shd = OxmlElement("w:shd")
        element.append(shd)
    shd.set(qn("w:val"), "clear")
    shd.set(qn("w:color"), "auto")
    shd.set(qn("w:fill"), fill)


def set_cell_shading(cell, fill):
    tcPr = cell._tc.get_or_add_tcPr()
    shade(tcPr, fill)


def set_cell_margins(cell, top=0.10, bottom=0.10, left=0.16, right=0.16):
    tcPr = cell._tc.get_or_add_tcPr()
    mar = tcPr.find(qn("w:tcMar"))
    if mar is None:
        mar = OxmlElement("w:tcMar")
        tcPr.append(mar)
    for name, val in (("top", top), ("left", left), ("bottom", bottom), ("right", right)):
        el = mar.find(qn("w:" + name))
        if el is None:
            el = OxmlElement("w:" + name)
            mar.append(el)
        el.set(qn("w:w"), str(int(val * 567)))
        el.set(qn("w:type"), "dxa")


def set_cell_border(cell, **kwargs):
    tcPr = cell._tc.get_or_add_tcPr()
    tcB = tcPr.find(qn("w:tcBorders"))
    if tcB is None:
        tcB = OxmlElement("w:tcBorders")
        tcPr.append(tcB)
    for edge in ("top", "left", "bottom", "right"):
        if edge in kwargs:
            data = kwargs[edge]
            tag = qn("w:" + edge)
            el = tcB.find(tag)
            if el is None:
                el = OxmlElement("w:" + edge)
                tcB.append(el)
            for key in ("val", "sz", "space", "color"):
                if key in data:
                    el.set(qn("w:" + key), str(data[key]))


def set_table_borders_none(table):
    tblPr = table._tbl.tblPr
    old = tblPr.find(qn("w:tblBorders"))
    if old is not None:
        tblPr.remove(old)
    borders = OxmlElement("w:tblBorders")
    for edge in ("top", "left", "bottom", "right", "insideH", "insideV"):
        el = OxmlElement("w:" + edge)
        el.set(qn("w:val"), "nil")
        borders.append(el)
    tblPr.append(borders)


def set_table_fixed(table, widths):
    table.autofit = False
    table.alignment = WD_TABLE_ALIGNMENT.CENTER
    tblPr = table._tbl.tblPr
    layout = OxmlElement("w:tblLayout")
    layout.set(qn("w:type"), "fixed")
    tblPr.append(layout)
    for i, w in enumerate(widths):
        table.columns[i].width = Cm(w)
    for row in table.rows:
        for i, w in enumerate(widths):
            row.cells[i].width = Cm(w)


def set_cell_text(cell, text, size=9.0, color=TEXT, bold=False, align=None):
    cell.text = ""
    p = cell.paragraphs[0]
    p.paragraph_format.space_before = Pt(1.5)
    p.paragraph_format.space_after = Pt(1.5)
    p.paragraph_format.line_spacing = 1.28
    if align is not None:
        p.alignment = align
    add_rich(p, text, size=size, color=color, bold=bold)
    cell.vertical_alignment = WD_ALIGN_VERTICAL.CENTER


def set_par_border(paragraph, edge="bottom", color="D8E0E8", sz=8, space=4):
    pPr = paragraph._p.get_or_add_pPr()
    pBdr = pPr.find(qn("w:pBdr"))
    if pBdr is None:
        pBdr = OxmlElement("w:pBdr")
        pPr.append(pBdr)
    el = OxmlElement("w:" + edge)
    el.set(qn("w:val"), "single")
    el.set(qn("w:sz"), str(sz))
    el.set(qn("w:space"), str(space))
    el.set(qn("w:color"), color)
    pBdr.append(el)


def add_page_field(paragraph, size=8.5, color=GRAY):
    def fld(kind):
        el = OxmlElement("w:fldChar")
        el.set(qn("w:fldCharType"), kind)
        r = paragraph.add_run()
        style_run(r, size=size, color=color)
        r._r.append(el)
    fld("begin")
    r = paragraph.add_run()
    style_run(r, size=size, color=color)
    instr = OxmlElement("w:instrText")
    instr.set(qn("xml:space"), "preserve")
    instr.text = " PAGE "
    r._r.append(instr)
    fld("separate")
    r = paragraph.add_run("1")
    style_run(r, size=size, color=color)
    fld("end")


class Manual:
    def __init__(self, base_dir, cover_hero, version="v1.0", date_text="2027 年 1 月"):
        self.base = Path(base_dir)
        self.cover_hero = Path(cover_hero)
        self.version = version
        self.date_text = date_text
        self.doc = Document()
        self.chapter = 0
        self.fig_no = 0
        self.tab_no = 0
        self.headings = []
        self.toc_marker = None
        self._body_started = False
        self._setup_styles()
        self._setup_cover()
        self._setup_front_section()

    def _setup_styles(self):
        st = self.doc.styles
        # Keep the official product name exact (no auto-inserted gap between "C3" and "硬件")
        # in both the Word layout and PDF text extraction. Explicit spaces in the copy stay.
        defaults = st.element.find(qn("w:docDefaults"))
        ppr_default = defaults.find(qn("w:pPrDefault"))
        ppr = ppr_default.find(qn("w:pPr"))
        for tag in ("w:autoSpaceDE", "w:autoSpaceDN"):
            el = ppr.find(qn(tag))
            if el is None:
                el = OxmlElement(tag)
                ppr.append(el)
            el.set(qn("w:val"), "0")
        normal = st["Normal"]
        normal.font.name = BODY_FONT
        normal.font.size = Pt(10.5)
        normal.font.color.rgb = RGBColor.from_string(TEXT)
        _set_rfonts(normal.element.get_or_add_rPr(), BODY_FONT)
        pf = normal.paragraph_format
        pf.line_spacing = 1.45
        pf.space_after = Pt(5)
        pf.space_before = Pt(0)
        for name, size, color, before, after in (
            ("Heading 1", 20, NAVY, 0, 14),
            ("Heading 2", 14.5, NAVY, 12, 6),
            ("Heading 3", 11.5, TEAL, 8, 4),
        ):
            s = st[name]
            s.font.name = BODY_FONT
            s.font.size = Pt(size)
            s.font.bold = True
            s.font.color.rgb = RGBColor.from_string(color)
            _set_rfonts(s.element.get_or_add_rPr(), BODY_FONT)
            spf = s.paragraph_format
            spf.space_before = Pt(before)
            spf.space_after = Pt(after)
            spf.line_spacing = 1.2
            spf.keep_with_next = True
        self._setup_section(self.doc.sections[0], top=2.0, bottom=1.8, left=2.2, right=2.2)

    def _setup_section(self, sec, top=2.3, bottom=2.0, left=2.2, right=2.2):
        sec.page_width = Cm(21.0)
        sec.page_height = Cm(29.7)
        sec.top_margin = Cm(top)
        sec.bottom_margin = Cm(bottom)
        sec.left_margin = Cm(left)
        sec.right_margin = Cm(right)
        sec.header_distance = Cm(1.1)
        sec.footer_distance = Cm(1.0)

    def _set_pgnum(self, section, fmt, start=1):
        sectPr = section._sectPr
        pg = sectPr.find(qn("w:pgNumType"))
        if pg is None:
            pg = OxmlElement("w:pgNumType")
            sectPr.append(pg)
        pg.set(qn("w:fmt"), fmt)
        pg.set(qn("w:start"), str(start))

    def _setup_cover(self):
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(6)
        p.paragraph_format.space_after = Pt(8)
        add_rich(p, "ESP32-C3   /   BLE HID   /   OFFLINE VAULT", size=8.5, color=TEAL)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_after = Pt(0)
        p.paragraph_format.line_spacing = 1.05
        r = p.add_run("ESP32-C3硬件密码管理器")
        style_run(r, size=31, bold=True, color=NAVY)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(2)
        p.paragraph_format.space_after = Pt(10)
        r = p.add_run("使用说明书")
        style_run(r, size=21, bold=True, color=TEAL)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_after = Pt(13)
        add_rich(p, "离线加密保存  ·  板端直达输入  ·  PC 与 Wi‑Fi 双端管理", size=10.5, color=GRAY)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_after = Pt(0)
        set_par_border(p, "bottom", color=TEAL, sz=18, space=1)
        self.doc.add_picture(str(self.cover_hero), width=Cm(PAGE_W))
        self.doc.paragraphs[-1].alignment = WD_ALIGN_PARAGRAPH.CENTER
        self.doc.paragraphs[-1].paragraph_format.space_before = Pt(4)
        self.doc.paragraphs[-1].paragraph_format.space_after = Pt(14)
        table = self.doc.add_table(rows=1, cols=3)
        widths = [PAGE_W / 3] * 3
        set_table_borders_none(table)
        set_table_fixed(table, widths)
        feats = [
            ("离线保险库", "AES-256-GCM 加密保存，主密码只在设备本机输入"),
            ("蓝牙键盘", "BLE HID 按需“打字”，支持账号、密码与组合输入"),
            ("多端管理", "Windows PC 串口工具 + 手机/电脑 Wi‑Fi 网页管理"),
        ]
        for i, (title, desc) in enumerate(feats):
            cell = table.cell(0, i)
            set_cell_shading(cell, LIGHT)
            set_cell_margins(cell, top=0.16, bottom=0.16, left=0.22, right=0.22)
            set_cell_border(cell, top={"val": "single", "sz": 18, "color": TEAL_BRIGHT})
            cell.text = ""
            p0 = cell.paragraphs[0]
            p0.paragraph_format.space_after = Pt(2)
            p0.paragraph_format.line_spacing = 1.15
            add_rich(p0, title, size=10.5, bold=True, color=NAVY)
            p1 = cell.add_paragraph()
            p1.paragraph_format.space_after = Pt(0)
            p1.paragraph_format.line_spacing = 1.3
            add_rich(p1, desc, size=8.3, color=GRAY)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(18)
        p.paragraph_format.space_after = Pt(0)
        add_rich(p, f"文档版本 {self.version}    ·    适用固件 0.1.0-m3（M0–M3 功能集）    ·    {self.date_text}", size=8.8, color=GRAY)

    def _setup_front_section(self):
        front = self.doc.add_section(WD_SECTION.NEW_PAGE)
        self._setup_section(front)
        self._set_pgnum(front, "lowerRoman", 1)
        front.footer.is_linked_to_previous = False
        fp = front.footer.paragraphs[0]
        fp.alignment = WD_ALIGN_PARAGRAPH.CENTER
        add_page_field(fp)
        front.header.is_linked_to_previous = False
        self.front_section = front

    def front_title(self, kicker, title):
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(2)
        p.paragraph_format.space_after = Pt(2)
        add_rich(p, kicker.upper(), size=8, color=TEAL)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(0)
        p.paragraph_format.space_after = Pt(12)
        p.paragraph_format.line_spacing = 1.15
        r = p.add_run(title)
        style_run(r, size=19, bold=True, color=NAVY)
        set_par_border(p, "bottom", color=TEAL, sz=10, space=4)

    def start_body(self):
        body = self.doc.add_section(WD_SECTION.NEW_PAGE)
        self._setup_section(body)
        self._set_pgnum(body, "decimal", 1)
        body.footer.is_linked_to_previous = False
        p = body.footer.paragraphs[0]
        p.alignment = WD_ALIGN_PARAGRAPH.CENTER
        add_page_field(p)
        body.header.is_linked_to_previous = False
        hp = body.header.paragraphs[0]
        hp.paragraph_format.space_after = Pt(2)
        hp.paragraph_format.tab_stops.add_tab_stop(Cm(PAGE_W), WD_TAB_ALIGNMENT.RIGHT)
        r = hp.add_run("ESP32-C3硬件密码管理器 · 使用说明书")
        style_run(r, size=8, color=GRAY)
        r = hp.add_run("\t" + self.version)
        style_run(r, size=8, color=GRAY)
        set_par_border(hp, "bottom", color=BORDER, sz=6, space=2)
        self.body_section = body
        self._body_started = True

    def toc_header(self):
        p = self.doc.add_paragraph()
        p.paragraph_format.page_break_before = True
        p.paragraph_format.space_before = Pt(0)
        p.paragraph_format.space_after = Pt(2)
        add_rich(p, "CONTENTS", size=8, color=TEAL)
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(0)
        p.paragraph_format.space_after = Pt(12)
        p.paragraph_format.line_spacing = 1.15
        r = p.add_run("目录")
        style_run(r, size=19, bold=True, color=NAVY)
        set_par_border(p, "bottom", color=TEAL, sz=10, space=4)
        self.toc_marker = self.doc.add_paragraph()
        self.toc_marker.paragraph_format.space_before = Pt(0)
        self.toc_marker.paragraph_format.space_after = Pt(0)

    def chapter_start(self, num, title, subtitle=None):
        self.chapter = num
        self.fig_no = 0
        self.tab_no = 0
        if not self._body_started:
            self.start_body()
        h = self.doc.add_heading(f"第 {num} 章  {title}", level=1)
        h.paragraph_format.page_break_before = bool(self.headings)
        set_par_border(h, "bottom", color=TEAL, sz=12, space=5)
        self.headings.append((1, h.text))
        if subtitle:
            p = self.doc.add_paragraph()
            p.paragraph_format.space_before = Pt(2)
            p.paragraph_format.space_after = Pt(8)
            add_rich(p, subtitle, size=10.2, color=GRAY)

    def appendix_start(self, letter, title):
        self.chapter = letter
        self.fig_no = 0
        self.tab_no = 0
        if not self._body_started:
            self.start_body()
        h = self.doc.add_heading(f"附录 {letter}  {title}", level=1)
        h.paragraph_format.page_break_before = bool(self.headings)
        set_par_border(h, "bottom", color=TEAL, sz=12, space=5)
        self.headings.append((1, h.text))
        return h

    def h2(self, text):
        h = self.doc.add_heading(text, level=2)
        set_par_border(h, "left", color=TEAL_BRIGHT, sz=18, space=5)
        h.paragraph_format.left_indent = Cm(0.18)
        self.headings.append((2, h.text))
        return h

    def h3(self, text):
        return self.doc.add_heading(text, level=3)

    def p(self, text, size=None, color=None, bold=False, align=None, space_after=None, indent=None):
        p = self.doc.add_paragraph()
        if align == "center":
            p.alignment = WD_ALIGN_PARAGRAPH.CENTER
        if space_after is not None:
            p.paragraph_format.space_after = Pt(space_after)
        if indent is not None:
            p.paragraph_format.left_indent = Cm(indent)
        add_rich(p, text, size=size, color=color, bold=bold)
        return p

    def lead(self, label, text):
        p = self.doc.add_paragraph()
        add_rich(p, f"**{label}**  {text}")
        return p

    def bullets(self, items, level=0):
        for item in items:
            p = self.doc.add_paragraph()
            p.paragraph_format.left_indent = Cm(0.62 + 0.55 * level)
            p.paragraph_format.first_line_indent = Cm(-0.38)
            p.paragraph_format.space_after = Pt(2.5)
            p.paragraph_format.line_spacing = 1.4
            marker = "•  " if level == 0 else "–  "
            r = p.add_run(marker)
            style_run(r, size=10.5, color=(TEAL if level == 0 else GRAY))
            add_rich(p, item)

    def steps(self, items):
        for i, item in enumerate(items, 1):
            p = self.doc.add_paragraph()
            p.paragraph_format.left_indent = Cm(0.72)
            p.paragraph_format.first_line_indent = Cm(-0.52)
            p.paragraph_format.space_after = Pt(3)
            p.paragraph_format.line_spacing = 1.4
            r = p.add_run(f"{i}.  ")
            style_run(r, size=10.5, bold=True, color=TEAL)
            add_rich(p, item)

    def code(self, text):
        table = self.doc.add_table(rows=1, cols=1)
        set_table_fixed(table, [PAGE_W])
        set_table_borders_none(table)
        cell = table.cell(0, 0)
        set_cell_shading(cell, "F3F6F8")
        set_cell_margins(cell, top=0.14, bottom=0.14, left=0.25, right=0.25)
        set_cell_border(cell, left={"val": "single", "sz": 18, "color": TEAL_BRIGHT})
        cell.text = ""
        p = cell.paragraphs[0]
        p.paragraph_format.space_after = Pt(0)
        p.paragraph_format.space_before = Pt(0)
        p.paragraph_format.line_spacing = 1.25
        r = p.add_run(text)
        style_run(r, size=9, color="0B3B4A", font=CODE_FONT)
        sp = self.doc.add_paragraph()
        sp.paragraph_format.space_after = Pt(2)
        sp.paragraph_format.space_before = Pt(0)
        sp.paragraph_format.line_spacing = 1.0
        return table

    def callout(self, title, lines, kind="info"):
        palette = {
            "info": (TEAL_BRIGHT, "F0FDFA"),
            "tip": ("2563EB", "EFF6FF"),
            "warn": ("D97706", "FFFBEB"),
            "danger": ("DC2626", "FEF2F2"),
            "note": (GRAY, "F8FAFC"),
        }
        accent, bg = palette[kind]
        if isinstance(lines, str):
            lines = [lines]
        table = self.doc.add_table(rows=1, cols=1)
        set_table_fixed(table, [PAGE_W])
        set_table_borders_none(table)
        cell = table.cell(0, 0)
        set_cell_shading(cell, bg)
        set_cell_margins(cell, top=0.16, bottom=0.16, left=0.28, right=0.28)
        set_cell_border(cell,
                        left={"val": "single", "sz": 26, "color": accent},
                        top={"val": "single", "sz": 4, "color": bg},
                        bottom={"val": "single", "sz": 4, "color": bg},
                        right={"val": "single", "sz": 4, "color": bg})
        cell.text = ""
        p = cell.paragraphs[0]
        p.paragraph_format.space_before = Pt(0)
        p.paragraph_format.space_after = Pt(2)
        p.paragraph_format.line_spacing = 1.2
        p.paragraph_format.keep_with_next = True
        add_rich(p, title, size=10, bold=True, color=accent)
        for line in lines:
            p = cell.add_paragraph()
            p.paragraph_format.space_before = Pt(0)
            p.paragraph_format.space_after = Pt(1.5)
            p.paragraph_format.line_spacing = 1.38
            add_rich(p, line, size=9.6, color=TEXT)
        trPr = table.rows[0]._tr.get_or_add_trPr()
        trPr.append(OxmlElement("w:cantSplit"))
        self.spacer(3)
        return table

    def spacer(self, points=4):
        p = self.doc.add_paragraph()
        p.paragraph_format.space_before = Pt(0)
        p.paragraph_format.space_after = Pt(0)
        p.paragraph_format.line_spacing = Pt(max(1, points))
        r = p.add_run("")
        style_run(r, size=1)
        return p

    def table(self, headers, rows, widths=None, caption=None, size=9.0, first_col_bold=False):
        self.tab_no += 1
        if caption:
            cp = self.doc.add_paragraph()
            cp.alignment = WD_ALIGN_PARAGRAPH.CENTER
            cp.paragraph_format.space_before = Pt(4)
            cp.paragraph_format.space_after = Pt(3)
            cp.paragraph_format.keep_with_next = True
            prefix = f"表 {self.chapter}-{self.tab_no}  " if isinstance(self.chapter, int) else f"表 {self.chapter}.{self.tab_no}  "
            add_rich(cp, prefix + caption, size=8.8, bold=True, color=GRAY)
        n = len(headers)
        if widths is None:
            widths = [PAGE_W / n] * n
        table = self.doc.add_table(rows=1, cols=n)
        set_table_fixed(table, widths)
        set_table_borders_none(table)
        for i, htext in enumerate(headers):
            cell = table.cell(0, i)
            set_cell_shading(cell, NAVY)
            set_cell_margins(cell, top=0.12, bottom=0.12, left=0.14, right=0.14)
            set_cell_border(cell, bottom={"val": "single", "sz": 6, "color": NAVY})
            set_cell_text(cell, htext, size=size, color="FFFFFF", bold=True)
            tcPr = cell._tc.get_or_add_tcPr()
            tcPr.append(OxmlElement("w:cantSplit"))
        trPr = table.rows[0]._tr.get_or_add_trPr()
        th = OxmlElement("w:tblHeader")
        th.set(qn("w:val"), "true")
        trPr.append(th)
        for ridx, row in enumerate(rows):
            cells = table.add_row().cells
            for i, val in enumerate(row):
                cell = cells[i]
                set_cell_margins(cell, top=0.10, bottom=0.10, left=0.14, right=0.14)
                set_cell_border(cell, bottom={"val": "single", "sz": 4, "color": BORDER})
                if ridx % 2 == 1:
                    set_cell_shading(cell, "F8FAFC")
                set_cell_text(cell, str(val), size=size, bold=(first_col_bold and i == 0))
                tcPr = cell._tc.get_or_add_tcPr()
                tcPr.append(OxmlElement("w:cantSplit"))
        self.spacer(4)
        return table

    def _pic_border(self, shape, color="B9C6D4", width_pt=0.75):
        try:
            spPr = shape._inline.graphic.graphicData.pic.spPr
            ln = OxmlElement("a:ln")
            ln.set("w", str(int(width_pt * 12700)))
            solid = OxmlElement("a:solidFill")
            clr = OxmlElement("a:srgbClr")
            clr.set("val", color)
            solid.append(clr)
            ln.append(solid)
            spPr.append(ln)
        except Exception:
            pass

    def _fig_no(self):
        self.fig_no += 1
        return f"{self.chapter}-{self.fig_no}" if isinstance(self.chapter, int) else f"{self.chapter}.{self.fig_no}"

    def fig(self, src, caption, width=14.6, caption_size=8.8):
        p = self.doc.add_paragraph()
        p.alignment = WD_ALIGN_PARAGRAPH.CENTER
        p.paragraph_format.space_before = Pt(4)
        p.paragraph_format.space_after = Pt(2)
        p.paragraph_format.keep_with_next = True
        shape = p.add_run().add_picture(str(src), width=Cm(width))
        self._pic_border(shape)
        return self._fig_caption(caption, caption_size)

    def _fig_caption(self, caption, size=8.8):
        cp = self.doc.add_paragraph()
        cp.alignment = WD_ALIGN_PARAGRAPH.CENTER
        cp.paragraph_format.space_before = Pt(0)
        cp.paragraph_format.space_after = Pt(9)
        add_rich(cp, f"图 {self._fig_no()}  {caption}", size=size, color=GRAY)
        return cp

    def fig_pair(self, src1, cap1, src2, cap2, width=7.9, caption_size=8.6):
        table = self.doc.add_table(rows=1, cols=2)
        set_table_fixed(table, [PAGE_W / 2, PAGE_W / 2])
        set_table_borders_none(table)
        for i, (src, cap) in enumerate(((src1, cap1), (src2, cap2))):
            cell = table.cell(0, i)
            set_cell_margins(cell, top=0.03, bottom=0.03, left=0.06, right=0.06)
            cell.text = ""
            p = cell.paragraphs[0]
            p.alignment = WD_ALIGN_PARAGRAPH.CENTER
            p.paragraph_format.space_before = Pt(2)
            p.paragraph_format.space_after = Pt(2)
            p.paragraph_format.keep_with_next = True
            shape = p.add_run().add_picture(str(src), width=Cm(width))
            self._pic_border(shape)
            cp = cell.add_paragraph()
            cp.alignment = WD_ALIGN_PARAGRAPH.CENTER
            cp.paragraph_format.space_before = Pt(0)
            cp.paragraph_format.space_after = Pt(4)
            add_rich(cp, f"图 {self._fig_no()}  {cap}", size=caption_size, color=GRAY)
        self.spacer(4)
        return table

    def fig_row(self, items, widths, caption_size=8.6):
        """items = [(src, caption, width_cm), ...], widths in cm for each column."""
        n = len(items)
        table = self.doc.add_table(rows=1, cols=n)
        set_table_fixed(table, widths)
        set_table_borders_none(table)
        for i, (src, cap, w) in enumerate(items):
            cell = table.cell(0, i)
            set_cell_margins(cell, top=0.03, bottom=0.03, left=0.05, right=0.05)
            cell.text = ""
            p = cell.paragraphs[0]
            p.alignment = WD_ALIGN_PARAGRAPH.CENTER
            p.paragraph_format.space_before = Pt(2)
            p.paragraph_format.space_after = Pt(2)
            p.paragraph_format.keep_with_next = True
            shape = p.add_run().add_picture(str(src), width=Cm(w))
            self._pic_border(shape)
            cp = cell.add_paragraph()
            cp.alignment = WD_ALIGN_PARAGRAPH.CENTER
            cp.paragraph_format.space_before = Pt(0)
            cp.paragraph_format.space_after = Pt(4)
            add_rich(cp, f"图 {self._fig_no()}  {cap}", size=caption_size, color=GRAY)
        self.spacer(4)
        return table

    def finalize_toc(self, page_map=None, default_page="00"):
        if self.toc_marker is None:
            return
        page_map = page_map or {}
        for level, text in self.headings:
            p = self.toc_marker.insert_paragraph_before("")
            pf = p.paragraph_format
            pf.space_before = Pt(5 if level == 1 else 0)
            pf.space_after = Pt(1.5)
            pf.line_spacing = 1.15
            pf.tab_stops.add_tab_stop(Cm(PAGE_W), WD_TAB_ALIGNMENT.RIGHT, WD_TAB_LEADER.DOTS)
            if level == 2:
                pf.left_indent = Cm(0.62)
            num = page_map.get(text, default_page)
            add_rich(p, text, size=11 if level == 1 else 9.8, bold=(level == 1), color=(NAVY if level == 1 else GRAY))
            r = p.add_run("\t" + str(num))
            style_run(r, size=10 if level == 1 else 9.2, bold=(level == 1), color=(TEAL if level == 1 else GRAY))
        parent = self.toc_marker._element.getparent()
        parent.remove(self.toc_marker._element)
        self.toc_marker = None

    def save(self, path):
        cp = self.doc.core_properties
        cp.title = "ESP32-C3硬件密码管理器 使用说明书"
        cp.subject = "ESP32-C3硬件密码管理器用户手册（板端 + PC 工具 + Wi‑Fi 网页）"
        cp.author = "ESP32-C3硬件密码管理器项目"
        cp.keywords = "ESP32-C3硬件密码管理器, BLE HID, 离线密码库, 使用说明书"
        cp.comments = "文档版本 v1.0；配图来自固件 UI 主机渲染与 PC/网页模拟数据界面。"
        self.doc.save(str(path))
