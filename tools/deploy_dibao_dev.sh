#!/usr/bin/env bash
# 发布 dibao 开发版到生产（仅切换 bundle/gogodjzhu 下的 dibao 服务）。
# 用法：bash tools/deploy_dibao_dev.sh --deploy
# 回滚：按脚本末尾打印的 STAMP 恢复 compose 文件后重新 up -d。
set -euo pipefail

IMAGE_TAG="${IMAGE_TAG:-djzhu/dibao:pomodoro-imgfix-20261208}"
SSH_TARGET="${SSH_TARGET:-ubuntu@gogodjzhu.com}"
SSH_PORT="${SSH_PORT:-2212}"
BUNDLE="/home/ubuntu/src/go/src/gogonotebook/cloud/docker-compose/bundle/gogodjzhu"

if [[ "${1:-}" != "--deploy" ]]; then
  echo "拒绝执行：请显式传入 --deploy"
  echo "用法：bash tools/deploy_dibao_dev.sh --deploy"
  exit 2
fi

echo "== 目标 =="
echo "  ssh:   ${SSH_TARGET}:${SSH_PORT}"
echo "  bundle: ${BUNDLE}"
echo "  image: ${IMAGE_TAG}"
echo

ssh -p "${SSH_PORT}" -o BatchMode=yes -o ConnectTimeout=10 "${SSH_TARGET}" \
  "IMAGE_TAG='${IMAGE_TAG}' BUNDLE='${BUNDLE}' bash -s" <<'REMOTE'
set -euo pipefail
cd "$BUNDLE"

if ! sudo docker image inspect "$IMAGE_TAG" >/dev/null 2>&1; then
  echo "镜像不存在：$IMAGE_TAG"
  exit 1
fi

STAMP="$(date +%Y%m%d-%H%M%S)"
echo "STAMP=$STAMP"
echo "== 备份 =="
sudo cp -a docker-compose.dibao.yml "docker-compose.dibao.yml.bak-$STAMP"
sudo cp -a config/dibao/config.yaml "config/dibao/config.yaml.bak-$STAMP"
sudo mkdir -p "/data/app/dibao/data/backup-$STAMP"
sudo sh -c "cp -a /data/app/dibao/data/dibao.db* '/data/app/dibao/data/backup-$STAMP/'"

echo "== 切换镜像 =="
sudo sed -i "s|^[[:space:]]*image:.*dibao.*|    image: ${IMAGE_TAG}|" docker-compose.dibao.yml
grep -n "image:" docker-compose.dibao.yml

echo "== 启动 dibao =="
sudo docker compose -f docker-compose.dibao.yml up -d dibao

sleep 3
echo "== 容器状态 =="
sudo docker ps --filter name=dibao --format "{{.Names}} | {{.Image}} | {{.Status}} | {{.Ports}}"
echo "== 最近日志 =="
sudo docker logs --tail 60 dibao 2>&1 || true
echo "== 容器内健康检查 =="
sudo docker exec dibao sh -c 'wget -qO- http://127.0.0.1:8088/v1/health' 2>&1 || true
echo
echo "== 回滚命令 =="
echo "cd $BUNDLE"
echo "sudo cp -a docker-compose.dibao.yml.bak-$STAMP docker-compose.dibao.yml"
echo "sudo docker compose -f docker-compose.dibao.yml up -d dibao"
echo "数据库备份：/data/app/dibao/data/backup-$STAMP/"
echo "配置备份：config/dibao/config.yaml.bak-$STAMP"
REMOTE

echo
echo "== 域名健康检查 =="
curl -fsS --max-time 15 https://dibao.gogodjzhu.com/v1/health || true
echo
