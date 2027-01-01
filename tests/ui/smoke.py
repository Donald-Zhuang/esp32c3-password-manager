"""示例场景：锁定页 -> 解锁 -> 全部/收藏/搜索/菜单标签 -> 详情信息/操作 -> 返回。"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import *

def brief(out):
    keep = []
    for ln in out.splitlines():
        if ln.startswith(('STAT', 'TITLE')):
            keep.append(ln)
        elif ln.startswith('DBG'):
            parts = [p for p in ln.split() if p.startswith(('scr=', 'tab=', 'dlg=', 'toast='))]
            keep.append(' '.join(parts))
    return keep

def main():
    out = run([
        'init', 'dbg', Shot('smoke_01_lock'),
        'str 0 Master-Pass-1234', K(DOWN), K(CENTER), 'dbg', Shot('smoke_02_home_all'),
        K(RIGHT), 'dbg', Shot('smoke_03_home_fav'),
        K(RIGHT), 'dbg', Shot('smoke_04_home_search'),
        K(RIGHT), 'dbg', Shot('smoke_05_home_menu'),
        K(LEFT), K(LEFT), K(LEFT), 'dbg',
        K(DOWN), 'dbg', K(CENTER), 'dbg', Shot('smoke_06_detail_info'),
        K(RIGHT), 'dbg', Shot('smoke_07_detail_actions'),
        K(LEFT), 'dbg', K(CENTER, LONG), 'dbg', 'stat',
    ])
    for ln in brief(out):
        print(ln)

if __name__ == '__main__':
    main()
