#!/usr/bin/env bash
# Export the vendored recipes (recipes/<name>/, one per dependency ConanCenter does not publish at
# the pinned version) into the local Conan cache, every version listed in their conandata.yml.
# Offline and idempotent, so builds resolve them without any remote; the JFrog remote only caches
# their binaries. build.sh and configure_jfrog_conan.sh (every CI job that installs) run it.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
for recipe in "${ROOT}"/recipes/*/; do
  for version in $(sed -n 's/^  \([^ :][^:]*\):$/\1/p' "${recipe}conandata.yml"); do
    conan export "${recipe}" --version "${version}" >/dev/null
  done
done
