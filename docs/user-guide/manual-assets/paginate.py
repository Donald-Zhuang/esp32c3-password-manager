# -*- coding: utf-8 -*-
"""Read the Word-rendered PDF and map each heading to its body page number."""
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DOCX = HERE.parent / "ESP32-C3硬件密码管理器使用说明书-v1.0.docx"
PDF = HERE / "_preview.pdf"

def norm(s):
    return re.sub(r"\s+", "", s or "")

def main():
    from docx import Document
    from pypdf import PdfReader
    doc = Document(str(DOCX))
    headings = []
    for p in doc.paragraphs:
        name = p.style.name if p.style is not None else ""
        if name in ("Heading 1", "Heading 2") and p.text.strip():
            headings.append((1 if name == "Heading 1" else 2, p.text.strip()))
    reader = PdfReader(str(PDF))
    pages = [norm(pg.extract_text()) for pg in reader.pages]
    # The TOC repeats the headings, so body search starts after the last TOC page.
    body_marker = norm("这是一台离线保存账号与密码")
    body_start = next(i for i, t in enumerate(pages) if body_marker in t)
    offset = body_start
    page_map = {}
    missing = []
    cursor = body_start
    for level, text in headings:
        key = norm(text)
        found = None
        for i in range(cursor, len(pages)):
            if key in pages[i]:
                found = i; cursor = i; break
        if found is None:
            missing.append(text)
        else:
            page_map[text] = found - offset + 1
    out = { "pages": len(pages), "body_start_pdf_page": body_start + 1, "headings": len(headings), "missing": missing, "page_map": page_map }
    (HERE / "toc_pages.json").write_text(json.dumps(page_map, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(out, ensure_ascii=False, indent=2))

if __name__ == "__main__":
    main()
