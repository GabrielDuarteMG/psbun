#!/usr/bin/env bash
# Remove o lixo que `bun x` deixa em /data no PS5 enquanto o spawn ignora cwd:
# /data/node_modules, /data/package.json, /data/bun.lock, /data/bun.lockb.
# Apaga SOMENTE esses quatro caminhos fixos. Uso:
#   PS5_HOST=<ip> tools/ps5-clean-bunx-data.sh [--dry-run]
set -euo pipefail

: "${PS5_HOST:?defina PS5_HOST com o IP do console}"
SSH_PORT="${SSH_PORT:-2222}"
SSH_USER="${SSH_USER:-ps5term}"
DRY_RUN=0
[[ "${1:-}" == "--dry-run" ]] && DRY_RUN=1

remote_script=/data/ps5term/bun/tmp/clean-bunx-data.js
local_script="$(mktemp --suffix=.js)"
trap 'rm -f "$local_script"' EXIT
# mktemp cria 0600 e o SFTP preserva o modo; o bun no console precisa ler.
chmod 644 "$local_script"

cat > "$local_script" <<EOF
const fs = require("fs");
const paths = ["/data/node_modules", "/data/package.json", "/data/bun.lock", "/data/bun.lockb"];
const state = () => paths.map(p => p + "=" + fs.existsSync(p)).join(" ");
console.log("antes:", state());
if (fs.existsSync("/data/package.json")) console.log("package.json:", JSON.stringify(fs.readFileSync("/data/package.json", "utf8")));
if (!$DRY_RUN) {
  for (const p of paths) fs.rmSync(p, { recursive: true, force: true });
  console.log("depois:", state());
}
EOF

ssh_opts=(-q -o BatchMode=yes -o ConnectTimeout=10)
# O exec SSH do PS5Term recusa comandos longos: o script vai por SFTP.
timeout 30 sftp "${ssh_opts[@]}" -P "$SSH_PORT" "$SSH_USER@$PS5_HOST" <<< "put $local_script $remote_script" >/dev/null
status=0
timeout 300 ssh "${ssh_opts[@]}" -T -p "$SSH_PORT" "$SSH_USER@$PS5_HOST" "bun $remote_script" || status=$?
timeout 30 sftp "${ssh_opts[@]}" -P "$SSH_PORT" "$SSH_USER@$PS5_HOST" <<< "rm $remote_script" >/dev/null || true
exit "$status"
