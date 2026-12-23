#!/usr/bin/env bash
set -euo pipefail

cd -- "${1:?pass the package artifact directory}"
find . -maxdepth 1 -type f ! -name SHA256SUMS -print0 |
  LC_ALL=C sort -z |
  xargs -0 -r sha256sum > SHA256SUMS
sha256sum --strict -c SHA256SUMS
