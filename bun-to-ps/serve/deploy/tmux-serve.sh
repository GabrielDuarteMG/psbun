#!/usr/bin/env bash
# psbun-serve in a detached tmux session (survives SSH logout). GPL-3.0-or-later.
#   deploy/tmux-serve.sh start|status|stop|attach
# Needs PSBUN_BUN, PSBUN_APP and PSBUN_PORT in the environment (or PSBUN_ENV_FILE to source).
set -euo pipefail
SESSION=psbun-serve
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ -n "${PSBUN_ENV_FILE:-}" ]]; then set -a; . "$PSBUN_ENV_FILE"; set +a; fi
: "${PSBUN_BUN:=$(command -v bun)}"
: "${PSBUN_HEALTH_PATH:=/healthz}"

case "${1:-}" in
start)
    : "${PSBUN_APP:?set PSBUN_APP}" "${PSBUN_PORT:?set PSBUN_PORT}"
    if tmux has-session -t "$SESSION" 2>/dev/null; then echo "session $SESSION already exists" >&2; exit 1; fi
    ulimit -n 4096
    tmux new-session -d -s "$SESSION" "$PSBUN_BUN $DIR/src/cli.js run --supervise $PSBUN_APP"
    for _ in $(seq 1 150); do
        curl -fsS "http://127.0.0.1:$PSBUN_PORT$PSBUN_HEALTH_PATH" >/dev/null 2>&1 && { echo "started in tmux session $SESSION"; exit 0; }
        tmux has-session -t "$SESSION" 2>/dev/null || { echo "server exited during start" >&2; exit 1; }
        sleep 0.2
    done
    echo "health not ready after 30 s" >&2; exit 1 ;;
status)
    : "${PSBUN_PORT:?set PSBUN_PORT}"
    tmux has-session -t "$SESSION"
    curl -fsS "http://127.0.0.1:$PSBUN_PORT$PSBUN_HEALTH_PATH"; echo ;;
stop)
    tmux has-session -t "$SESSION" 2>/dev/null || { echo "not running"; exit 0; }
    tmux send-keys -t "$SESSION" C-c
    for _ in $(seq 1 45); do
        tmux has-session -t "$SESSION" 2>/dev/null || { echo "stopped"; exit 0; }
        sleep 1
    done
    tmux kill-session -t "$SESSION"; echo "killed session after 45 s" ;;
attach)
    exec tmux attach -t "$SESSION" ;;
*)
    echo "usage: $0 start|status|stop|attach" >&2; exit 2 ;;
esac
