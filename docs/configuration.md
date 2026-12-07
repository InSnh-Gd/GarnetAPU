# Configuration and installation

GarnetAPU installs to the OpenCore EFI System Partition (`EFI/OC/Kexts/GarnetAPU.kext`) and needs no `/Library/Extensions` kexts, no `kmutil` rebuilds, and no SSV changes.

## Prerequisites

- macOS 26 Tahoe (`x86_64`) on an AMD Ryzen AM5 (Raphael, Granite Ridge, Dragon Range, Fire Range) or Mendocino system with Radeon 610M enabled in BIOS. macOS 15 Sequoia support is prepared in the ABI probe and KC audit tooling, but remains untested on hardware.
- OpenCore with `Lilu.kext` 1.7.2 or newer (or `-lilubetaall` on older Lilu builds for macOS 26).
- BIOS UMA frame buffer set to at least 512 MiB (higher BIOS UMA helps before Shared-RAM Mechanism B has been stress-tested on your board).

## Boot arguments

### General and mode selection

| Boot-arg | Default | Behavior |
|---|---|---|
| `-gapuoff` | off | Disables GarnetAPU completely (no hooks, no PCI changes, no framebuffer). |
| `-gapuprobe` | off | Read-only hardware probe mode. Publishes `GapuProbe,*` IORegistry keys without hooking Apple kexts or writing MMIO/NVRAM. |
| `gapumode=auto\|headless\|vfb\|display` | `auto` | Selects operating mode (`1`=`headless`, `2`=`vfb`, `3`=`display`). `auto` picks `headless` when an active companion display GPU is present, otherwise `vfb`. Physical DCN output (`display`) is opt-in and falls back to `vfb`/`headless` if no physical sink is detected. |
| `gapugva=auto\|prefer\|off` | `auto` | Controls `AppleGVA` / `AMDRadeonVADriver2` codec advertisement (`1`=`prefer`, `0`=`off`). `auto` yields GVA only when an active Garnet RDNA 4 GPU is claiming it. |
| `-gapunobootkcfb` | off | Disables the runtime late-bound BootKC framebuffer (`AMDGarnetAPUFramebuffer`), forcing headless behavior. |

### Hardware IP and power triage

| Boot-arg | Default | Behavior |
|---|---|---|
| `gapupsp=apple` | native PSP 13 | Bypasses the native PSP 13 engine and falls back to the Apple-compat PSP hook path for A/B triage. |
| `gapunogfxoff=1` or `-gapunogfxoff` | off (live passthrough) | Clamps SMU 13 `AllowGfxOff` disabled for bring-up triage. |
| `-gapunoih` | off | Disables the IH 5.2 hardware interrupt controller and falls back to the stub path. |
| `-gapunopm` | off | Disables S3 sleep/wake coordination hooks. |

### Memory, tiling, and display

| Boot-arg | Default | Behavior |
|---|---|---|
| `-gapunogtt` | off | Disables Shared-RAM Mechanism B (restricts VRAM to the real BIOS UMA window). |
| `-gapunovtrim` | off | Disables asynchronous `vtrim` orphan-mapping reclamation. |
| `gapuvtrim=<MB>` | `3072` | Sets the wired DDR5 threshold in MiB (minimum `256`) that triggers `vtrim`. |
| `gapudcc=0\|1` | `1` | Controls non-scanout DCC allocation (`0` disables DCC for triage). |
| `-gapunoumd` | off | Disables userspace `HwlComputePipeBankXor = 0` patching. |
| `gapuumd=cs\|vm` | `cs` | Selects the UMD patching backend: `cs` (`_cs_validate_range`/`_cs_validate_page`, stock AMFI safe) or `vm` (opt-in dynamic Mach-O `vm_map_write_user`). |
| `gapudcnadv=1` | `0` | Enables advanced Mode 3 DCN paths (DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, HDAU audio ELD). |

### Video and MediaExtension

| Boot-arg | Default | Behavior |
|---|---|---|
| `-gapunovcn` | off | Disables VCN 3.1.x initialization and strips `IOGVA*` hardware codec keys. |
| `gapuvcnenc=0\|1` | `1` | Independently enables or disables H.264/HEVC hardware encode without affecting decode. |
| `-gapunostamppoll` | off | Disables the 1 ms VCN completion stamp poller fallback. |
| `-gapunomediaext` | off | Disables `AMDGarnetAPUVcnUserClient` (blocks the AV1/VP9 `MediaExtension` bridge). |

### Watchdog

| Boot-arg | Default | Behavior |
|---|---|---|
| `-gapunowatchdog` | off | Ignores a parked NVRAM boot watchdog counter on this boot. |
| `gapuwatchdog-eager=1` | `0` | Arms the NVRAM boot watchdog on every boot rather than only when staged by the installer. |

## Runtime sysctls

| Sysctl | Access | Description |
|---|---|---|
| `debug.gapu_status` | Read-only string | Reports owned device count, fail-closed flag, active mode, PSP backend (`native`/`apple`), GFXOFF state (`allow`/`clamp`), HWLibs barrier state, framebuffer late-bind state, TTL init return code, VCN health, `vcnboost` mode, wired shared-RAM MiB, wired object count, patched UMD pages, and PSP firmware summary. |
| `debug.gapu_vcnboost` | Read/write int | Controls VCN clock boosting: `0` = off, `1` = auto (boosts on VCN work with a 3-second idle decay, default), `2` = always boosted. |

## Installing to the EFI System Partition

`tools/install.sh` is a Bash 3.2 script that runs with stock macOS utilities (no Python or Homebrew required).

```bash
# Preview changes without modifying the ESP
bash tools/install.sh --install-efi --esp /Volumes/EFI --dry-run

# Install GarnetAPU.kext to EFI/OC/Kexts/ and configure the 60-second watchdog
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI

# Optional: append extra boot-args (for example, read-only probe or Mode 3 display)
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe"

# Optional: set verified com.apple.AppleGVA AMD hardware defaults (userspace, Full SIP safe)
sudo bash tools/install.sh --apply-gva-defaults

# Read-only security and coexistence audit
bash tools/install.sh --verify-full-sip
```

What `--install-efi` does:

1. Verifies the `GarnetAPU.kext` bundle and prints its SHA-256 digest.
2. Backs up `EFI/OC/config.plist` to `EFI/OC/config.plist.garnetapu-pre` and stages metadata under `/Users/Shared/GarnetAPUTest/` without modifying Garnet or NullMoth backup paths.
3. Inserts `GarnetAPU.kext` into `Kernel -> Add` after `Lilu.kext`, `AMFIAnchor.kext`, `GarnetAnchorInjector.kext`, `AMFIPass.kext`, `Garnet.kext`, and `GarnetAccel.kext`.
4. Installs `/Library/Application Support/GarnetAPU/watchdog.sh` and `/Library/LaunchDaemons/org.garnetapu.watchdog.plist`, locks the ESP partition UUID for fallback recovery, and arms the watchdog for the next boot.

## Boot-survival watchdog and recovery

Full SIP prevents userspace tools from rewriting `nvram boot-args`. GarnetAPU tracks boot survival in its own vendor-GUID NVRAM variable (`47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`) using `IOService` properties and `IONVRAM-SYNCNOW-PROPERTY`:

- On normal healthy boots (`count == 0`), the kernel skips NVRAM writes completely to avoid SPI flash wear.
- When `install.sh` (or `watchdog.sh --arm`) stages a test boot, it sets the counter to `1`. On boot, the kernel increments `1 -> 2`. If the system stays healthy through 60 seconds of uptime (`WindowServer` and `GarnetAPUOwner` alive, no interactive login required), the `LaunchDaemon` clears the variable back to standby.
- If the boot panics or hangs before 60 seconds, the next boot sees `count >= 2` and automatically parks `GarnetAPU.kext` fail-closed before any hooks activate.
- On boards with emulated NVRAM, the `LaunchDaemon` also maintains an ESP-UUID-locked `EFI/OC/config.plist` fallback.

To roll back completely and remove GarnetAPU from the ESP and `/Library`:

```bash
sudo bash tools/install.sh --restore --esp /Volumes/EFI
```

To bypass GarnetAPU for a single boot from the OpenCore picker, pass `-gapuoff` in `boot-args`.

## macOS Recovery and Installer bypass

`GarnetAPU.kext` checks `-x` and `root-dmg` (Recovery and Installer markers) during early initialization and stays inert so macOS updates, Recovery, and Safe Mode boot without driver hooks.
