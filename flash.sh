#!/usr/bin/env bash
# Fool-proof flasher for both chips of the knob. Usage: ./flash.sh [identify|build <dir>|image <s3|esp32> <file>|backup <chip>] [--dry-run]
set -euo pipefail
cd "$(dirname "$0")/flasher"
if ! command -v node >/dev/null 2>&1; then
  echo "Node.js 18 or newer is required: https://nodejs.org" >&2; exit 1
fi
if [ ! -d node_modules ]; then
  npm install --no-audit --no-fund || echo "(npm install failed: continuing with the plain text UI)"
fi
exec node bin/knob-flash.mjs "$@"
