#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Public repository hygiene guard: blocks private IPs, local home paths, machine UUIDs,
# and proprietary firmware / Apple binary artifacts from tracked files.

set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT_DIR=$(cd "$SCRIPT_DIR/.." && pwd)
cd "$ROOT_DIR"

FAIL=0

# 1. Forbid tracked binary blobs or local dumps.
bad_files=$(git ls-files | grep -E '\.(bin|kc|rom|dylib|kext)$|^local/|^build/|^third_party/(Lilu|MacKernelSDK|LICENSE\.amdgpu)' || true)
if [ -n "$bad_files" ]; then
    printf 'HYGIENE FAIL: forbidden binary or untracked-only path tracked in git:\n%s\n' "$bad_files" >&2
    FAIL=1
fi

# 2. Scan tracked text files for private LAN IPs, local usernames/paths, and known bench UUIDs.
# Exclude this script itself so its regex literals do not self-match.
tracked=$(git ls-files | grep -v '^tools/check-hygiene\.sh$' || true)
if [ -n "$tracked" ]; then
    # shellcheck disable=SC2086
    hits=$(grep -nE '(/home/[a-zA-Z0-9._-]+|172\.29\.[0-9]+\.[0-9]+|192\.168\.[0-9]+\.[0-9]+|insnh-gd|923525B7-F558-461A-86BE-2D7A50B79269|04CC-1253|build-offline/)' $tracked || true)
    if [ -n "$hits" ]; then
        printf 'HYGIENE FAIL: private path, IP, username, or bench UUID found in tracked files:\n%s\n' "$hits" >&2
        FAIL=1
    fi
fi

if [ "$FAIL" -ne 0 ]; then
    exit 1
fi

printf 'OK: repository hygiene check passed (%s tracked files)\n' "$(git ls-files | wc -l | tr -d '[:space:]')"
