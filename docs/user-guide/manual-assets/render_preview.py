# -*- coding: utf-8 -*-
"""Rasterize preview PDF pages to PNG and contact sheets for layout review."""
import sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "_pylibs"))
import pypdfium2 as pdfium
from PIL import Image, ImageDraw

PDF = HERE / "_preview.pdf"
OUT = HERE / "_preview_png"
OUT.mkdir(exist_ok=True)
pdf = pdfium.PdfDocument(str(PDF))
imgs = []
for i, page in enumerate(pdf):
    bmp = page.render(scale=1.45)
    img = bmp.to_pil().convert("RGB")
    img.save(OUT / f"page-{i+1:02d}.png")
    imgs.append(img)
# contact sheets: 4 columns x 3 rows
cols, rows = 4, 3
tw = 360
for start in range(0, len(imgs), cols * rows):
    chunk = imgs[start:start + cols * rows]
    ths = []
    for im in chunk:
        h = int(im.height * tw / im.width)
        ths.append(im.resize((tw, h)))
    th = max(t.height for t in ths)
    sheet = Image.new("RGB", (cols * (tw + 12) + 12, rows * (th + 34) + 12), (225, 229, 234))
    d = ImageDraw.Draw(sheet)
    for k, t in enumerate(ths):
        x = 12 + (k % cols) * (tw + 12)
        y = 12 + (k // cols) * (th + 34)
        sheet.paste(t, (x, y + 18))
        d.text((x, y + 2), f"PDF page {start + k + 1}", fill=(20, 40, 60))
    sheet.save(OUT / f"sheet-{start//(cols*rows)+1}.png")
print(len(imgs), "pages rendered")