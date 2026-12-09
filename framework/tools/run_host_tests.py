#!/usr/bin/env python3
"""framework 固件主机逻辑测试：内核（事件/状态仓库/代理）与领域状态机。

使用固件同版 cJSON 构建；内核与服务的平台依赖全部经注入接口提供假实现。
"""
import argparse
import os
from pathlib import Path
import subprocess
import shutil

ROOT = Path(__file__).resolve().parents[1]
CORE_DIR = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))

def _default_idf_path() -> Path:
    pio_ini = ROOT / "platformio.ini"
    platform_line = next(
        (line.split("=", 1)[1].strip() for line in pio_ini.read_text().splitlines()
         if line.strip().startswith("platform ")), None)
    if platform_line:
        name, _, spec = platform_line.partition("@")
        platform_dir = CORE_DIR / "platforms" / f"{name.strip()}@{spec.strip()}"
        platform_json = platform_dir / "platform.json"
        if platform_json.is_file():
            import json
            fw = json.loads(platform_json.read_text()).get("packages", {}).get("framework-espidf", {})
            want = str(fw.get("version", "")).lstrip("~^>=< ")
            if want:
                candidate = CORE_DIR / "packages" / f"framework-espidf@{want}"
                if candidate.is_dir():
                    return candidate
    return CORE_DIR / "packages" / "framework-espidf"

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--idf-path", type=Path, default=_default_idf_path())
parser.add_argument("--sanitize", action="store_true")
args = parser.parse_args()
build = ROOT / ".build" / ("host-sanitize" if args.sanitize else "host")
cmake = shutil.which("cmake") or str(args.idf_path.parent / "tool-cmake/bin/cmake")
ctest = shutil.which("ctest") or str(Path(cmake).with_name("ctest"))
subprocess.run([cmake, "-S", str(ROOT / "test/host"), "-B", str(build),
                f"-DIDF_PATH={args.idf_path.resolve()}",
                f"-DENABLE_SANITIZERS={'ON' if args.sanitize else 'OFF'}"], check=True)
subprocess.run([cmake, "--build", str(build), "--parallel"], check=True)
subprocess.run([ctest, "--test-dir", str(build), "--output-on-failure"], check=True)
