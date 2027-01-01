"""菜单“清空凭据”回归：默认取消、显式确认清空、主密码保留、空库提示。"""
import re
import sys
from drive import run, K, CENTER, DOWN, RIGHT, LONG, Shot


def unlock_home():
    return ["init", "str 0 Master-Pass-1234", K(DOWN), K(CENTER)]


def last_stat(out):
    rows = re.findall(r"STAT flush=(\d+) vc=(\d+) compact=(\d+) scr=(\d+) dlg=(\d+) dirty=(\d+)", out)
    assert rows, "缺少 STAT 输出"
    flush, vc, compact, scr, dlg, dirty = map(int, rows[-1])
    return {"flush": flush, "vc": vc, "compact": compact, "scr": scr, "dlg": dlg, "dirty": dirty}


def last_dbg(out):
    lines = [x for x in out.splitlines() if x.startswith("DBG ")]
    assert lines, "缺少 DBG 输出"
    return lines[-1]


def menu_clear():
    return [K(RIGHT), K(RIGHT), K(RIGHT)] + [K(DOWN)] * 5


def main():
    # 1) 打开确认框但不按键：凭据仍在；按 CENTER（默认焦点“取消”）不删除。
    out = run(unlock_home() + menu_clear() + [K(CENTER), "stat", "dbg", Shot("clear_creds_confirm")])
    s = last_stat(out)
    assert s["vc"] == 4, f"初始应有 4 条凭据: {s}"
    assert s["dlg"] != 0, f"应打开清空确认框: {out}"
    assert "dlg=0 " not in last_dbg(out), "确认框应处于打开状态"

    out = run(unlock_home() + menu_clear() + [K(CENTER), K(CENTER), "stat", "dbg"])
    s = last_stat(out)
    assert s["dlg"] == 0 and s["vc"] == 4, f"默认取消必须保留全部凭据: {s}"
    assert "dh=0" not in last_dbg(out), "确认框应关闭"

    # 2) 右移到“清空”再确认：原子清空，保留主密码；回到首页全部标签。
    out = run(unlock_home() + menu_clear() + [K(CENTER), K(RIGHT), K(CENTER), "stat", "dbg", Shot("clear_creds_done")])
    s = last_stat(out)
    assert s["vc"] == 0, f"确认后应清空全部凭据: {s}"
    assert s["dlg"] == 0 and s["compact"] == 0, f"清空后无对话框、未触发压缩: {s}"
    d = last_dbg(out)
    assert "scr=5" in d and "tab=0" in d, f"清空后应回首页全部标签: {d}"
    assert "toast=[已清空全部凭据]" in d, f"应提示已清空: {d}"

    # 3) 锁定后用原主密码再次解锁：主密码未被清空。
    out = run(unlock_home() + menu_clear() + [K(CENTER), K(RIGHT), K(CENTER), K(CENTER, LONG), "dbg"])
    d = last_dbg(out)
    assert "scr=5" not in d, f"长按中键后应离开首页进入锁定页: {d}"
    out = run(unlock_home() + menu_clear() + [K(CENTER), K(RIGHT), K(CENTER), K(CENTER, LONG), "str 0 Master-Pass-1234", K(DOWN), K(CENTER), "stat", "dbg"])
    s = last_stat(out)
    d = last_dbg(out)
    assert s["vc"] == 0 and "scr=5" in d and "tab=0" in d, f"原主密码应仍可解锁空库: {s} {d}"

    # 4) 空库再次选择清空：不弹确认框，只提示没有可清空的凭据。
    out = run(unlock_home() + menu_clear() + [K(CENTER), K(RIGHT), K(CENTER), K(CENTER, LONG), "str 0 Master-Pass-1234", K(DOWN), K(CENTER)] + menu_clear() + [K(CENTER), "stat", "dbg"])
    s = last_stat(out)
    d = last_dbg(out)
    assert s["vc"] == 0 and s["dlg"] == 0, f"空库不应再开确认框: {s}"
    assert "toast=[没有可清空的凭据]" in d, f"空库应提示没有可清空凭据: {d}"
    print("PASS 清空凭据：确认框默认取消，保留 4 条凭据")
    print("PASS 清空凭据：右移确认后 vc=4→0，回首页全部标签并提示已清空")
    print("PASS 清空凭据：锁定后原主密码仍可解锁空库")
    print("PASS 清空凭据：空库再操作不弹框，提示没有可清空的凭据")
    print("ALL CLEAR CREDENTIALS REGRESSION PASSED")


if __name__ == "__main__":
    main()
