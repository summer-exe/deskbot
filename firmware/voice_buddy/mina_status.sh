#!/usr/bin/env bash
# Post Mina's work status to the desk buddy (ntfy.sh topic from ntfy_topic.txt next to this script).
# usage: mina_status.sh <thinking|typing|wait|done|idle> "short text"
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
TOPIC="$(tr -d ' \r\n' < "$DIR/ntfy_topic.txt")"
STATE="${1:-}"; TEXT="${2:-}"
case "$STATE" in thinking|typing|wait|done|idle) ;; *) echo "usage: $0 <thinking|typing|wait|done|idle> \"text\"" >&2; exit 2;; esac
BODY="$(python3 -c 'import json,sys; print(json.dumps({"state":sys.argv[1],"text":sys.argv[2]}, ensure_ascii=False))' "$STATE" "$TEXT")"
curl -fsS -o /dev/null --max-time 10 -H "Content-Type: application/json" -d "$BODY" "https://ntfy.sh/$TOPIC"
echo "posted: $STATE"
