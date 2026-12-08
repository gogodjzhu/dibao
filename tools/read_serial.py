#!/usr/bin/env python3
"""读取指定串口 N 秒并原样输出，用于非交互式抓取启动/崩溃日志。"""
import sys
import time

try:
    import serial
except ImportError:
    print("pyserial 不可用，请用 PlatformIO 的 python 运行本脚本", file=sys.stderr)
    sys.exit(1)

port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 15.0
reset = "--reset" in sys.argv[3:]

ser = serial.Serial(port, 115200, timeout=0.5)
if reset:
    # 与 esptool 相同的 USB-Serial/JTAG 复位时序
    ser.setDTR(False)
    ser.setRTS(True)
    time.sleep(0.1)
    ser.setRTS(False)
    time.sleep(0.1)
end = time.time() + seconds
try:
    while time.time() < end:
        data = ser.read(4096)
        if data:
            sys.stdout.write(data.decode("utf-8", "replace"))
            sys.stdout.flush()
finally:
    ser.close()
