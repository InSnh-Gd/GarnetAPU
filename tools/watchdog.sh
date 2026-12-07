#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pure Bash 3.2 60-second zero-wear boot-survival watchdog for GarnetAPU (D22).
# - Uses dedicated non-system vendor GUID NVRAM variable (works under Full SIP 0x00000000).
# - Zero SPI flash writes on healthy steady-state boots (storedCount == 0).
# - Falls back to locked ESP UUID config.plist disable on emulated/read-only NVRAM boards.
# - Never modifies Garnet or NullMoth NVRAM keys, boot-args, or backups.

set -euo pipefail

SUPPORT_DIR="/Library/Application Support/GarnetAPU"
PENDING_FILE="$SUPPORT_DIR/boot-pending"
DISARMED_FILE="$SUPPORT_DIR/disarmed"
ESP_UUID_FILE="$SUPPORT_DIR/esp-uuid"
PLIST_BUDDY="/usr/libexec/PlistBuddy"

NVRAM_GUID="47415055-6172-4E65-8061-707557646F67"
NVRAM_KEY="${NVRAM_GUID}:GarnetAPUBootWatchdog"
PARK_THRESHOLD=2

TIMEOUT_SEC=60
POLL_SEC=5
DRY_RUN=0

usage() {
    cat <<'EOF'
Usage: tools/watchdog.sh <--arm|--disarm|--status|--boot-check> [--dry-run] [--timeout <sec>]
EOF
}

run_cmd() {
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] %s\n' "$*"
        return 0
    fi
    "$@"
}

read_nvram_count() {
    if ! command -v nvram >/dev/null 2>&1; then
        printf '0\n'
        return 0
    fi
    local raw=""
    raw=$(nvram "$NVRAM_KEY" 2>/dev/null | sed 's/^[^[:space:]]*[[:space:]]*//' | tr -d '\r\n' || true)
    case "$raw" in
        [0-9]|[0-9][0-9]) printf '%s\n' "$raw" ;;
        *)                printf '0\n' ;;
    esac
}

nvram_key_exists() {
    if ! command -v nvram >/dev/null 2>&1; then
        return 1
    fi
    nvram "$NVRAM_KEY" >/dev/null 2>&1
}

write_nvram_count() {
    local target="$1"
    if ! command -v nvram >/dev/null 2>&1; then
        return 1
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] nvram %s=%s\n' "$NVRAM_KEY" "$target"
        return 0
    fi
    if ! nvram "${NVRAM_KEY}=${target}" 2>/dev/null; then
        return 1
    fi
    local verify=""
    verify=$(read_nvram_count)
    [ "$verify" = "$target" ]
}

nvram_set_pending() {
    write_nvram_count "1" || true
    run_cmd mkdir -p "$SUPPORT_DIR"
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] echo 1 > %s\n' "$PENDING_FILE"
    else
        printf '1\n' > "$PENDING_FILE"
        rm -f "$DISARMED_FILE"
    fi
}

nvram_clear_pending() {
    # Zero-wear: only invoke nvram -d when the variable is actually present.
    if nvram_key_exists; then
        if command -v nvram >/dev/null 2>&1; then
            run_cmd nvram -d "$NVRAM_KEY" 2>/dev/null || \
                run_cmd nvram "${NVRAM_KEY}=0" 2>/dev/null || true
        fi
    fi
    run_cmd rm -f "$PENDING_FILE" "$DISARMED_FILE"
}

is_pending() {
    if [ -f "$PENDING_FILE" ]; then
        return 0
    fi
    local cnt
    cnt=$(read_nvram_count)
    [ "$cnt" -eq 1 ]
}

detect_coexistence_stack() {
    local has_garnet=0
    local has_nullmoth=0
    if command -v kmutil >/dev/null 2>&1; then
        local loaded=""
        loaded=$(kmutil showloaded --list-only 2>/dev/null || true)
        if printf '%s\n' "$loaded" | grep 'org\.garnet\.driver' >/dev/null 2>&1; then
            has_garnet=1
        fi
        if printf '%s\n' "$loaded" | grep 'com\.nullmoth\.NVRM' >/dev/null 2>&1; then
            has_nullmoth=1
        fi
    fi
    if [ -d "/Library/Extensions/NVRM.kext" ] || [ -f "/Library/NullMoth/driver-version" ] || [ -d "/Library/NullMoth/kexts" ]; then
        has_nullmoth=1
    fi
    if [ "$has_garnet" -eq 1 ] && [ "$has_nullmoth" -eq 1 ]; then
        printf 'garnet+nullmoth\n'
    elif [ "$has_garnet" -eq 1 ]; then
        printf 'garnet\n'
    elif [ "$has_nullmoth" -eq 1 ]; then
        printf 'nullmoth\n'
    else
        printf 'standalone\n'
    fi
}

disable_kext_in_esp_fallback() {
    if [ ! -f "$ESP_UUID_FILE" ]; then
        printf 'WATCHDOG: no recorded ESP UUID (%s) for fallback disable\n' "$ESP_UUID_FILE" >&2
        return 1
    fi
    local uuid=""
    uuid=$(tr -d '[:space:]' < "$ESP_UUID_FILE")
    if [ -z "$uuid" ]; then
        return 1
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] mount ESP UUID=%s and set GarnetAPU.kext Enabled=false in EFI/OC/config.plist\n' "$uuid"
        return 0
    fi
    if ! command -v diskutil >/dev/null 2>&1 || [ ! -x "$PLIST_BUDDY" ]; then
        return 1
    fi

    local mnt=""
    local mounted_by_us=0
    mnt=$(diskutil info "$uuid" 2>/dev/null | awk -F': *' '/Mount Point:/ {print $2}' || true)
    if [ -z "$mnt" ]; then
        if ! diskutil mount "$uuid" >/dev/null 2>&1; then
            return 1
        fi
        mounted_by_us=1
        mnt=$(diskutil info "$uuid" 2>/dev/null | awk -F': *' '/Mount Point:/ {print $2}' || true)
    fi

    local ok=1
    local cfg="${mnt}/EFI/OC/config.plist"
    if [ -n "$mnt" ] && [ -f "$cfg" ]; then
        local idx=0
        while "$PLIST_BUDDY" -c "Print :Kernel:Add:${idx}:BundlePath" "$cfg" >/dev/null 2>&1; do
            local cur=""
            cur=$("$PLIST_BUDDY" -c "Print :Kernel:Add:${idx}:BundlePath" "$cfg")
            if [ "$cur" = "GarnetAPU.kext" ]; then
                if "$PLIST_BUDDY" -c "Set :Kernel:Add:${idx}:Enabled false" "$cfg" 2>/dev/null; then
                    printf 'WATCHDOG: disabled GarnetAPU.kext in %s (ESP UUID fallback)\n' "$cfg" >&2
                    ok=0
                fi
                break
            fi
            idx=$((idx + 1))
        done
    fi

    if [ "$mounted_by_us" -eq 1 ]; then
        diskutil unmount "$uuid" >/dev/null 2>&1 || true
    fi
    return "$ok"
}

append_gapuoff_if_relaxed_sip() {
    # Never attempt to mutate system-GUID boot-args when Full SIP is enabled.
    if command -v csrutil >/dev/null 2>&1; then
        if csrutil status 2>/dev/null | grep -i 'enabled' >/dev/null 2>&1; then
            return 1
        fi
    fi
    if ! command -v nvram >/dev/null 2>&1; then
        return 1
    fi
    local cur=""
    cur=$(nvram boot-args 2>/dev/null | sed 's/^boot-args[[:space:]]*//' || true)
    case " $cur " in
        *" -gapuoff "*) return 0 ;;
        *)
            if [ -z "$cur" ]; then
                run_cmd nvram "boot-args=-gapuoff" 2>/dev/null || return 1
            else
                run_cmd nvram "boot-args=${cur} -gapuoff" 2>/dev/null || return 1
            fi
            return 0
            ;;
    esac
}

check_system_alive() {
    if [ "$DRY_RUN" -eq 1 ]; then
        return 0
    fi
    if ! pgrep -x WindowServer >/dev/null 2>&1; then
        return 1
    fi
    if command -v ioreg >/dev/null 2>&1; then
        if ! ioreg -r -c IOPCIDevice -d 3 2>/dev/null | grep -E '"GarnetAPUOwner" = Yes|"GapuProbe,Active" = Yes|"GarnetAPUStatus" = "yielded-to-nmgopfb"' >/dev/null 2>&1; then
            return 1
        fi
    fi
    return 0
}

trigger_failsafe_disarm() {
    printf 'WATCHDOG: system failed %ss health check — parking GarnetAPU fail-closed\n' "$TIMEOUT_SEC" >&2
    run_cmd mkdir -p "$SUPPORT_DIR"
    if [ "$DRY_RUN" -eq 0 ]; then
        date -u '+%Y-%m-%dT%H:%M:%SZ' > "$DISARMED_FILE"
        rm -f "$PENDING_FILE"
    fi

    if write_nvram_count "$PARK_THRESHOLD"; then
        printf 'WATCHDOG: parked %s=%s (Full-SIP safe)\n' "$NVRAM_KEY" "$PARK_THRESHOLD" >&2
        return 0
    fi

    printf 'WATCHDOG: vendor-GUID NVRAM write unavailable — trying ESP UUID fallback\n' >&2
    if disable_kext_in_esp_fallback; then
        return 0
    fi

    # Final fallback on relaxed-SIP hosts (e.g. NullMoth coexistence) where boot-args is writable.
    if append_gapuoff_if_relaxed_sip; then
        printf 'WATCHDOG: appended -gapuoff to boot-args (relaxed-SIP fallback)\n' >&2
        return 0
    fi

    printf 'WATCHDOG: WARN — could not persist auto-park; boot with OpenCore -gapuoff rescue entry\n' >&2
}

ACTION=""
while [ "$#" -gt 0 ]; do
    case "$1" in
        --arm)        ACTION="arm" ;;
        --disarm)     ACTION="disarm" ;;
        --status)     ACTION="status" ;;
        --boot-check) ACTION="boot-check" ;;
        --timeout)    shift; TIMEOUT_SEC="${1:-60}" ;;
        --dry-run)    DRY_RUN=1 ;;
        -h|--help)    usage; exit 0 ;;
        *)            printf 'Unknown option: %s\n' "$1" >&2; usage; exit 2 ;;
    esac
    shift
done

case "$ACTION" in
    arm)
        nvram_set_pending
        printf 'OK: GarnetAPU 60s Full-SIP watchdog armed (%s=1)\n' "$NVRAM_KEY"
        ;;
    disarm)
        nvram_clear_pending
        printf 'OK: GarnetAPU watchdog disarmed (zero-wear standby)\n'
        ;;
    status)
        cnt=$(read_nvram_count)
        stack=$(detect_coexistence_stack)
        esp_uuid="none"
        if [ -f "$ESP_UUID_FILE" ]; then
            esp_uuid=$(tr -d '[:space:]' < "$ESP_UUID_FILE")
        fi
        if [ "$cnt" -ge "$PARK_THRESHOLD" ] || [ -f "$DISARMED_FILE" ]; then
            printf 'STATE: parked (nvram_count=%s stack=%s esp_uuid=%s)\n' "$cnt" "$stack" "$esp_uuid"
        elif is_pending; then
            printf 'STATE: pending (nvram_count=%s stack=%s esp_uuid=%s)\n' "$cnt" "$stack" "$esp_uuid"
        else
            printf 'STATE: healthy/zero-wear (nvram_count=%s stack=%s esp_uuid=%s)\n' "$cnt" "$stack" "$esp_uuid"
        fi
        ;;
    boot-check)
        cnt=$(read_nvram_count)
        if [ "$cnt" -ge "$PARK_THRESHOLD" ]; then
            printf 'WATCHDOG: already parked (%s=%s) — GarnetAPU inert; run --disarm after recovery\n' \
                "$NVRAM_KEY" "$cnt"
            exit 0
        fi
        if ! is_pending; then
            # Zero-wear steady state: touch nothing.
            printf 'WATCHDOG: healthy zero-wear steady state — exiting cleanly\n'
            exit 0
        fi
        elapsed=0
        while [ "$elapsed" -lt "$TIMEOUT_SEC" ]; do
            if check_system_alive; then
                nvram_clear_pending
                printf 'WATCHDOG: boot survived (%ss) — watchdog cleared to zero-wear standby\n' "$elapsed"
                exit 0
            fi
            sleep "$POLL_SEC"
            elapsed=$((elapsed + POLL_SEC))
        done
        trigger_failsafe_disarm
        exit 1
        ;;
    *)
        usage >&2
        exit 2
        ;;
esac
