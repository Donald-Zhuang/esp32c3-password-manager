"""m03316 回归：正常锁定页不提供清除入口；清除保险库移到解锁后的菜单页。"""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import *


def field(out, name):
    vals = re.findall(r"(?:^|\s)" + re.escape(name) + r"=(-?\d+)", out)
    if not vals:
        raise AssertionError("缺少调试字段 %s:\n%s" % (name, out[-1500:]))
    return int(vals[-1])


def last_stat(out):
    rows = re.findall(r"STAT flush=(\d+) vc=(\d+) compact=(\d+) scr=(\d+) dlg=(\d+) dirty=(\d+)", out)
    assert rows, "缺少 STAT 输出"
    return dict(zip(("flush", "vc", "compact", "scr", "dlg", "dirty"), map(int, rows[-1])))


def unlock_home():
    return ["init", "str 0 Master-Pass-1234", K(DOWN), K(CENTER)]


def menu_base():
    return unlock_home() + [K(RIGHT)] * 3


def main():
    # 1) 锁定页长按中键不再进入清除流程。
    out = run(["init", "str 0 Master-Pass-1234", K(CENTER, LONG), "stat", "dbg", Shot("lock_no_clear")])
    s = last_stat(out)
    assert s["scr"] == 3 and s["dlg"] == 0, f"锁定页长按后应仍在锁定页: {s}"
    assert field(out, "reset_sel") == 0, f"锁定页不应进入重置入口: {out[-600:]}"
    print("PASS 锁定页长按中键不再进入清除保险库")

    # 2) 解锁后菜单：末项向上/向下循环经过“清除保险库”。
    out = run(menu_base() + [K(UP), "dbg"])
    assert field(out, "menu_sel") == 7, "菜单首项向上应到末项“锁定”"
    out = run(menu_base() + [K(UP), K(UP), "dbg"])
    assert field(out, "menu_sel") == 6, "再向上应到“清除保险库”"
    out = run(menu_base() + [K(UP), K(UP), K(DOWN), "dbg"])
    assert field(out, "menu_sel") == 7, "向下应回到“锁定”"
    print("PASS 解锁菜单含“清除保险库”且首尾循环")

    # 3) 菜单进入清除保险库，取消后回原菜单项并保留数据。
    out = run(menu_base() + [K(UP), K(UP), K(CENTER), "stat", "dbg", Shot("menu_clear_vault")])
    s = last_stat(out)
    assert s["scr"] == 27 and s["dlg"] == 0, f"应进入清除保险库说明页: {s}"
    assert s["vc"] == 4, f"进入说明页不应删除数据: {s}"
    out = run(menu_base() + [K(UP), K(UP), K(CENTER), K(CENTER), "stat", "dbg"])
    s = last_stat(out)
    assert s["scr"] == 5 and s["dlg"] == 0 and s["vc"] == 4, f"默认取消应回菜单并保留数据: {s}"
    assert field(out, "tab") == 3 and field(out, "menu_sel") == 6, f"应回到菜单页并保留“清除保险库”选中: {out[-800:]}"
    print("PASS 菜单进入清除保险库，默认取消回菜单且保留凭据")

    # 4) 最终确认框默认取消：回菜单，数据保留。
    out = run(menu_base() + [K(UP), K(UP), K(CENTER), K(RIGHT), K(CENTER), K(RIGHT), K(CENTER), K(CENTER), "stat", "dbg"])
    s = last_stat(out)
    assert s["scr"] == 5 and s["dlg"] == 0 and s["vc"] == 4, f"最终确认取消后应回菜单并保留数据: {s}"
    assert field(out, "tab") == 3 and field(out, "menu_sel") == 6, f"应回菜单“清除保险库”项: {out[-800:]}"
    print("PASS 清除保险库最终确认取消后回菜单且数据保留")

    # 5) 两次确认后真正清除：进入首次设置页，凭据清空。
    out = run(menu_base() + [K(UP), K(UP), K(CENTER), K(RIGHT), K(CENTER), K(RIGHT), K(CENTER), K(RIGHT), K(CENTER), "stat", "dbg", Shot("menu_clear_vault_done")])
    s = last_stat(out)
    assert s["scr"] == 1 and s["vc"] == 0 and s["dlg"] == 0, f"清除成功应进入欢迎/首次设置页且凭据清空: {s}"
    assert "toast=[已清除保险库，可重新设置主密码]" in out, f"应提示已清除保险库: {out[-800:]}"
    print("PASS 菜单清除保险库经两次确认后清除并回到欢迎页")

    # 6) 管理入口开启失败时，消息页显示错误码与阶段（注入 ESP_ERR_INVALID_ARG / 启动网页服务）。
    out = run(unlock_home() + ["ble 8 258", "ble 9 1"] + [K(RIGHT)] * 3 + [K(DOWN)] * 3 + [K(CENTER), K(DOWN), K(CENTER), K(RIGHT), K(CENTER), "stat", "dbg", Shot("mgmt_error_code")])
    s = last_stat(out)
    assert s["scr"] == 29 and s["dlg"] == 0, f"开启失败应停留在消息页: {s}"
    assert "msg_title=[开启失败]" in out, f"消息标题应为开启失败: {out[-1200:]}"
    assert "错误码: 0x102" in out, f"应显示十六进制错误码 0x102: {out[-1200:]}"
    assert "阶段: 启动网页服务" in out, f"应显示失败阶段: {out[-1200:]}"
    print("PASS 管理入口开启失败消息页显示错误码 0x102 与阶段“启动网页服务”")
    print("ALL 03316 REGRESSION PASSED")


if __name__ == "__main__":
    main()
