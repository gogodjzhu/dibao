#!/usr/bin/env bash
# 按 /sys 现场为 ESP32/USB 串口在容器内创建 /dev 节点（每次启动重建）。
set -euo pipefail

SUDO=""
[ "$(id -u)" -eq 0 ] || SUDO="sudo -n"

for sysdev in /sys/class/tty/ttyACM* /sys/class/tty/ttyUSB*; do
  [ -r "$sysdev/dev" ] || continue
  name="$(basename "$sysdev")"
  majmin="$(cat "$sysdev/dev")"
  $SUDO rm -f "/dev/$name"
  $SUDO mknod "/dev/$name" c "${majmin%%:*}" "${majmin##*:}"
  $SUDO chgrp dialout "/dev/$name"
  $SUDO chmod 660 "/dev/$name"
  echo "串口 -> /dev/$name ($majmin)"
done
