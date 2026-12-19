#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Offline integrity check for the standalone GitLab proj63 RC14 repository.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)

echo "[1/3] Checking 29 final RC14 kernel files in src/ ..."
(cd "$repo/src" && sha256sum --quiet -c "$repo/patches/effective.sha256")

echo "[2/3] Checking 16 ordered RC1-RC14 stage patches in os-lock/ ..."
(cd "$repo" && sha256sum --quiet -c "$repo/patches/series.sha256")

echo "[3/3] Checking standalone patch and baseline config presence ..."
test -s "$repo/patches/00-core-base-5.10.274.patch"
test -s "$repo/patches/rc14-5.10.274.patch"
test -s "$repo/configs/rc14.config"
test -s "$repo/configs/rc14-fault.config"
test -s "$repo/configs/OS_LOCK_BASELINE.config"
test -s "$repo/results/rc13-rounds.csv"

echo "OK: proj63 RC14 standalone repository verified (29 kernel files + 16 stage patches + combined patch + configs + results)."
