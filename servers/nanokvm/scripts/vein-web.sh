#!/bin/bash
# Build only the assets embedded by the Vein server. Keep stock web/dist separate.
set -euo pipefail
cd "$(dirname "$0")/../web"
pnpm install --frozen-lockfile
pnpm exec tsc
# The embedded UI must always use its own origin, even on a dev workstation.
VITE_VEIN=1 VITE_SERVER_IP= VITE_SERVER_PORT= VITE_WITH_CREDENTIALS=true \
    pnpm exec vite build --outDir ../server/router/veinweb --emptyOutDir
