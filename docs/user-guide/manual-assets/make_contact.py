from PIL import Image, ImageDraw
from pathlib import Path
ROOT=Path(__file__).resolve().parents[3]
src=ROOT/'tests'/'ui'/'shots'
files=sorted(src.glob('*.png'))
cols=4; cw,ch=330,190
rows=(len(files)+cols-1)//cols
sheet=Image.new('RGB',(cols*cw,rows*ch),(30,30,30))
d=ImageDraw.Draw(sheet)
for i,p in enumerate(files):
    im=Image.open(p).convert('RGB'); im.thumbnail((320,160))
    x=(i%cols)*cw+5; y=(i//cols)*ch+2
    sheet.paste(im,(x,y))
    d.text((x,y+162),p.name,fill=(255,255,255))
out=Path(__file__).resolve().parent; out.mkdir(parents=True,exist_ok=True)
sheet.save(out/'shots-contact.png')
print(len(files), sheet.size)
