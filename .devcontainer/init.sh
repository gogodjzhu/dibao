#!/usr/bin/env bash
# 安装 PlatformIO Core：feature 覆盖不到的唯一依赖。
set -euo pipefail

PIO_VERSION="${PIO_VERSION:-6.2.0}"
PENV="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/penv"

if [ ! -x "$PENV/bin/pio" ] || ! "$PENV/bin/pio" --version 2>/dev/null | grep -q "$PIO_VERSION"; then
  python3 -m venv "$PENV"
  "$PENV/bin/pip" install --no-cache-dir --upgrade pip
  "$PENV/bin/pip" install --no-cache-dir "platformio==${PIO_VERSION}"
fi

mkdir -p "$HOME/.local/bin"
for bin in pio platformio piodebuggdb; do
  [ -x "$PENV/bin/$bin" ] && ln -sf "$PENV/bin/$bin" "$HOME/.local/bin/$bin"
done

"$PENV/bin/pio" --version
