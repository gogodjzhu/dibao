# dibao 开发容器（devcontainer）

用 VS Code 打开本仓库后执行 **Dev Containers: Reopen in Container**（或
`Reopen in Container`），即可获得一个包含后端、前端、固件全套工具链的开发环境。

## 环境是怎么拼出来的

优先用现成镜像和 devcontainer feature，只有 feature 覆盖不到的两处才用脚本兜底：

| 组成 | 来源 |
| --- | --- |
| 基础镜像 | `mcr.microsoft.com/devcontainers/base:bookworm`（官方通用镜像，多架构） |
| Go 1.22 | feature `ghcr.io/devcontainers/features/go:1` |
| Node 22（前端） | feature `ghcr.io/devcontainers/features/node:1` |
| Python 3.11（固件/脚本） | feature `ghcr.io/devcontainers/features/python:1`（`os-provided`） |
| Docker CLI（构建部署镜像） | feature `ghcr.io/devcontainers/features/docker-outside-of-docker:1` |
| **PlatformIO Core 6.2.0** | `init.sh`（无对应 feature） |
| **固件串口节点** | `attach-serial.sh`（见下节，无对应 feature） |

`init.sh` 只做一件事：在 `~/.platformio/penv` 里装 PlatformIO Core 6.2.0，并把
`pio` 软链到 `~/.local/bin`。ESP-IDF 工具链不预装，首次 `pio run` 自动下载到容器
内的 `~/.platformio`。整个配置没有任何宿主目录/命名卷映射，重建容器会重新下载。

## 固件串口：动态创建节点，不映射宿主目录

固件的控制台/烧录口是 ESP32-S3 的 USB-Serial/JTAG，在宿主上是 `/dev/ttyACM*`，
且插拔/换口后编号会变。所以既不能写死 `--device=/dev/ttyACM0`（设备不在时容器
起不来），也不想把宿主 `/dev` 整个挂进来（那是在配置里做本地目录映射，不可移植）。
这里的做法完全不碰宿主路径：

1. `runArgs` 只放行字符设备主设备号（可移植的能力声明）：
   - `--device-cgroup-rule=c 166:* rmw` → `ttyACM*`（ESP32-S3 USB-Serial/JTAG）
   - `--device-cgroup-rule=c 188:* rmw` → `ttyUSB*`（CP210x / CH340）
2. `--group-add=dialout`：与镜像里的 `dialout`(gid 20) 对齐，获得串口读写权限；
3. `postStartCommand` 调用 `attach-serial.sh`：读取容器里只读的 `/sys/class/tty`
   发现当前存在的串口，用 `mknod` 按主/次设备号在容器内重建 `/dev/ttyACM*` /
   `/dev/ttyUSB*` 节点并交给 `dialout` 组。`mknod` 需要 `CAP_MKNOD`，Docker 默认
   就有，无需 `privileged`。

这样：配置里没有任何宿主路径/目录映射；换口、换机器都不用改；没插板子容器也能
正常启动。`pio run --target upload` / `pio device monitor` 会自动识别端口。

会话中途重新插拔后，重新跑一次脚本即可（节点是容器内临时节点）：

```sh
bash .devcontainer/attach-serial.sh
```

容器内验证串口：

```sh
ls -l /dev/ttyACM*        # 应能看到节点，且属主是 dialout、当前用户在 dialout 组
stty -F /dev/ttyACM0      # 能打印 115200 baud 说明权限 OK
```

## 常用命令

```sh
# 后端
cd backend && make build && go test ./...
# 前端
cd backend/web && npm install && npm run build
# 固件
cd framework && pio run && pio run --target upload
CC=gcc python3 tools/run_host_tests.py --sanitize
```

第一次构建固件要下载 ESP-IDF 工具链（约 1~2GB，仅首次）。
