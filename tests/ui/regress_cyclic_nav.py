"""实机反馈 m02644 的主机回归：各交互界面首尾循环导航。"""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import *


def field(out, name):
    vals = re.findall(r"(?:^|\s)" + re.escape(name) + r"=(-?\d+)", out)
    if not vals:
        raise AssertionError("缺少调试字段 %s:\n%s" % (name, out[-1500:]))
    return int(vals[-1])


def unlock_home():
    return ["init", "str 0 Master-Pass-1234", K(DOWN), K(CENTER)]


def menu_base():
    return unlock_home() + [K(RIGHT)] * 3


def expect(lines, name, expected, label):
    out = run(lines + ["dbg"])
    got = field(out, name)
    assert got == expected, "%s：期望 %s=%d，实际 %d\n%s" % (label, name, expected, got, out[-1200:])
    return out


def test_home_tabs():
    base = unlock_home()
    expect(base + [K(LEFT)], "tab", 3, "首页首标签向上/左循环到末标签")
    expect(base + [K(LEFT), K(RIGHT)], "tab", 0, "首页末标签向下/右循环回首标签")
    expect(base + [K(RIGHT)] * 3, "tab", 3, "首页标签向右到末标签")
    expect(base + [K(RIGHT)] * 4, "tab", 0, "首页标签向右越过末标签回首个")
    print("PASS 首页标签栏首尾循环")


def test_all_list():
    base = unlock_home()
    expect(base + [K(UP)], "all_sel", 3, "全部列表首项向上循环到末项（4 条）")
    expect(base + [K(UP), K(DOWN)], "all_sel", 0, "全部列表末项向下循环回首项")
    print("PASS 全部凭据列表首尾循环")


def test_menu():
    base = menu_base()
    expect(base + [K(UP)], "menu_sel", 7, "菜单首项向上循环到末项（8 项）")
    expect(base + [K(UP), K(DOWN)], "menu_sel", 0, "菜单末项向下循环回首项")
    print("PASS 主菜单首尾循环")


def test_detail_actions():
    base = unlock_home() + [K(CENTER), K(RIGHT)]
    expect(base + [K(UP)], "act_sel", 6, "详情操作首项向上循环到末项（7 项）")
    expect(base + [K(UP), K(DOWN)], "act_sel", 0, "详情操作末项向下循环回首项")
    print("PASS 详情操作列表首尾循环")


def test_form():
    base = menu_base() + [K(CENTER)]
    expect(base + [K(UP)], "form_sel", 8, "新建表单首项向上循环到末项（9 项）")
    expect(base + [K(UP), K(DOWN)], "form_sel", 0, "新建表单末项向下循环回首项")
    print("PASS 凭据表单首尾循环")


def test_generator():
    base = menu_base() + [K(DOWN), K(CENTER)]
    expect(base + [K(UP)], "gen_sel", 9, "生成器首项向上循环到末项（独立入口 10 项）")
    expect(base + [K(UP), K(DOWN)], "gen_sel", 0, "生成器末项向下循环回首项")
    print("PASS 密码生成器首尾循环")


def test_keyboard_rows():
    base = menu_base() + [K(CENTER), K(CENTER)]
    expect(base + [K(UP)], "kb_row", 4, "屏幕键盘首行向上循环到末行（5 行）")
    expect(base + [K(UP), K(DOWN)], "kb_row", 0, "屏幕键盘末行向下循环回首行")
    print("PASS 屏幕键盘行首尾循环")


def test_bt_menus():
    base = menu_base() + [K(DOWN)] * 2 + [K(CENTER)]
    expect(base + [K(UP)], "bt_menu_sel", 2, "蓝牙菜单首项向上循环到末项（3 项）")
    expect(base + [K(UP), K(DOWN)], "bt_menu_sel", 0, "蓝牙菜单末项向下循环回首项")
    targets = base + [K(DOWN), K(CENTER)]
    expect(targets + [K(UP)], "targets_sel", 1, "已绑定设备首项向上循环到末项（2 台）")
    expect(targets + [K(UP), K(DOWN)], "targets_sel", 0, "已绑定设备末项向下循环回首项")
    acts = targets + [K(CENTER)]
    expect(acts + [K(UP)], "target_act_sel", 2, "设备操作首项向上循环到末项（3 项）")
    expect(acts + [K(UP), K(DOWN)], "target_act_sel", 0, "设备操作末项向下循环回首项")
    print("PASS 蓝牙菜单、已绑定设备和设备操作首尾循环")


def test_mgmt_entry():
    base = menu_base() + [K(DOWN)] * 3 + [K(CENTER)]
    expect(base + [K(UP)], "mgmt_entry_sel", 2, "管理入口首项向上循环到末项（3 项）")
    expect(base + [K(UP), K(DOWN)], "mgmt_entry_sel", 0, "管理入口末项向下循环回首项")
    print("PASS 管理入口首尾循环")


def test_settings():
    base = menu_base() + [K(DOWN)] * 4 + [K(CENTER)]
    expect(base + [K(UP)], "set_sel", 4, "设置菜单首项向上循环到末项（5 项）")
    expect(base + [K(UP), K(DOWN)], "set_sel", 0, "设置菜单末项向下循环回首项")
    auto = base + [K(CENTER)]
    expect(auto + [K(DOWN)] * 3, "autolock_sel", 4, "自动锁定向下到末项（当前 60 秒为第 2 项）")
    expect(auto + [K(DOWN)] * 4, "autolock_sel", 0, "自动锁定末项向下循环回首项")
    expect(auto + [K(UP)], "autolock_sel", 0, "自动锁定首项向上循环到末项")
    print("PASS 设置菜单与自动锁定选项首尾循环")


def test_send_confirm():
    base = unlock_home() + [K(DOWN), K(CENTER), K(RIGHT), K(CENTER)]
    expect(base, "send_sel", 0, "发送确认默认焦点在取消")
    expect(base + [K(RIGHT)], "send_sel", 1, "发送确认右键到确认")
    expect(base + [K(RIGHT), K(RIGHT)], "send_sel", 0, "发送确认末项向右循环回取消")
    expect(base + [K(LEFT)], "send_sel", 1, "发送确认首项向左循环到确认")
    print("PASS 发送确认两按钮左右循环")


def test_lock_focus():
    base = ["init", "str 0 Master-Pass-1234"]
    expect(base, "lock_focus", 0, "锁定页默认焦点在解锁")
    expect(base + [K(UP)], "lock_focus", 1, "锁定页首项向上循环到末项")
    expect(base + [K(UP), K(DOWN)], "lock_focus", 0, "锁定页末项向下循环回首项")
    print("PASS 锁定页焦点首尾循环")


if __name__ == "__main__":
    test_home_tabs()
    test_all_list()
    test_menu()
    test_detail_actions()
    test_form()
    test_generator()
    test_keyboard_rows()
    test_bt_menus()
    test_mgmt_entry()
    test_settings()
    test_send_confirm()
    test_lock_focus()
    print("ALL CYCLIC NAV REGRESSION PASSED")
