# -*- coding: utf-8 -*-
import sys, time, ctypes
ctypes.windll.shcore.SetProcessDpiAwareness(2)
from pathlib import Path
ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT/'tests'/'pc'))
import tkinter as tk
from PIL import ImageGrab
from pc_test_support import FakeDevice, pm_protocol
import pm_gui
from unittest import mock

OUT=ROOT/'docs'/'user-guide'/'manual-assets'
OUT.mkdir(parents=True,exist_ok=True)

def pump(root, app, timeout=8.0, until=None):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        root.update()
        if until is not None and until(): return True
        time.sleep(0.01)
    root.update(); return bool(until()) if until else True

records=[
    {'title':'GitHub','username':'demo-user','password':'Demo-Pass-A1!','url':'https://github.com','tags':'开发,代码','notes':'合成演示数据','favorite':True},
    {'title':'公司邮箱','username':'demo@example.test','password':'Demo-Mail-02','url':'https://mail.example.test','tags':'工作,邮箱','notes':'合成演示数据','favorite':False},
    {'title':'家庭路由器','username':'admin','password':'Demo-Router-03','url':'http://192.168.1.1','tags':'家庭,网络','notes':'合成演示数据','favorite':False},
    {'title':'论坛账号','username':'tester','password':'Demo-Forum-04','url':'https://forum.example.test','tags':'社区','notes':'合成演示数据','favorite':False},
    {'title':'云服务控制台','username':'ops-demo','password':'Demo-Cloud-05','url':'https://console.example.test','tags':'工作,云','notes':'合成演示数据','favorite':True},
]
root=tk.Tk()
root.tk.call('tk','scaling',96.0/72.0)
msg=[]
patchers=[]
for name in ('showinfo','showerror','showwarning'):
    patchers.append(mock.patch.object(pm_gui.messagebox,name,side_effect=lambda *a,**k: msg.append(a) or True)); patchers[-1].start()
device=FakeDevice(records=records,capacity_total=4*1024*1024)
created=[]
def factory(port):
    tr=pm_protocol.FakeTransport(responder=device.handle); device.transport=tr; created.append(tr); return tr
app=pm_gui.PasswordManagerApp(root,transport_factory=factory,port_lister=lambda:[('COM5','USB 串行设备（演示）')])
print('scale',root.tk.call('tk','scaling'))
root.geometry('1010x830+20+20')
pump(root,app,2)
values=tuple(app.port_combo['values']); print('ports',values); app.port_var.set(values[0]); app._connect()
ok=pump(root,app,10,lambda: app.client is not None and app._list_loaded and app._busy_kind is None)
print('connected',ok,app.records_info_var.get())
root.lift(); pump(root,app,1)
def grab(name):
    root.update_idletasks(); pump(root,app,0.3)
    class R(ctypes.Structure):
        _fields_=[('left',ctypes.c_long),('top',ctypes.c_long),('right',ctypes.c_long),('bottom',ctypes.c_long)]
    user32=ctypes.windll.user32; dwmapi=ctypes.windll.dwmapi
    user32.GetParent.argtypes=[ctypes.c_void_p]; user32.GetParent.restype=ctypes.c_void_p
    user32.GetWindowRect.argtypes=[ctypes.c_void_p,ctypes.POINTER(R)]
    dwmapi.DwmGetWindowAttribute.argtypes=[ctypes.c_void_p,ctypes.c_uint,ctypes.c_void_p,ctypes.c_uint]
    hwnd=user32.GetParent(root.winfo_id()) or root.winfo_id()
    rect=R()
    # 扩展边框不含窗口阴影；失败时退回 GetWindowRect（可能包含少量阴影/桌面边缘）。
    hr=dwmapi.DwmGetWindowAttribute(hwnd,9,ctypes.byref(rect),ctypes.sizeof(rect))
    if hr!=0: user32.GetWindowRect(hwnd,ctypes.byref(rect))
    bbox=(rect.left,rect.top,rect.right,rect.bottom)
    ImageGrab.grab(bbox=bbox).save(OUT/name)
    print('saved',name,*bbox,'dwm',hr)
# select first record and load detail
iid=app.records_tree.get_children()[0]
app.records_tree.selection_set(iid); root.update()
pump(root,app,8,lambda: app._busy_kind is None and app._detail_record is not None)
grab('pc_main.png')
# generator tab
app.notebook.select(1); grab('pc_generator.png')
# backup tab
app.notebook.select(2); grab('pc_backup.png')
try: app._on_close()
except Exception: pass
try: root.destroy()
except Exception: pass
for p in patchers: p.stop()
print('done')
