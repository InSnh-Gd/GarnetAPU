#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pure Bash 3.2 installer/restorer/auditor for GarnetAPU on macOS 26 Tahoe (zero Python/Homebrew).
# - Default --install-efi installs BootKC-only GarnetAPU.kext to ESP (Full SIP 0x00000000 + Sealed SSV
#   + Stock AMFI, zero /Library/Extensions writes, zero kmutil).
# - Preserves Garnet BootKC load order (Lilu -> AMFIAnchor -> GarnetAnchorInjector -> Garnet* -> GarnetAPU).
# - Strictly isolated to /Users/Shared/GarnetAPUTest and EFI/OC/config.plist.garnetapu-pre
#   (never touches GarnetRecover.efi, config.plist.garnet-pre-garnet, or /Library/NullMoth).

set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT_DIR=$(cd "$SCRIPT_DIR/.." && pwd)

MODE=""
ESP_MOUNT=""
BUILD_DIR="$ROOT_DIR/build"
EXTRA_BOOT_ARGS=""
APPLY_GVA_DEFAULTS=0
DRY_RUN=0

STAGE_DIR="/Users/Shared/GarnetAPUTest"
SUPPORT_DIR="/Library/Application Support/GarnetAPU"
WATCHDOG_DST="$SUPPORT_DIR/watchdog.sh"
ESP_UUID_FILE="$SUPPORT_DIR/esp-uuid"
DAEMON_PLIST="/Library/LaunchDaemons/org.garnetapu.watchdog.plist"
PLIST_BUDDY="/usr/libexec/PlistBuddy"
FB_DST="/Library/Extensions/AMDGarnetAPUFramebuffer.kext"

usage() {
    cat <<'EOF'
Usage: tools/install.sh <mode> [options]

Modes (choose one):
  --install-efi         Install BootKC single-kext GarnetAPU.kext to ESP (Full-SIP; Mode 1/2/3)
  --mode1-efi-only      Alias for --install-efi (backward-compatible)
  --apply-gva-defaults  Set verified com.apple.AppleGVA AMD hardware defaults (Full-SIP userspace)
  --verify-full-sip     Read-only security & coexistence audit (full-sip-standalone /
                        full-sip-with-garnet / relaxed-sip-with-nullmoth)
  --restore             Restore EFI/OC/config.plist.garnetapu-pre and remove GarnetAPU artifacts
                        (including cleaning up any historical /L/E/AMDGarnetAPUFramebuffer.kext)

Options:
  --esp <mountpoint>    Mounted ESP root containing EFI/OC/config.plist (required for install/restore)
  --build-dir <dir>     Build output directory containing plugin/GarnetAPU.kext (default: ./build)
  --boot-args <args>    Extra GarnetAPU boot-args to append (e.g. "gapumode=display")
                        Note: macOS 26 Tahoe requires Lilu 1.7.2+ (or -lilubetaall on older builds).
  --apply-gva-defaults  Can also be combined with --install-efi to set AppleGVA defaults after install
  --dry-run             Print actions without modifying ESP, defaults, or LaunchDaemons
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

record_esp_uuid() {
    local esp_path="$1"
    run_cmd mkdir -p "$SUPPORT_DIR"
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] record ESP partition UUID for %s -> %s\n' "$esp_path" "$ESP_UUID_FILE"
        return 0
    fi
    if ! command -v diskutil >/dev/null 2>&1; then
        return 0
    fi
    local uuid=""
    uuid=$(diskutil info "$esp_path" 2>/dev/null | awk -F': *' '/Disk \/ Partition UUID:/ {print $2; exit}' || true)
    if [ -z "$uuid" ]; then
        uuid=$(diskutil info "$esp_path" 2>/dev/null | awk -F': *' '/Volume UUID:/ {print $2; exit}' || true)
    fi
    if [ -n "$uuid" ]; then
        printf '%s\n' "$uuid" > "$ESP_UUID_FILE"
        printf 'OK: locked ESP UUID=%s for watchdog fallback\n' "$uuid"
    fi
}

# Preserve official Lilu + Garnet + NullMoth BootKC load order:
#   Lilu.kext -> AMFIAnchor.kext -> GarnetAnchorInjector.kext -> AMFIPass.kext
#   -> Garnet.kext -> GarnetAccel.kext -> GarnetAPU.kext
plist_ensure_kext_entry() {
    local cfg="$1"
    local bundle_name="$2"
    local exec_rel="$3"
    local idx=0
    local found=-1
    local must_follow_max=-1
    local lilu_found=0

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] PlistBuddy ensure %s after Lilu/AMFIAnchor/Garnet* in %s\n' "$bundle_name" "$cfg"
        return 0
    fi

    while "$PLIST_BUDDY" -c "Print :Kernel:Add:${idx}:BundlePath" "$cfg" >/dev/null 2>&1; do
        local cur=""
        cur=$("$PLIST_BUDDY" -c "Print :Kernel:Add:${idx}:BundlePath" "$cfg")
        case "$cur" in
            Lilu.kext)
                lilu_found=1
                must_follow_max="$idx"
                ;;
            AMFIAnchor.kext|GarnetAnchorInjector.kext|AMFIPass.kext|GarnetPCIBarCompat.kext|Garnet.kext|GarnetAccel.kext|NullMoth*.kext|NMGopFB.kext|NVRM*.kext|NVAccel.kext|NVPrimarySelector.kext|NMDRM.kext|NMSMN.kext|NMXAudio.kext|NVBridge*.kext)
                must_follow_max="$idx"
                ;;
            "$bundle_name")
                found="$idx"
                ;;
        esac
        idx=$((idx + 1))
    done

    if [ "$lilu_found" -eq 0 ]; then
        printf 'WARN: Lilu.kext not found in %s Kernel:Add — GarnetAPU requires Lilu 1.7.2+\n' "$cfg" >&2
    fi

    # If GarnetAPU.kext exists earlier than Lilu/AMFIAnchor/Garnet*, remove and re-append at end.
    if [ "$found" -ge 0 ] && [ "$found" -lt "$must_follow_max" ]; then
        printf 'INFO: relocating %s from Kernel:Add[%d] to end to preserve BootKC load order\n' \
            "$bundle_name" "$found"
        "$PLIST_BUDDY" -c "Delete :Kernel:Add:${found}" "$cfg"
        found=-1
        idx=$((idx - 1))
    fi

    if [ "$found" -ge 0 ]; then
        "$PLIST_BUDDY" -c "Set :Kernel:Add:${found}:Enabled true" "$cfg"
        "$PLIST_BUDDY" -c "Set :Kernel:Add:${found}:ExecutablePath ${exec_rel}" "$cfg"
        "$PLIST_BUDDY" -c "Set :Kernel:Add:${found}:PlistPath Contents/Info.plist" "$cfg"
    else
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx} dict" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:Arch string x86_64" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:BundlePath string ${bundle_name}" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:Comment string GarnetAPU" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:Enabled bool true" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:ExecutablePath string ${exec_rel}" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:MaxKernel string" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:MinKernel string 24.0.0" "$cfg"
        "$PLIST_BUDDY" -c "Add :Kernel:Add:${idx}:PlistPath string Contents/Info.plist" "$cfg"
        found="$idx"
    fi

    local verify_bp=""
    local verify_en=""
    verify_bp=$("$PLIST_BUDDY" -c "Print :Kernel:Add:${found}:BundlePath" "$cfg" 2>/dev/null || true)
    verify_en=$("$PLIST_BUDDY" -c "Print :Kernel:Add:${found}:Enabled" "$cfg" 2>/dev/null || true)
    if [ "$verify_bp" != "$bundle_name" ] || [ "$verify_en" != "true" ]; then
        printf 'FAIL: Kernel:Add verification failed for %s (got BundlePath=%s Enabled=%s)\n' \
            "$bundle_name" "$verify_bp" "$verify_en" >&2
        exit 1
    fi
}

plist_append_boot_args() {
    local cfg="$1"
    local extra="$2"
    [ -n "$extra" ] || return 0

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] PlistBuddy append boot-args "%s" to %s\n' "$extra" "$cfg"
        return 0
    fi

    local guid="7C436110-AB2A-4BBB-A880-FE41995C9F82"
    local parent=":NVRAM:Add:${guid}"
    local key="${parent}:boot-args"
    if ! "$PLIST_BUDDY" -c "Print :NVRAM" "$cfg" >/dev/null 2>&1; then
        "$PLIST_BUDDY" -c "Add :NVRAM dict" "$cfg"
    fi
    if ! "$PLIST_BUDDY" -c "Print :NVRAM:Add" "$cfg" >/dev/null 2>&1; then
        "$PLIST_BUDDY" -c "Add :NVRAM:Add dict" "$cfg"
    fi
    if ! "$PLIST_BUDDY" -c "Print ${parent}" "$cfg" >/dev/null 2>&1; then
        "$PLIST_BUDDY" -c "Add ${parent} dict" "$cfg"
    fi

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

    local del_list=""
    del_list=$("$PLIST_BUDDY" -c "Print :NVRAM:Delete:${guid}" "$cfg" 2>/dev/null || true)
    if ! printf '%s\n' "$del_list" | grep 'boot-args' >/dev/null 2>&1; then
        printf 'WARN: NVRAM:Delete:%s does not list boot-args; persistent NVRAM may shadow config.plist\n' \
            "$guid" >&2
    fi
}

install_watchdog() {
    run_cmd mkdir -p "$SUPPORT_DIR" "$STAGE_DIR"
    run_cmd cp "$SCRIPT_DIR/watchdog.sh" "$WATCHDOG_DST"
    run_cmd chmod 755 "$WATCHDOG_DST"

    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] write %s and arm Full-SIP watchdog\n' "$DAEMON_PLIST"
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

verify_full_sip() {
    local sip_enabled=0
    local ssv_sealed=0
    local secure_boot_ok=0
    local stock_amfi=1
    local has_garnet=0
    local has_amfianchor=0
    local has_nullmoth=0
    local has_nmgopfb=0
    local has_nmxgpu=0
    local has_legacy_le=0
    local has_gapu_loaded=0
    local nm_hybrid_active=0
    local nm_guard_off=0

    local sip_str="unknown"
    local ssv_str="unknown"
    local csr_hex="unknown"
    local sb_policy="unknown"
    local boot_args=""

    if command -v csrutil >/dev/null 2>&1; then
        sip_str=$(csrutil status 2>/dev/null | head -n 1 || true)
        case "$sip_str" in
            *"enabled."*) sip_enabled=1 ;;
        esac
        ssv_str=$(csrutil authenticated-root status 2>/dev/null | head -n 1 || true)
        case "$ssv_str" in
            *"enabled"*) ssv_sealed=1 ;;
        esac
    fi

    if command -v nvram >/dev/null 2>&1; then
        csr_hex=$(nvram 7C436110-AB2A-4BBB-A880-FE41995C9F82:csr-active-config 2>/dev/null | sed 's/^[^[:space:]]*[[:space:]]*//' || true)
        sb_policy=$(nvram 94B73556-2197-4702-82A8-3E1337DAFBEF:AppleSecureBootPolicy 2>/dev/null | sed 's/^[^[:space:]]*[[:space:]]*//' || true)
        boot_args=$(nvram boot-args 2>/dev/null | sed 's/^boot-args[[:space:]]*//' || true)
        case "$sb_policy" in
            *%01*|*%02*) secure_boot_ok=1 ;;
        esac
        case " $boot_args " in
            *" amfi=0x80 "*|*" amfi_get_out_of_my_way"*) stock_amfi=0 ;;
        esac
        case " $boot_args " in
            *" nmhybrid=1 "*|*" nmhybrid=2 "*|*" nmhybrid=3 "*|*" nmhybrid=4 "*)
                case " $boot_args " in
                    *" -nmgopfboff "*) ;;
                    *) nm_hybrid_active=1 ;;
                esac
                ;;
        esac
        case " $boot_args " in
            *" -nvoff "*) nm_guard_off=1 ;;
        esac
        if nvram 7C436110-AB2A-4BBB-A880-FE41995C9F82:nullmoth-remove >/dev/null 2>&1; then
            nm_guard_off=1
        else
            local nm_starts=""
            nm_starts=$(nvram 7C436110-AB2A-4BBB-A880-FE41995C9F82:nullmoth-nv-starts 2>/dev/null | awk '{print $2}' || true)
            case "$nm_starts" in
                %0[2-9a-fA-F]|%[1-9a-fA-F]?) nm_guard_off=1 ;;
            esac
        fi
    fi

    if command -v kmutil >/dev/null 2>&1; then
        local loaded=""
        loaded=$(kmutil showloaded --list-only 2>/dev/null || true)
        printf '%s\n' "$loaded" | grep 'org\.garnetapu\.GarnetAPU' >/dev/null 2>&1 && has_gapu_loaded=1 || true
        printf '%s\n' "$loaded" | grep 'org\.garnet\.driver'        >/dev/null 2>&1 && has_garnet=1      || true
        printf '%s\n' "$loaded" | grep 'AMFIAnchor'                 >/dev/null 2>&1 && has_amfianchor=1  || true
        printf '%s\n' "$loaded" | grep 'com\.nullmoth\.NVRM'        >/dev/null 2>&1 && has_nullmoth=1    || true
        printf '%s\n' "$loaded" | grep 'com\.nullmoth\.NMGopFB'     >/dev/null 2>&1 && has_nmgopfb=1     || true
        printf '%s\n' "$loaded" | grep 'com\.nullmoth\.NMXGPU'      >/dev/null 2>&1 && has_nmxgpu=1      || true
    fi
    if [ -d "/Library/Extensions/NVRM.kext" ] || [ -f "/Library/NullMoth/driver-version" ] || [ -d "/Library/NullMoth/kexts" ]; then
        has_nullmoth=1
    fi
    if [ -d "/Library/Extensions/NMGopFB.kext" ]; then
        has_nmgopfb=1
    fi
    if [ -d "/Library/Extensions/NMXGPU.kext" ]; then
        has_nmxgpu=1
    fi
    if [ -d "$FB_DST" ]; then
        has_legacy_le=1
    fi

    printf '=== GarnetAPU Security & Coexistence Audit ===\n'
    printf '  SIP status         : %s\n' "$sip_str"
    printf '  Authenticated Root : %s\n' "$ssv_str"
    printf '  csr-active-config  : %s\n' "${csr_hex:-<unset/0x00000000>}"
    printf '  SecureBootPolicy   : %s\n' "${sb_policy:-<unset>}"
    printf '  Stock AMFI         : %s\n' "$([ "$stock_amfi" -eq 1 ] && printf yes || printf 'no (amfi override in boot-args)')"
    printf '  GarnetAPU loaded   : %s\n' "$([ "$has_gapu_loaded" -eq 1 ] && printf yes || printf no)"
    printf '  Garnet RDNA 4      : %s (AMFIAnchor=%s)\n' \
        "$([ "$has_garnet" -eq 1 ] && printf present || printf absent)" \
        "$([ "$has_amfianchor" -eq 1 ] && printf yes || printf no)"
    if [ "$has_nullmoth" -eq 1 ] || [ "$has_nmgopfb" -eq 1 ]; then
        printf '  NullMoth RTX       : %s (NMGopFB=%s nmhybrid=%s guard_off=%s)\n' \
            "$([ "$has_nullmoth" -eq 1 ] && printf present || printf absent)" \
            "$([ "$has_nmgopfb" -eq 1 ] && printf present || printf absent)" \
            "$([ "$nm_hybrid_active" -eq 1 ] && printf active || printf off)" \
            "$([ "$nm_guard_off" -eq 1 ] && printf yes || printf no)"
    else
        printf '  NullMoth RTX       : absent\n'
    fi
    printf '  Legacy /L/E FBKext : %s\n' "$([ "$has_legacy_le" -eq 1 ] && printf 'present (breaks Full-SIP)' || printf absent)"

    if [ "$has_nmxgpu" -eq 1 ]; then
        printf 'WARN: com.nullmoth.NMXGPU (/Library/Extensions/NMXGPU.kext) is a competing AMD GPU driver — do not run it alongside GarnetAPU on 610M.\n' >&2
    fi

    if [ "$has_nullmoth" -eq 1 ]; then
        printf 'POSTURE: relaxed-sip-with-nullmoth\n'
        printf 'NOTE: NullMoth v3.2 requires relaxed SIP (0x0A43) + amfi=0x80; GarnetAPU remains BootKC-only.\n'
        if [ "$nm_hybrid_active" -eq 1 ] && [ "$nm_guard_off" -eq 0 ]; then
            printf 'NOTE: nmhybrid=1..4 active without -nmgopfboff — GarnetAPU yields 610M unspoofed to NMGopFB (pass -nmgopfboff to reclaim 610M for GarnetAPU + nvmtl-gpu-policy.txt).\n'
        elif [ "$nm_guard_off" -eq 1 ]; then
            printf 'NOTE: NullMoth disabled/boot-guard tripped — GarnetAPU fails over cleanly to 610M Mode 2/3.\n'
        fi
        if [ "$has_legacy_le" -eq 1 ]; then
            printf 'WARN: legacy %s is present; reinstall with --install-efi to stay pure BootKC.\n' "$FB_DST" >&2
        fi
        return 0
    fi

    if [ "$sip_enabled" -eq 1 ] && [ "$ssv_sealed" -eq 1 ] && [ "$stock_amfi" -eq 1 ] && \
       [ "$has_legacy_le" -eq 0 ]; then
        if [ "$has_garnet" -eq 1 ]; then
            printf 'POSTURE: full-sip-with-garnet\n'
        else
            printf 'POSTURE: full-sip-standalone\n'
        fi
        if [ "$secure_boot_ok" -eq 0 ]; then
            printf 'INFO: AppleSecureBootPolicy is unset/disabled; optional OpenCore SecureBootModel=Default enables %%01/%%02.\n'
        fi
        return 0
    fi

    printf 'POSTURE: attention-needed (not yet Full-SIP compliant)\n' >&2
    [ "$sip_enabled" -eq 0 ]    && printf '  - Enable SIP (csr-active-config=0x00000000)\n' >&2
    [ "$ssv_sealed" -eq 0 ]     && printf '  - Keep Sealed SSV (authenticated-root enabled)\n' >&2
    [ "$stock_amfi" -eq 0 ]     && printf '  - Remove amfi=0x80 / amfi_get_out_of_my_way from boot-args\n' >&2
    [ "$has_legacy_le" -eq 1 ]  && printf '  - Remove legacy %s and use --install-efi\n' "$FB_DST" >&2
    return 1
}

apply_gva_defaults() {
    # Verified Tahoe 26.7.2 (25G332) AppleGVA.framework defaults (Full-SIP userspace).
    local domain="com.apple.AppleGVA"
    local keys="gvaForceAMDAVCDecode gvaForceAMDHEVCDecode gvaForceAMDAVCEncode gvaAMDPerformanceMode"
    local k
    for k in $keys; do
        if [ "$(id -u)" -eq 0 ] && [ -n "${SUDO_USER:-}" ]; then
            run_cmd sudo -u "$SUDO_USER" defaults write "$domain" "$k" -bool true
        else
            run_cmd defaults write "$domain" "$k" -bool true
        fi
    done
    printf 'OK: applied verified %s defaults (%s)\n' "$domain" "$keys"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --install-efi|--mode1-efi-only) MODE="efi" ;;
        --apply-gva-defaults)           APPLY_GVA_DEFAULTS=1 ;;
        --verify-full-sip)              MODE="verify" ;;
        --restore)                      MODE="restore" ;;
        --esp)                          shift; ESP_MOUNT="${1:-}" ;;
        --build-dir)                    shift; BUILD_DIR="${1:-}" ;;
        --boot-args)                    shift; EXTRA_BOOT_ARGS="${1:-}" ;;
        --dry-run)                      DRY_RUN=1 ;;
        -h|--help)                      usage; exit 0 ;;
        *)                              printf 'Unknown option: %s\n' "$1" >&2; usage; exit 2 ;;
    esac
    shift
done

if [ -z "$MODE" ]; then
    if [ "$APPLY_GVA_DEFAULTS" -eq 1 ]; then
        apply_gva_defaults
        exit 0
    fi
    usage >&2
    exit 2
fi

if [ "$MODE" = "verify" ]; then
    verify_full_sip
    exit $?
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
    # Only remove GarnetAPU artifacts — never touch Lilu, AMFIAnchor, Garnet*, GarnetRecover.efi,
    # config.plist.garnet-pre-garnet, or /Library/NullMoth.
    run_cmd rm -rf "$ESP_KEXT_DST"
    if [ -f "$DAEMON_PLIST" ] || [ "$DRY_RUN" -eq 1 ]; then
        run_cmd launchctl bootout system "$DAEMON_PLIST" 2>/dev/null || true
        run_cmd rm -f "$DAEMON_PLIST"
    fi
    if [ -x "$WATCHDOG_DST" ]; then
        run_cmd bash "$WATCHDOG_DST" --disarm || true
    fi
    run_cmd rm -rf "$SUPPORT_DIR"
    # Clean up any historical retired /L/E/AMDGarnetAPUFramebuffer.kext if still present.
    if [ -d "$FB_DST" ] || [ "$DRY_RUN" -eq 1 ]; then
        run_cmd rm -rf "$FB_DST"
        if command -v kmutil >/dev/null 2>&1 || [ "$DRY_RUN" -eq 1 ]; then
            run_cmd kmutil install --update-all --check-rebuild
        fi
    fi
    printf 'OK: GarnetAPU restored cleanly (Garnet/NullMoth assets preserved untouched)\n'
    exit 0
fi

PLUGIN_SRC="$BUILD_DIR/plugin/GarnetAPU.kext"
if [ ! -d "$PLUGIN_SRC" ] && [ -d "$ROOT_DIR/GarnetAPU.kext" ]; then
    PLUGIN_SRC="$ROOT_DIR/GarnetAPU.kext"
fi

verify_kext_bundle "$PLUGIN_SRC" "GarnetAPU"

if [ "$DRY_RUN" -eq 0 ] && [ ! -f "$CFG_PLIST" ]; then
    printf 'FAIL: OpenCore config.plist not found at %s\n' "$CFG_PLIST" >&2
    exit 1
fi

# Create isolated GarnetAPU backup once (never clobbers earlier pre-GarnetAPU or Garnet snapshots).
if [ ! -f "$BACKUP_PLIST" ] || [ "$DRY_RUN" -eq 1 ]; then
    run_cmd cp "$CFG_PLIST" "$BACKUP_PLIST"
fi

run_cmd mkdir -p "$OC_DIR/Kexts"
run_cmd rm -rf "$ESP_KEXT_DST"
run_cmd cp -R "$PLUGIN_SRC" "$ESP_KEXT_DST"

plist_ensure_kext_entry "$CFG_PLIST" "GarnetAPU.kext" "Contents/MacOS/GarnetAPU"
plist_append_boot_args "$CFG_PLIST" "$EXTRA_BOOT_ARGS"
record_esp_uuid "${ESP_MOUNT:-/Volumes/EFI}"

install_watchdog
if [ "$APPLY_GVA_DEFAULTS" -eq 1 ]; then
    apply_gva_defaults
fi
printf 'OK: GarnetAPU install (%s, BootKC single-kext) completed cleanly\n' "$MODE"
