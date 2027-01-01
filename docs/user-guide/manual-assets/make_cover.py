from PIL import Image, ImageDraw, ImageFilter
from pathlib import Path
base = Path(__file__).resolve().parent
root = base.parents[2]
shots = root / 'tests' / 'ui' / 'shots'
W,H=1800,560
bg = Image.new('RGB',(W,H))
top=(10,17,32); bot=(14,38,58)
for y in range(H):
    t=y/(H-1)
    c=tuple(int(top[i]*(1-t)+bot[i]*t) for i in range(3))
    ImageDraw.Draw(bg).line([(0,y),(W,y)],fill=c)
deco=Image.new('RGBA',(W,H),(0,0,0,0)); d=ImageDraw.Draw(deco)
d.ellipse((1180,-260,1820,380),fill=(45,212,191,26))
d.ellipse((-260,300,420,900),fill=(56,189,248,20))
for gx in range(0,W,48):
    for gy in range(0,H,48):
        d.ellipse((gx,gy,gx+2,gy+2),fill=(148,163,184,26))
bg=Image.alpha_composite(bg.convert('RGBA'),deco)
def card(path, width, angle, xy):
    im=Image.open(path).convert('RGBA')
    h=round(im.height*width/im.width)
    im=im.resize((width,h),Image.LANCZOS)
    r=Image.new('L',im.size,0); rd=ImageDraw.Draw(r); rd.rounded_rectangle((0,0,im.width-1,im.height-1),radius=18,fill=255)
    im.putalpha(r)
    # border
    bd=ImageDraw.Draw(im); bd.rounded_rectangle((1,1,im.width-2,im.height-2),radius=18,outline=(125,211,252,140),width=2)
    # shadow
    sh=Image.new('RGBA',(im.width+80,im.height+80),(0,0,0,0)); sd=ImageDraw.Draw(sh); sd.rounded_rectangle((40,50,40+im.width,50+im.height),radius=22,fill=(0,0,0,170)); sh=sh.filter(ImageFilter.GaussianBlur(18))
    sh.alpha_composite(im,(40,40))
    rot=sh.rotate(angle,resample=Image.BICUBIC,expand=True)
    bg.alpha_composite(rot,xy)
card(shots/'13_reveal.png',660,-4,(70,95))
card(shots/'smoke_07_detail_actions.png',660,3,(560,55))
card(shots/'66_mgmt_wifi_info.png',700,-3,(1020,115))
# thin accent rule at bottom
dr=ImageDraw.Draw(bg); dr.rectangle((80,H-36,520,H-32),fill=(45,212,191,255)); dr.rectangle((530,H-36,620,H-32),fill=(251,191,36,255))
bg.convert('RGB').save(base/'cover_hero.png',quality=95)
print('saved', base/'cover_hero.png', bg.size)