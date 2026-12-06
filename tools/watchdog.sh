#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pure Bash 3.2 60-second non-interactive boot-survival watchdog for GarnetAPU (D18).
# Uses hardware IODTNVRAM when writable and automatically falls back to a filesystem marker.

set -euo pipefail

SUPPORT_DIR="/Library/Application Support/GarnetAPU"
PENDING_FILE="$SUPPORT_DIR/boot-pending"
DISARMED_FILE="$SUPPORT_DIR/disarmed"
NVRAM_KEY="garnetapu-boot-pending"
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

nvram_set_pending() {
    if command -v nvram >/dev/null 2>&1; then
        run_cmd nvram "${NVRAM_KEY}=1" 2>/dev/null || true
    fi
    run_cmd mkdir -p "$SUPPORT_DIR"
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[dry-run] echo 1 > %s\n' "$PENDING_FILE"
    else
        printf '1\n' > "$PENDING_FILE"
        rm -f "$DISARMED_FILE"
    fi
}

nvram_clear_pending() {
    if command -v nvram >/dev/null 2>&1; then
        run_cmd nvram -d "$NVRAM_KEY" 2>/dev/null || true
    fi
    run_cmd rm -f "$PENDING_FILE"
}

is_pending() {
    if [ -f "$PENDING_FILE" ]; then
        return 0
    fi
    if command -v nvram >/dev/null 2>&1; then
        if nvram "$NVRAM_KEY" >/dev/null 2>&1; then
            return 0
        fi
    fi
    return 1
}

check_system_alive() {
    if [ "$DRY_RUN" -eq 1 ]; then
        return 0
    fi
    if ! pgrep -x WindowServer >/dev/null 2>&1; then
        return 1
    fi
    if command -v ioreg >/dev/null 2>&1; then
        if ! ioreg -r -c IOPCIDevice -d 2 2>/dev/null | grep -q '"GarnetAPUOwner" = Yes'; then
            return 1
        fi
    fi
    return 0
}

trigger_failsafe_disarm() {
    printf 'WATCHDOG: system failed 60s health check — arming -gapuoff failsafe\n' >&2
    run_cmd mkdir -p "$SUPPORT_DIR"
    if [ "$DRY_RUN" -eq 0 ]; then
        date -u '+%Y-%m-%dT%H:%M:%SZ' > "$DISARMED_FILE"
    fi
    if command -v nvram >/dev/null 2>&1; then
        local cur=""
        cur=$(nvram boot-args 2>/dev/null | sed 's/^boot-args[[:space:]]*//' || true)
        case " $cur " in
            *" -gapuoff "*) ;;
            *)
                if [ -z "$cur" ]; then
                    run_cmd nvram "boot-args=-gapuoff" 2>/dev/null || true
                else
                    run_cmd nvram "boot-args=${cur} -gapuoff" 2>/dev/null || true
                fi
                ;;
        esac
    fi
    nvram_clear_pending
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
        printf 'OK: GarnetAPU 60s boot-survival watchdog armed\n'
        ;;
    disarm)
        nvram_clear_pending
        printf 'OK: GarnetAPU watchdog disarmed\n'
        ;;
    status)
        if is_pending; then
            printf 'STATE: pending (armed for next boot)\n'
        elif [ -f "$DISARMED_FILE" ]; then
            printf 'STATE: failsafe-disarmed (%s)\n' "$(cat "$DISARMED_FILE")"
        else
            printf 'STATE: healthy/idle\n'
        fi
        ;;
    boot-check)
        if ! is_pending; then
            printf 'WATCHDOG: no pending boot marker — exiting cleanly\n'
            exit 0
        fi
        elapsed=0
        while [ "$elapsed" -lt "$TIMEOUT_SEC" ]; do
            if check_system_alive; then
                nvram_clear_pending
                printf 'WATCHDOG: boot survived (%ss) — marker cleared\n' "$elapsed"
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
