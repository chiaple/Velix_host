#!/bin/sh
set -eu
cd "$(dirname "$0")"
for f in Velix.js Velix.wasm qtloader.js; do
    [ -s "dist/$f" ] || { echo "缺少 dist/$f，请使用完整部署包或先运行 package.sh" >&2; exit 1; }
done
docker compose version >/dev/null
if [ ! -f .env ]; then
    case "${1:-}" in
        ''|*[!a-zA-Z0-9.-]*|-*|.*|*.) echo "用法：./deploy.sh relay.example.com" >&2; exit 1 ;;
    esac
    umask 077
    key=$(od -An -N32 -tx1 /dev/urandom | tr -d ' \n')
    [ "${#key}" -eq 64 ]
    printf 'VELIX_DOMAIN=%s\nVELIX_HOST_KEY=%s\n' "$1" "$key" > .env
elif [ -n "${1:-}" ] && ! grep -Fxq "VELIX_DOMAIN=$1" .env; then
    echo "当前域名与 .env 不一致，请先核对 .env" >&2
    exit 1
fi
docker compose up -d --build --wait
echo "中转已启动。现场端注册密钥为 .env 中的 VELIX_HOST_KEY，请勿发给查看者。"
