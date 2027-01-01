"""主机侧 UI 桩的 Python 驱动：写脚本 -> 调 drive.ps1 -> 把 160x80 RGB565 帧存成 PNG。"""
import os, subprocess, sys, tempfile
from PIL import Image
WD = os.path.dirname(os.path.abspath(__file__))
SHOTS = os.path.join(WD, 'shots')
os.makedirs(SHOTS, exist_ok=True)
POWERSHELL32 = os.path.join(os.environ.get('WINDIR', r'C:\Windows'), 'SysWOW64', 'WindowsPowerShell', 'v1.0', 'powershell.exe')
if not os.path.exists(POWERSHELL32):
    POWERSHELL32 = 'powershell.exe'

def raw_to_png(raw_path, png_path, scale=4):
    data = open(raw_path, 'rb').read()
    im = Image.new('RGB', (160, 80)); px = im.load()
    for y in range(80):
        for x in range(160):
            v = data[(y * 160 + x) * 2] | (data[(y * 160 + x) * 2 + 1] << 8)
            px[x, y] = (((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31)
    if scale != 1:
        im = im.resize((160 * scale, 80 * scale), Image.NEAREST)
    im.save(png_path)

def run(lines, scale=4, dll=None):
    fd, script = tempfile.mkstemp(suffix='.txt', dir=WD); os.close(fd)
    open(script, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    cmd = [POWERSHELL32, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', os.path.join(WD, 'drive.ps1'),
           '-ScriptPath', script, '-OutDir', SHOTS]
    if dll:
        cmd += ['-DllPath', dll]
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=300)
    finally:
        os.remove(script)
    out = r.stdout.decode('utf-8', 'replace')
    if r.stderr:
        print('STDERR', r.stderr.decode('utf-8', 'replace')[:1500])
    for ln in out.splitlines():
        if ln.startswith('BAD') or ln.startswith('SHOTFAIL'):
            print(ln)
    for f in sorted(os.listdir(SHOTS)):
        if f.endswith('.raw'):
            p = os.path.join(SHOTS, f); raw_to_png(p, p[:-4] + '.png', scale); os.remove(p)
    return out

def K(k, t=0): return f'key {k} {t}'
def S(ms): return f'settle {ms}'
def Shot(n): return f'shot {n}'
LEFT, RIGHT, UP, DOWN, CENTER = 0, 1, 2, 3, 4
SHORT, LONG, REPEAT = 0, 1, 2
