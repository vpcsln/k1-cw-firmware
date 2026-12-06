#!/usr/bin/env bash
# Verify that all protected boot, internal-flash, and multiboot files remain
# byte-for-byte identical to upstream F4HWN main so rollback to Main (slot 0)
# is never compromised.
set -euo pipefail
cd "$(dirname "$0")/.."

if sha256sum -c --quiet tools/protected.sha256; then
  echo "check-protected: OK (all protected files match upstream/main)"
else
  echo "check-protected: FAIL — protected boot/flash/multiboot files modified!" >&2
  exit 1
fi
