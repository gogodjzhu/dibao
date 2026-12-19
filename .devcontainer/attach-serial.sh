#!/usr/bin/env bash
# 在容器内为 ESP32 / USB 转串口动态创建 /dev 节点。
#
# 为什么需要这个脚本：容器默认的 /dev 是隔离的 tmpfs，宿主的串口节点不会自动
# 出现在容器里；而 USB 串口的编号（ttyACM0/ttyACM1/ttyUSB0…）随插拔、换口变化。
#
# 方案（不映射任何宿主目录，保持配置干净可移植）：
#   * devcontainer.json 的 runArgs 只放行字符设备主设备号：
#       c 166:*  -> /dev/ttyACM*（ESP32-S3 内置 USB-Serial/JTAG）
#       c 188:*  -> /dev/ttyUSB*（CP210x / CH340 等 USB 转串口）
#   * 本脚本读取容器里只读的 /sys/class/tty 发现「当前」存在的串口，
#     用 mknod 在容器内按主/次设备号重建节点，并交给 dialout 组。
#   * mknod 需要 CAP_MKNOD（Docker 默认即具备），无需 privileged。
#
# 由 devcontainer 的 postStartCommand 在每次容器启动时调用；节点是临时的，
# 会话中重新插拔后可再次运行本脚本（`bash .devcontainer/attach-serial.sh`）。
set -euo pipefail

SUDO=""
if [ "$(id -u)" -ne 0 ]; then
  SUDO="sudo -n"
fi

found=0
for sysdev in /sys/class/tty/ttyACM* /sys/class/tty/ttyUSB*; do
  [ -e "$sysdev" ] || continue
  name="$(basename "$sysdev")"
  devfile="$sysdev/dev"
  [ -r "$devfile" ] || continue

  majmin="$(cat "$devfile")"
  major="${majmin%%:*}"
  minor="${majmin##*:}"
  node="/dev/$name"

  $SUDO rm -f "$node"
  $SUDO mknod "$node" c "$major" "$minor"
  $SUDO chgrp dialout "$node"
  $SUDO chmod 660 "$node"
  echo "  串口 -> $node (major:minor = $majmin)"
  found=1
done

if [ "$found" -eq 0 ]; then
  echo "  未发现串口设备。插入 ESP32 后重新运行：bash .devcontainer/attach-serial.sh"
else
  echo "  就绪。烧录：cd framework && pio run --target upload；监控：pio device monitor"
fi
