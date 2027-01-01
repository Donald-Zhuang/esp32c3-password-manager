import serial, time, sys
port = sys.argv[1] if len(sys.argv) > 1 else 'COM5'
s = serial.Serial(port, 115200, timeout=0.2)
time.sleep(0.3)
s.reset_input_buffer()
t = time.time()
data = b''
while time.time() - t < 6:
    data += s.read(4096)
print('bytes', len(data))
print(data.decode('utf-8', 'replace')[:8000])
s.close()