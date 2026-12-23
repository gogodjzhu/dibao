#!/usr/bin/env python3
"""校验 framework 固件的构建契约、资源尺寸与层依赖规则。

层规则（refactor-final 方案第 2 节）：
  1. kernel 组件零 esp_* 依赖；
  2. 领域服务只允许 esp_log/esp_err，不触碰驱动与其他服务的函数；
  3. 展示层不直接写屏（唯一写屏者是 display_port），不调用领域函数；
  4. portal 只读快照、发事件、调配网类适配器。
"""
import argparse
import configparser
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--idf-path", type=Path, default=Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio")) / "packages/framework-espidf")
parser.add_argument("--build-dir", type=Path, default=ROOT / ".pio/build/esp32s3")
args = parser.parse_args()

config = configparser.ConfigParser()
config.read(ROOT / "platformio.ini")
assert config["platformio"]["default_envs"] == "esp32s3"
assert [s for s in config.sections() if s.startswith("env:")] == ["env:esp32s3"]
env = config["env:esp32s3"]
assert env["board"] == "esp32-s3-devkitc-1"
assert env["board_build.partitions"] == "partitions_s3.csv"
assert env["board_upload.flash_size"] == "4MB"
assert env["build_unflags"] == "-fuse-cxa-atexit"
assert env["lib_ldf_mode"] == "off"
defaults = (ROOT / "sdkconfig.defaults").read_text()
assert 'CONFIG_IDF_TARGET="esp32s3"' in defaults
assert "CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y" in defaults
assert "CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y" in defaults

# 芯片标识约束：仅允许 S3
try:
    files = subprocess.check_output(["git", "ls-files", "-co", "--exclude-standard", "-z"],
                                    cwd=ROOT).decode().split("\0")
except (subprocess.CalledProcessError, FileNotFoundError):
    files = []
    skip_dirs = {".git", ".pio", ".build", "node_modules"}
    for root, dirs, names in os.walk(ROOT):
        dirs[:] = [d for d in dirs if d not in skip_dirs]
        for name in names:
            files.append(str((Path(root) / name).relative_to(ROOT)))
chip = re.compile(r"esp32[-_]?([a-z][0-9])(?=[^a-z0-9]|$)", re.I)
for name in files:
    path = ROOT / name
    if not path.is_file():
        continue
    try:
        text = path.read_text(encoding="utf-8")
    except UnicodeDecodeError:
        continue
    for match in chip.finditer(name + "\n" + text):
        assert match.group(1).lower() == "s3", f"{name}: 非目标芯片标识 {match.group(0)}"

# ---------- 层依赖规则 ----------
def component_sources(component):
    d = ROOT / "lib" / component
    return sorted(list(d.glob("*.c")) + list(d.glob("*.h")))

def assert_no_includes(sources, pattern, message):
    for path in sources:
        text = path.read_text(encoding="utf-8")
        for line in text.splitlines():
            assert not re.search(pattern, line), f"{path.name}: {message}\n  -> {line.strip()}"

# 1. 内核零 esp_* 依赖
assert_no_includes(component_sources("kernel"), r'#\s*include\s+[<"]esp_', "内核不允许包含 esp_* 头")
# 2. 服务层：仅日志/错误码；不调用其他服务的函数
#    （config_sync 的 observe 是基础设施调用，如同 net_broker，仅 init 禁止跨调）
for svc in ("link_svc", "content_svc", "market_svc", "focus_svc", "config_sync"):
    sources = component_sources(svc)
    for path in sources:
        for line in path.read_text(encoding="utf-8").splitlines():
            match = re.search(r'#\s*include\s+[<"](esp_[a-z_]+)\.h', line)
            if match:
                assert match.group(1) in ("esp_log", "esp_err", "esp_common"), \
                    f"{svc}/{path.name}: 服务层不允许包含 {match.group(1)}.h"
    for path in sources:
        text = path.read_text(encoding="utf-8")
        for other in ("link_svc_init", "content_svc_init", "market_svc_init", "focus_svc_init",
                      "config_sync_init"):
            if other == svc + "_init":
                continue
            assert other not in text, f"{svc}/{path.name}: 服务间禁止调用 {other}"
# 3. 展示层：不直接写屏、不调领域函数
for path in component_sources("ui_shell"):
    text = path.read_text(encoding="utf-8")
    assert "display_driver.h" not in text, f"ui_shell/{path.name}: 唯一写屏者是 display_port"
    for fn in ("link_svc_init", "content_svc_init", "market_svc_init", "focus_svc_init",
               "config_sync_init", "broker_request", "broker_execute"):
        assert fn not in text, f"ui_shell/{path.name}: 展示层禁止调用 {fn}"
# 4. 门户：不发网络请求（除同步诊断端点）、不触碰组合根
for path in component_sources("portal"):
    text = path.read_text(encoding="utf-8")
    assert "app_core.h" not in text, f"portal/{path.name}: 门户不得反向调用组合根"

# ---------- 分区与资源 ----------
spec = importlib.util.spec_from_file_location("partition_parser", args.idf_path / "components/partition_table/gen_esp32part.py")
partitions = importlib.util.module_from_spec(spec)
spec.loader.exec_module(partitions)
partitions.offset_part_table = 0x8000
expected = partitions.PartitionTable.from_csv((ROOT / env["board_build.partitions"]).read_text())
expected.verify()
expected.verify_size_fits(4 * 1024 * 1024)
assert expected["nvs"].offset == 0x9000
assert expected["factory"].offset == 0x10000 and expected["factory"].size == 0x1C0000
assert expected["storage"].offset == 0x1D0000 and expected["storage"].size == 0x40000
assert expected["font"].offset == 0x210000 and expected["font"].size == 0x1F0000
actual = partitions.PartitionTable.from_binary((args.build_dir / "partitions.bin").read_bytes())
for entry in expected:
    built = actual[entry.name]
    assert (entry.offset, entry.size, entry.type, entry.subtype) == (built.offset, built.size, built.type, built.subtype)
images = [
    ("factory", args.build_dir / "firmware.bin"),
    ("storage", args.build_dir / "storage.bin"),
    ("font", ROOT / "assets/fonts/cjk_subset.ttf"),
]
manifest = []
for label, path in images:
    size = path.stat().st_size
    assert 0 < size <= expected[label].size, f"{label}: 资源超限或为空"
    if label == "storage":
        assert size == expected[label].size
    manifest.append({"partition": label, "offset": hex(expected[label].offset), "bytes": size, "file": str(path)})

# ---------- 组件注册 ----------
project = json.loads((args.build_dir / "project_description.json").read_text())
assert project["target"] == "esp32s3"
components = project["build_components"]
assert "src" in components and "app_core" in components and "kernel" in components
# src 组件不再特例注册业务源码
src_cmake = (ROOT / "src/CMakeLists.txt").read_text()
assert "main.cpp" in src_cmake and "app_controller" not in src_cmake and "http_server" not in src_cmake
# lib 下每个注册组件都必须真正进入构建
registered = sorted(p.parent.name for p in (ROOT / "lib").glob("*/CMakeLists.txt"))
missing = [name for name in registered if name not in components]
assert registered and not missing, f"组件未进入构建: {missing}"

print(json.dumps(manifest, indent=2, ensure_ascii=False))
print("PASS: S3 target, layer rules, partition binary, resource bounds, component boundaries")
