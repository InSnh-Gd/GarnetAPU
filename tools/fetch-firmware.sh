#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Dual-mode AMD RDNA 2 APU firmware fetcher & SHA-256 verifier (Bash 3.2 compatible).
# Reads deps/firmware.lock.json as the single source of truth; fails closed on any mismatch.
#
# Usage:
#   tools/fetch-firmware.sh --fetch [--profiles "gc_10_3_6 gc_10_3_7"] [--out build/fw]
#   tools/fetch-firmware.sh <local-fw-dir> [--profiles "gc_10_3_6 gc_10_3_7"] [--out build/fw]

set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT_DIR=$(cd "$SCRIPT_DIR/.." && pwd)
LOCK_FILE="$ROOT_DIR/deps/firmware.lock.json"
OUT_DIR="$ROOT_DIR/build/fw"
PROFILES="gc_10_3_6 gc_10_3_7"
MODE=""
LOCAL_DIR=""

usage() {
    cat >&2 <<EOF
Usage:
  $0 --fetch [--profiles "gc_10_3_6 gc_10_3_7"] [--out <dir>]
  $0 <local-firmware-dir> [--profiles "gc_10_3_6 gc_10_3_7"] [--out <dir>]
EOF
    exit 2
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --fetch)
            MODE="fetch"
            shift
            ;;
        --profiles)
            [ "$#" -ge 2 ] || usage
            PROFILES="$2"
            shift 2
            ;;
        --out)
            [ "$#" -ge 2 ] || usage
            OUT_DIR="$2"
            shift 2
            ;;
        -h|--help)
            usage
            ;;
        -*)
            printf 'fetch-firmware.sh: unknown option: %s\n' "$1" >&2
            usage
            ;;
        *)
            [ -z "$MODE" ] || usage
            MODE="local"
            LOCAL_DIR="$1"
            shift
            ;;
    esac
done

[ -n "$MODE" ] || usage
[ -f "$LOCK_FILE" ] || { printf 'fetch-firmware.sh: missing %s\n' "$LOCK_FILE" >&2; exit 1; }

compute_sha256() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        printf 'fetch-firmware.sh: neither sha256sum nor shasum found\n' >&2
        exit 1
    fi
}

json_top_str() {
    local key=$1
    awk -v k="\"$key\"" '
        index($0, k) {
            sub(/^[^:]*:[[:space:]]*"/, "")
            sub(/".*$/, "")
            print
            exit
        }
    ' "$LOCK_FILE"
}

UPSTREAM_REPO=$(json_top_str "upstream_repo")
COMMIT=$(json_top_str "commit")
LICENSE_PATH=$(json_top_str "license_file")
LICENSE_SHA=$(json_top_str "license_sha256")

if [ -z "$UPSTREAM_REPO" ] || [ -z "$COMMIT" ] || [ -z "$LICENSE_PATH" ] || [ -z "$LICENSE_SHA" ]; then
    printf 'fetch-firmware.sh: invalid metadata in %s\n' "$LOCK_FILE" >&2
    exit 1
fi

verify_file() {
    local file=$1
    local expected_sha=$2
    local expected_size=$3
    local actual_sha actual_size

    actual_size=$(wc -c < "$file" | tr -d '[:space:]')
    actual_sha=$(compute_sha256 "$file")

    if [ -n "$expected_size" ] && [ "$actual_size" != "$expected_size" ]; then
        printf 'FAIL size mismatch for %s: got %s, expected %s\n' "$file" "$actual_size" "$expected_size" >&2
        rm -f "$file"
        exit 1
    fi
    if [ "$actual_sha" != "$expected_sha" ]; then
        printf 'FAIL sha256 mismatch for %s:\n  got:      %s\n  expected: %s\n' "$file" "$actual_sha" "$expected_sha" >&2
        rm -f "$file"
        exit 1
    fi
}

fetch_upstream_file() {
    local rel=$1
    local dest=$2
    local url="${UPSTREAM_REPO}/plain/${rel}?id=${COMMIT}"
    local tmp="${dest}.tmp.$$"
    mkdir -p "$(dirname "$dest")"
    if ! curl -fsSL "$url" -o "$tmp"; then
        rm -f "$tmp"
        printf 'FAIL downloading %s\n' "$url" >&2
        exit 1
    fi
    mv -f "$tmp" "$dest"
}

stage_local_blob() {
    local rel=$1
    local dest=$2
    local base
    base=$(basename "$rel")
    local cand_raw=""
    local cand_zst=""
    local tmp="${dest}.tmp.$$"

    mkdir -p "$(dirname "$dest")"
    if [ -e "$LOCAL_DIR/$rel" ]; then
        cand_raw="$LOCAL_DIR/$rel"
    elif [ -e "$LOCAL_DIR/$base" ]; then
        cand_raw="$LOCAL_DIR/$base"
    elif [ -e "$LOCAL_DIR/${rel}.zst" ]; then
        cand_zst="$LOCAL_DIR/${rel}.zst"
    elif [ -e "$LOCAL_DIR/${base}.zst" ]; then
        cand_zst="$LOCAL_DIR/${base}.zst"
    fi

    if [ -n "$cand_raw" ]; then
        cp -L "$cand_raw" "$tmp"
    elif [ -n "$cand_zst" ]; then
        command -v zstd >/dev/null 2>&1 || { printf 'FAIL zstd required for %s\n' "$cand_zst" >&2; exit 1; }
        # Redirect stdin so zstd follows symlinks (e.g. gc_10_3_6_mec2.bin.zst -> gc_10_3_6_mec.bin.zst).
        zstd -dc < "$cand_zst" > "$tmp"
    else
        printf 'FAIL missing local firmware %s under %s\n' "$rel" "$LOCAL_DIR" >&2
        exit 1
    fi
    mv -f "$tmp" "$dest"
}

mkdir -p "$OUT_DIR/amdgpu"

# Stage & verify AMD redistribution license.
LIC_DEST="$OUT_DIR/LICENSE.amdgpu"
THIRD_PARTY_LIC="$ROOT_DIR/third_party/LICENSE.amdgpu"
if [ "$MODE" = "fetch" ]; then
    fetch_upstream_file "$LICENSE_PATH" "$LIC_DEST"
    verify_file "$LIC_DEST" "$LICENSE_SHA" ""
    cp "$LIC_DEST" "$THIRD_PARTY_LIC"
    printf 'OK   LICENSE.amdgpu (verified)\n'
else
    if [ -f "$LOCAL_DIR/$LICENSE_PATH" ]; then
        cp "$LOCAL_DIR/$LICENSE_PATH" "$LIC_DEST"
        verify_file "$LIC_DEST" "$LICENSE_SHA" ""
        cp "$LIC_DEST" "$THIRD_PARTY_LIC"
        printf 'OK   LICENSE.amdgpu (local verified)\n'
    elif [ -f "$LOCAL_DIR/LICENSE.amdgpu" ]; then
        cp "$LOCAL_DIR/LICENSE.amdgpu" "$LIC_DEST"
        verify_file "$LIC_DEST" "$LICENSE_SHA" ""
        cp "$LIC_DEST" "$THIRD_PARTY_LIC"
        printf 'OK   LICENSE.amdgpu (local verified)\n'
    elif [ -f "$LIC_DEST" ]; then
        verify_file "$LIC_DEST" "$LICENSE_SHA" ""
        cp "$LIC_DEST" "$THIRD_PARTY_LIC"
        printf 'OK   LICENSE.amdgpu (cached verified)\n'
    else
        printf 'WARN LICENSE.amdgpu not found in %s (run --fetch before packaging a release kext)\n' "$LOCAL_DIR" >&2
    fi
fi

# Extract entries for requested profiles from deps/firmware.lock.json.
for profile in $PROFILES; do
    entries=$(awk -v target="\"$profile\"" '
        $0 ~ target "[[:space:]]*:[[:space:]]*\\{" { in_prof = 1; next }
        in_prof && /"files"[[:space:]]*:[[:space:]]*\[/ { in_files = 1; next }
        in_files && /\]/ { in_files = 0; in_prof = 0; next }
        in_files && /"path"/ {
            line = $0
            p = line; sub(/^.*"path"[[:space:]]*:[[:space:]]*"/, "", p); sub(/".*$/, "", p)
            r = line; sub(/^.*"role"[[:space:]]*:[[:space:]]*"/, "", r); sub(/".*$/, "", r)
            s = line; sub(/^.*"size"[[:space:]]*:[[:space:]]*/, "", s); sub(/[^0-9].*$/, "", s)
            h = line; sub(/^.*"sha256"[[:space:]]*:[[:space:]]*"/, "", h); sub(/".*$/, "", h)
            print p, r, s, h
        }
    ' "$LOCK_FILE")

    if [ -z "$entries" ]; then
        printf 'fetch-firmware.sh: unknown or empty profile "%s" in %s\n' "$profile" "$LOCK_FILE" >&2
        exit 2
    fi

    while read -r rel role size sha; do
        [ -n "$rel" ] || continue
        dest="$OUT_DIR/$rel"
        if [ -f "$dest" ] && [ "$(compute_sha256 "$dest")" = "$sha" ]; then
            printf 'CACHED %s (%s bytes, %s)\n' "$rel" "$size" "$role"
            continue
        fi
        if [ "$MODE" = "fetch" ]; then
            fetch_upstream_file "$rel" "$dest"
        else
            stage_local_blob "$rel" "$dest"
        fi
        verify_file "$dest" "$sha" "$size"
        printf 'OK     %s (%s bytes, %s)\n' "$rel" "$size" "$role"
    done <<EOF
$entries
EOF
done

printf 'DONE: firmware verified for profiles [%s] (commit %.12s)\n' "$PROFILES" "$COMMIT"
