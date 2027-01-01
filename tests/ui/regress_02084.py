"""实机反馈 m02084 的主机回归：发送动作选择、屏幕键盘首尾循环。"""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import *


def field(out, name):
    vals = re.findall(r"(?:^|\s)" + re.escape(name) + r"=(-?\d+)", out)
    if not vals:
        raise AssertionError('缺少调试字段 %s:\n%s' % (name, out[-1500:]))
    return int(vals[-1])


def unlock_home():
    return ["init", "str 0 Master-Pass-1234", K(DOWN), K(CENTER)]


def test_keyboard_wrap():
    lines = unlock_home() + [K(RIGHT), K(RIGHT), K(RIGHT), K(CENTER), K(CENTER), "dbg"]
    out = run(lines)
    assert field(out, "kb_row") == 0 and field(out, "kb_cell") == 0, out[-800:]
    # 首行10个字符：首列按左键到末列（9），末列按右键回首列（0）。
    out = run(lines + [K(LEFT), "dbg"])
    assert field(out, "kb_cell") == 9, out[-800:]
    out = run(lines + [K(LEFT), K(RIGHT), "dbg"])
    assert field(out, "kb_cell") == 0, out[-800:]
    # 第二行只有9个字符：中间列8再按右键回0，首列0再按左键到8。
    out = run(lines + [K(LEFT), K(LEFT), K(DOWN), "dbg"])
    assert field(out, "kb_row") == 1 and field(out, "kb_cell") == 8, out[-800:]
    out = run(lines + [K(LEFT), K(LEFT), K(DOWN), K(RIGHT), "dbg"])
    assert field(out, "kb_cell") == 0, out[-800:]
    out = run(lines + [K(LEFT), K(LEFT), K(DOWN), K(RIGHT), K(LEFT), "dbg"])
    assert field(out, "kb_cell") == 8, out[-800:]
    print("PASS 屏幕键盘左右边界循环（首行10列、第二行9列）")


def test_send_actions():
    expected = {0: "仅密码", 1: "仅账号", 2: "账号+Tab+密码+Enter"}
    for action, label in expected.items():
        # 全部 -> 第一条记录 -> 详情信息 -> 详情操作，向下选择动作后确认发送。
        lines = unlock_home() + [K(DOWN), K(CENTER), K(RIGHT)] + [K(DOWN)] * action
        lines += [K(CENTER), "dbg", K(RIGHT), K(CENTER), "dbg"]
        out = run(lines)
        assert field(out, "send_act") == action, "选择「%s」后实际发送动作=%s\n%s" % (
            label, field(out, "send_act"), out[-1000:])
        print("PASS 发送动作「%s」按所选动作开始发送" % label)


if __name__ == "__main__":
    test_keyboard_wrap()
    test_send_actions()
    print("ALL UI REGRESSION PASSED")
