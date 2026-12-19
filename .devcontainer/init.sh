#!/usr/bin/env bash
# dibao devcontainer 初始化脚本。
#
# 设计原则：能用现成镜像 / devcontainer feature 解决的都不放这里，这里只做
# feature 覆盖不到的初始化。当前唯一需要它的是 **PlatformIO Core**：没有任何
# 官方 feature 提供它，而 framework/ 固件（ESP-IDF + LVGL）必须用 pio。
#
# 其余运行时全部由基础镜像 + feature 提供：
#   Go 1.22  <- ghcr.io/devcontainers/features/go
#   Node 22  <- ghcr.io/devcontainers/features/node
#   Python3  <- ghcr.io/devcontainers/features/python (os-provided)
#
# ESP-IDF 工具链（约 1~2GB）不在这里预装：首次 `pio run` 时按 platformio.ini
# 自动下载到容器内的 ~/.platformio（配置里不做任何宿主目录/命名卷映射）。
set -euo pipefail

PIO_VERSION="${PIO_VERSION:-6.2.0}"
PIO_CORE_DIR="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}"
PENV="$PIO_CORE_DIR/penv"

echo "==> [init] PlatformIO Core ${PIO_VERSION} -> ${PENV}"
if [ ! -x "$PENV/bin/pio" ] || ! "$PENV/bin/pio" --version 2>/dev/null | grep -q "${PIO_VERSION}"; then
  python3 -m venv "$PENV"
  "$PENV/bin/pip" install --no-cache-dir --upgrade pip
  "$PENV/bin/pip" install --no-cache-dir "platformio==${PIO_VERSION}"
else
  echo "    已安装，跳过。"
fi

# 把 pio / platformio 暴露到 PATH（remoteEnv 已包含 ~/.local/bin）。
mkdir -p "$HOME/.local/bin"
for bin in platformio pio piodebuggdb; do
  if [ -x "$PENV/bin/$bin" ]; then
    ln -sf "$PENV/bin/$bin" "$HOME/.local/bin/$bin"
  fi
done

echo "==> [init] $("$PENV/bin/pio" --version 2>/dev/null || echo 'PlatformIO 安装异常，请查看日志')"
echo "==> [init] 完成。首次构建固件：cd framework && pio run（会自动拉取 ESP-IDF 工具链）。"
