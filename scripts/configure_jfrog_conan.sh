#!/usr/bin/env bash
# Configure the shared PlotJuggler Artifactory repository behind ConanCenter.
#
# ConanCenter is asked first for every recipe and binary, because Artifactory bills each stored and
# downloaded byte: it serves only what ConanCenter lacks (plotjuggler_sdk, pj_scripting_core, and
# the binaries CI built from source and upload_conan_artifacts.sh published).
#
# The repository allows anonymous READ: without credentials (PRs, fork PRs, local use) the remote is
# added anonymously; with JFROG_USER / JFROG_TOKEN (push / tag jobs) the script also logs in so
# upload_conan_artifacts.sh can publish. Keep credentials scoped to the calling workflow step.
#
# The remote is a build accelerator, not a correctness requirement: a binary it lacks is built
# from the ConanCenter recipe, and ensure_core.sh falls back to building the SDK from its pinned
# tag. An unreachable Artifactory therefore degrades to slower builds instead of failing the job;
# problems surface as ::warning:: in the run summary.
set -euo pipefail

"$(dirname "${BASH_SOURCE[0]}")/export_recipes.sh"

REMOTE_NAME="plotjuggler-conan"
REMOTE_URL="https://plotjuggler.jfrog.io/artifactory/api/conan/plotjuggler-conan"

# Never leave a half-configured remote behind: every later `conan install` would query a server
# that cannot serve it.
drop_remote() {
  conan remote remove "${REMOTE_NAME}" >/dev/null 2>&1 || true
}

# Remove before adding: `remote add --force` keeps the position of a remote that already exists,
# and one registered at index 0 would stay ahead of ConanCenter.
drop_remote
if ! conan remote add "${REMOTE_NAME}" "${REMOTE_URL}"; then
  echo "::warning::could not add ${REMOTE_NAME}; resolving from ConanCenter instead"
  drop_remote
  exit 0
fi

if [[ -z "${JFROG_USER:-}" || -z "${JFROG_TOKEN:-}" ]]; then
  echo "::notice::JFROG_USER / JFROG_TOKEN are unset; using ${REMOTE_NAME} anonymously (read-only)"
elif ! conan remote login "${REMOTE_NAME}" "${JFROG_USER}" -p "${JFROG_TOKEN}"; then
  # Anonymous read still works; only the upload step (which checks for a logged-in user) is skipped.
  echo "::warning::login to ${REMOTE_NAME} failed (invalid credentials, or Artifactory unavailable); continuing anonymously (read-only)"
  conan remote logout "${REMOTE_NAME}" >/dev/null 2>&1 || true
fi

first_remote="$(conan remote list 2>/dev/null | sed -n '1s/:.*//p' || true)"
if [[ "${first_remote}" == "${REMOTE_NAME}" ]]; then
  echo "::warning::${REMOTE_NAME} is the first remote (no ConanCenter ahead of it); every package it holds is downloaded from Artifactory"
fi

conan remote list
