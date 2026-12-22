# dibao 开发容器

VS Code 里打开仓库自带的 `dibao.code-workspace`，再执行 **Reopen in Container**。

## 组成

| 组件 | 来源 |
| --- | --- |
| 基础镜像 | `mcr.microsoft.com/devcontainers/base:bookworm` |
| Go 1.22 / Node 22 / Python 3.11 | feature `devcontainers/features`（go / node / python） |
| Docker CLI | feature `docker-outside-of-docker` |
| PlatformIO Core 6.2.0 | `init.sh`（无对应 feature） |
| 固件串口节点 | `attach-serial.sh`（无对应 feature） |

## 固件串口

配置里不映射宿主目录。`runArgs` 只放行字符设备主设备号（`c 166:*` = ttyACM、
`c 188:*` = ttyUSB）并加入 `dialout` 组；`postStartCommand` 调用
`attach-serial.sh`，读取容器内只读的 `/sys/class/tty` 用 `mknod` 现场建出
`/dev/ttyACM*`，每次启动重建。会话中途重新插拔后重跑一次即可：

```sh
bash .devcontainer/attach-serial.sh
```

## PlatformIO 插件

PlatformIO 只把「根目录含 `platformio.ini` 的工作区文件夹」当作项目；固件在
`framework/` 子目录，所以只打开仓库根目录时插件识别不到。`dibao.code-workspace`
把 `framework` 也列为一个工作区文件夹，用它打开即可。

## 常用命令

```sh
cd backend && make build && go test ./...
cd backend/web && npm install && npm run build
cd framework && pio run && pio run --target upload
```
