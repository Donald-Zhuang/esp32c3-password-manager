import re,sys
from pathlib import Path
BS=chr(92); SQ=chr(39)
src=open(Path(__file__).resolve().parents[1]/'us_keyboard.c',encoding='utf-8').read()
code=re.sub(r'/\*.*?\*/','',src,flags=re.S)
num=[int(x,16) for x in re.findall(r'0x[0-9A-Fa-f]+',re.search(r's_number_row\[10\]\s*=\s*\{([^}]*)\}',code).group(1))]
m={}
for tok,key,sh in re.findall(r"\{\s*'((?:\\.|[^'])*)',\s*(0x[0-9A-Fa-f]+),\s*([01])\s*\}", code):
    ch=BS if tok==BS+BS else (SQ if tok==BS+SQ else tok)
    m[ch]=(int(key,16),int(sh))
for d in range(10): m[str(d)]=(num[d],0)
def apply_char(c):
    if 'a'<=c<='z': return (0x04+ord(c)-ord('a'),0)
    if 'A'<=c<='Z': return (0x04+ord(c)-ord('A'),1)
    return m[c]
# independent expected US layout
exp={}
un_row='1234567890-='; sh_row='!@#$%^&*()_+';
for i,c in enumerate(un_row): exp[c]=(0x1E+i,0) if i<10 else ((0x2D,0) if c=='-' else (0x2E,0))
for i,c in enumerate(sh_row): exp[c]=(0x1E+i,1) if i<10 else ((0x2D,1) if c=='_' else (0x2E,1))
for i,c in enumerate('qwertyuiop'): exp[c]=(0x14,[0x14,0x1A,0x08,0x15,0x17,0x1C,0x18,0x0C,0x12,0x13][i],0)[1:] if False else ( [0x14,0x1A,0x08,0x15,0x17,0x1C,0x18,0x0C,0x12,0x13][i],0)
for i,c in enumerate('QWERTYUIOP'): exp[c]=([0x14,0x1A,0x08,0x15,0x17,0x1C,0x18,0x0C,0x12,0x13][i],1)
ASDF=[0x04,0x16,0x07,0x09,0x0A,0x0B,0x0D,0x0E,0x0F]
for i,c in enumerate('asdfghjkl'): exp[c]=(ASDF[i],0)
for i,c in enumerate('ASDFGHJKL'): exp[c]=(ASDF[i],1)
for i,c in enumerate('zxcvbnm'): exp[c]=([0x1D,0x1B,0x06,0x19,0x05,0x11,0x10][i],0)
for i,c in enumerate('ZXCVBNM'): exp[c]=([0x1D,0x1B,0x06,0x19,0x05,0x11,0x10][i],1)
for c,k,s in [(' ',0x2C,0),('[',0x2F,0),('{',0x2F,1),(']',0x30,0),('}',0x30,1),(BS,0x31,0),('|',0x31,1),(';',0x33,0),(':',0x33,1),(SQ,0x34,0),('\"',0x34,1),('`',0x35,0),('~',0x35,1),(',',0x36,0),('<',0x36,1),('.',0x37,0),('>',0x37,1),('/',0x38,0),('?',0x38,1)]: exp[c]=(k,s)
fails=[]
un={}; sh={}
for cp in range(0x20,0x7f):
    c=chr(cp)
    try: k,s=apply_char(c)
    except KeyError: fails.append('missing '+repr(c)); continue
    d=sh if s else un
    if k in d: fails.append('dup key 0x%02X for %r and %r'%(k,d[k],c))
    d[k]=c
    if exp.get(c)!=(k,s): fails.append('mismatch %r src=%r expected=%r'%(c,(k,s),exp.get(c)))
for k in sh:
    if k not in un: fails.append('shifted-only key 0x%02X'%k)
if len(exp)!=95: fails.append('expected table size %d'%len(exp))
print('source entries:',len(m),'num row:',[hex(x) for x in num])
print('printable mapped:',len(un)+len(sh),'shifted:',len(sh),'unshifted:',len(un))
print('failures:',fails)
sys.exit(1 if fails or len(un)+len(sh)!=95 or len(sh)!=47 else 0)
