# 后端版本

`backend/Makefile` 使用仓库 `v*` 标签生成版本号，并把版本与提交号通过 `-ldflags` 注入 `internal/buildinfo`：

```sh
make version   # version=... revision=...
make build     # 输出 bin/dibao
./bin/dibao --version
```

- 管理页、`<admin>/api/overview` 的 `build` 字段与 `--version` 共用同一信息。
- 没有 git 或没有标签时版本回退为 `dev`，提交号为 `unknown`；这不影响功能。
- 发布时沿用仓库 `v*` 标签；CI 调用 `make version` 并把 `VERSION`、`REVISION` 传给 Docker 构建参数。
- Docker 直接构建未传参数时同样显示开发版。
