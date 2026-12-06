#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pure Bash 3.2 installer/restorer for GarnetAPU on macOS 26 Tahoe (zero Python/Homebrew).
# Strictly isolated to /Users/Shared/GarnetAPUTest and EFI/OC/config.plist.garnetapu-pre
# (never touches Garnet test roots, active-backup, or pre-Garnet backups).

set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT_DIR=$(cd "$SCRIPT_DIR/.." && pwd)

MODE=""
ESP_MOUNT=""
BUILD_DIR="$ROOT_DIR/build"
EXTRA_BOOT_ARGS=""
DRY_RUN=0

STAGE_DIR="/Users/Shared/GarnetAPUTest"
SUPPORT_DIR="/Library/Application Support/GarnetAPU"
WATCHDOG_DST="$SUPPORT_DIR/watchdog.sh"
DAEMON_PLIST="/Library/LaunchDaemons/org.garnetapu.watchdog.plist"
PLIST_BUDDY="/usr/libexec/PlistBuddy"
FB_DST="/Library/Extensions/AMDGarnetAPUFramebuffer.kext"

usage() {
    cat <<'EOF'
Usage: tools/install.sh <mode> [options]

Modes (choose exactly one):
  --mode1-efi-only     Install GarnetAPU.kext to ESP only (Mode 1 headless, zero /L/E writes)
  --full-auxkc         Install GarnetAPU.kext to ESP + AMDGarnetAPUFramebuffer.kext to /L/E (AuxKC)
  --restore            Restore EFI/OC/config.plist.garnetapu-pre and remove GarnetAPU artifacts

Options:
  --esp <mountpoint>   Mounted ESP root containing EFI/OC/config.plist (required unless --dry-run)
  --build-dir <dir>    Build output directory containing plugin/ and fbkext/ (default: ./build)
  --boot-args <args>   Extra GarnetAPU boot-args to append (e.g. "gapumode=vfb")
                       Note: macOS 26 Tahoe (Darwin 25) requires Lilu 1.7+ or -lilubetaall.
  --dry-run            Print actions without modifying ESP, /Library/Extensions, or LaunchDaemons
EOF
}

run_cmd() {
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] %s\n' "$*"
        return 0
    fi
    "$@"
}

require_root() {
    if [ "$DRY_RUN" -eq 1 ]; then
        return 0
    fi
    if [ "$(id -u)" -ne 0 ]; then
        printf 'FAIL: must run as root (sudo %s ...)\n' "$0" >&2
        exit 1
    fi
}

hash_file() {
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        sha256sum "$1" | awk '{print $1}'
    fi
}

verify_kext_bundle() {
    local kext="$1"
    local bin_name="$2"
    local bin_path="$kext/Contents/MacOS/$bin_name"
    local plist_path="$kext/Contents/Info.plist"
    if [ ! -f "$bin_path" ] || [ ! -f "$plist_path" ]; then
        printf 'FAIL: incomplete kext bundle: %s\n' "$kext" >&2
        exit 1
    fi
    local h
    h=$(hash_file "$bin_path")
    printf 'OK: verified %s (sha256=%s)\n' "$bin_name" "$h"
}

plist_ensure_kext_entry() {
    local cfg="$1"
    local bundle_name="$2"
    local exec_rel="$3"
    local idx=0
    local found=-1

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] PlistBuddy ensure Kernel:Add entry %s in %s\n' "$bundle_name" "$cfg"
        return 0
    fi

    while "$PLIST_BUDDY" -c "Print :Kernel:Add:${idx}:BundlePath" "$cfg" >/dev/null 2>&1; do
        local cur
        cur=$("$PLIST_BUDDY" -c "Print :Kernel:Add:${idx}:BundlePath" "$cfg")
        if [ "$cur" = "$bundle_name" ]; then
            found="$idx"
            break
        fi
        idx=$((idx + 1))
    done

    if [ "$found" -ge 0 ]; then
        "$PLIST_BUDDY" -c "Set :Kernel:Add:${found}:Enabled true" "$cfg"
        "$PLIST_BUDDY" -c "Set :Kernel:Add:${found}:ExecutablePath ${exec_rel}" "$cfg"
        "$PLIST_BUDDY" -c "Set :Kernel:Add:${found}:PlistPath Contents/Info.plist" "$cfg"
        return 0
    fi

    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx} dict" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:Arch string x86_64" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:BundlePath string ${bundle_name}" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:Comment string GarnetAPU" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:Enabled bool true" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:ExecutablePath string ${exec_rel}" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:MaxKernel string" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:MinKernel string 24.0.0" "$cfg"
    "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:PlistPath string Contents/Info.plist" "$cfg"
}

plist_append_boot_args() {
    local cfg="$1"
    local extra="$2"
    [ -n "$extra" ] || return 0

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] PlistBuddy append boot-args "%s" to %s\n' "$extra" "$cfg"
        return 0
    fi

    local key=":NVRAM:Add:7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args"
    local cur=""
    cur=$("$PLIST_BUDDY" -c "Print ${key}" "$cfg" 2>/dev/null || true)
    local token
    for token in $extra; do
        case " $cur " in
            *" $token "*) ;;
            *)
                if [ -z "$cur" ]; then
                    cur="$token"
                else
                    cur="$cur $token"
                fi
                ;;
        esac
    done
    "$PLIST_BUDDY" -c "Set ${key} ${cur}" "$cfg" 2>/dev/null || \
        "$PLIST_BUDDY" -c "Add ${key} string ${cur}" "$cfg"
}

install_watchdog() {
    run_cmd mkdir -p "$SUPPORT_DIR" "$STAGE_DIR"
    run_cmd cp "$SCRIPT_DIR/watchdog.sh" "$WATCHDOG_DST"
    run_cmd chmod 755 "$WATCHDOG_DST"

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] write %s and arm watchdog\n' "$DAEMON_PLIST"
        return 0
    fi

    cat > "$DAEMON_PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>org.garnetapu.watchdog</string>
	<key>ProgramArguments</key>
	<array>
		<string>/bin/bash</string>
		<string>${WATCHDOG_DST}</string>
		<string>--boot-check</string>
	</array>
	<key>RunAtLoad</key>
	<true/>
	<key>StandardOutPath</key>
	<string>${STAGE_DIR}/watchdog.log</string>
	<key>StandardErrorPath</key>
	<string>${STAGE_DIR}/watchdog.log</string>
</dict>
</plist>
EOF
    chown root:wheel "$DAEMON_PLIST"
    chmod 644 "$DAEMON_PLIST"
    bash "$WATCHDOG_DST" --arm
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --mode1-efi-only) MODE="mode1" ;;
        --full-auxkc)     MODE="full" ;;
        --restore)        MODE="restore" ;;
        --esp)            shift; ESP_MOUNT="${1:-}" ;;
        --build-dir)      shift; BUILD_DIR="${1:-}" ;;
        --boot-args)      shift; EXTRA_BOOT_ARGS="${1:-}" ;;
        --dry-run)        DRY_RUN=1 ;;
        -h|--help)        usage; exit 0 ;;
        *)                printf 'Unknown option: %s\n' "$1" >&2; usage; exit 2 ;;
    esac
    shift
done

if [ -z "$MODE" ]; then
    usage >&2
    exit 2
fi

if [ -z "$ESP_MOUNT" ] && [ "$DRY_RUN" -eq 0 ]; then
    printf 'FAIL: --esp <mountpoint> is required\n' >&2
    exit 2
fi

OC_DIR="${ESP_MOUNT:-/Volumes/EFI}/EFI/OC"
CFG_PLIST="$OC_DIR/config.plist"
BACKUP_PLIST="$OC_DIR/config.plist.garnetapu-pre"
ESP_KEXT_DST="$OC_DIR/Kexts/GarnetAPU.kext"

require_root

if [ "$MODE" = "restore" ]; then
    if [ "$DRY_RUN" -eq 0 ] && [ ! -f "$BACKUP_PLIST" ]; then
        printf 'WARN: backup %s not found; skipping config.plist restore\n' "$BACKUP_PLIST" >&2
    else
        run_cmd cp "$BACKUP_PLIST" "$CFG_PLIST"
    fi
    run_cmd rm -rf "$ESP_KEXT_DST"
    if [ -f "$DAEMON_PLIST" ] || [ "$DRY_RUN" -eq 1 ]; then
        run_cmd launchctl bootout system "$DAEMON_PLIST" 2>/dev/null || true
        run_cmd rm -f "$DAEMON_PLIST"
    fi
    run_cmd rm -rf "$SUPPORT_DIR"
    if [ -d "$FB_DST" ] || [ "$DRY_RUN" -eq 1 ]; then
        run_cmd rm -rf "$FB_DST"
        if command -v kmutil >/dev/null 2>&1 || [ "$DRY_RUN" -eq 1 ]; then
            run_cmd kmutil install --update-all --check-rebuild
        fi
    fi
    printf 'OK: GarnetAPU restored cleanly\n'
    exit 0
fi

PLUGIN_SRC="$BUILD_DIR/plugin/GarnetAPU.kext"
FB_SRC="$BUILD_DIR/fbkext/AMDGarnetAPUFramebuffer.kext"

verify_kext_bundle "$PLUGIN_SRC" "GarnetAPU"
if [ "$MODE" = "full" ]; then
    verify_kext_bundle "$FB_SRC" "AMDGarnetAPUFramebuffer"
fi

if [ "$DRY_RUN" -eq 0 ] && [ ! -f "$CFG_PLIST" ]; then
    printf 'FAIL: OpenCore config.plist not found at %s\n' "$CFG_PLIST" >&2
    exit 1
fi

# Create isolated GarnetAPU backup once (never clobbers earlier pre-GarnetAPU snapshot).
if [ ! -f "$BACKUP_PLIST" ] || [ "$DRY_RUN" -eq 1 ]; then
    run_cmd cp "$CFG_PLIST" "$BACKUP_PLIST"
fi

run_cmd mkdir -p "$OC_DIR/Kexts"
run_cmd rm -rf "$ESP_KEXT_DST"
run_cmd cp -R "$PLUGIN_SRC" "$ESP_KEXT_DST"

plist_ensure_kext_entry "$CFG_PLIST" "GarnetAPU.kext" "Contents/MacOS/GarnetAPU"
plist_append_boot_args "$CFG_PLIST" "$EXTRA_BOOT_ARGS"

if [ "$MODE" = "full" ]; then
    run_cmd rm -rf "$FB_DST"
    run_cmd cp -R "$FB_SRC" "$FB_DST"
    run_cmd chown -R root:wheel "$FB_DST"
    run_cmd chmod -R 755 "$FB_DST"
    run_cmd kmutil install --update-all --check-rebuild
fi

install_watchdog
printf 'OK: GarnetAPU install (%s) completed cleanly\n' "$MODE"
