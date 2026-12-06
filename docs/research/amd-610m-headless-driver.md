# AMD Radeon 610M iGPU Hardware/Driver Bring-Up & macOS Headless GPU Architecture

**Status:** Research complete (primary-source verified; live silicon items flagged in Section 6)  
**Date:** 2026-12-06  
**Scope:** Upstream Linux `amdgpu`, `linux-firmware`, Mesa RADV/ACO (and Garnet's `InSnh-Gd/mesa` Darwin fork), LLVM AMDGPU, Apple Developer Documentation / macOS IOKit / Metal / SkyLight / MediaExtension, and Garnet (`src/garnet*`) architectural delta for 2-CU RDNA 2 APUs (Raphael, Granite Ridge, Mendocino) in headless and multi-GPU macOS deployments.

---

## Executive Summary & Variant Matrix

The "AMD Radeon 610M" (and desktop "AMD Radeon Graphics" on AM5 Ryzen 7000/9000) spans **three PCI Device IDs** across **two RDNA 2 graphics IP versions** (`GC 10.3.6` and `GC 10.3.7`). Crucially, **LLVM and Mesa define no `gfx1037` ISA target**: both `GC 10.3.6` and `GC 10.3.7` share the `CHIP_RAPHAEL_MENDOCINO` (`GFX10_3`) family and compile to **`gfx1036`**.

Compared with Garnet's current RDNA 4 (`Navi 44`/`Navi 48`, `GFX12`) kernel stack, bringing up a 610M requires replacing the GFX12 **IMU + RS64 CP + MES** front-end with the GFX10.3 **RLC + classic F32 CP (CE/PFP/ME/MEC1/MEC2) + KIQ/KCQ** stack, adapting **PSP** and **SMU** to APU firmware ownership (BIOS/AGESA already boots PSP SOS and SMU), supporting **UMA carveout + 1 GiB GART + 44-bit DMA**, and refactoring Garnet's **single-GPU singletons** across kernel, Mesa Darwin, and `GarnetMetal` for multi-GPU coexistence.

| Dimension | Raphael / Dragon Range | Granite Ridge / Fire Range | Mendocino | Garnet Baseline: Navi 44 / Navi 48 (dGPU) |
| :--- | :--- | :--- | :--- | :--- |
| **Product Lines** | Ryzen 7000 (AM5), Ryzen 7045HX (FL1) | Ryzen 9000 (AM5), Ryzen 9000HX (FL1) | Ryzen 7020 / Athlon 7020 (FT6 mobile: 7520U/7320U/7120U) | Radeon RX 9060 XT / RX 9070 XT (PCIe dGPU) |
| **PCI Vendor:Device ID** | **`1002:164E`** (revs `D8`–`DC` = 610M; `C1`/`C2`/`C9` desktop) | **`1002:13C0`** | **`1002:1506`** (revs `C1`–`C4` = 610M) | `1002:7590` (Navi 44), `1002:7550` (Navi 48) |
| **Linux Family / Flags** | `AMDGPU_FAMILY_GC_10_3_6` (`149`), `AMD_IS_APU` | `AMDGPU_FAMILY_GC_10_3_6` (`149`), `AMD_IS_APU` | `AMDGPU_FAMILY_GC_10_3_7` (`151`), `AMD_IS_APU`, TMZ default | `AMDGPU_FAMILY_GC_12_0_0` (`152`), dGPU |
| **Mesa / LLVM Target** | `CHIP_RAPHAEL_MENDOCINO` (`GFX10_3`) / **`gfx1036`** | `CHIP_RAPHAEL_MENDOCINO` (`GFX10_3`) / **`gfx1036`** | `CHIP_RAPHAEL_MENDOCINO` (`GFX10_3`) / **`gfx1036`** (no `gfx1037`) | `CHIP_GFX1200` / `CHIP_GFX1201` / `gfx1200`/`gfx1201` |
| **Die Geometry** | 1 SE, 1 SA, 1 WGP, **2 CU** (128 SP), 2 RT (`RT_1_1`), **1 RB** (4 ROP), **2 TCC** (256 KiB L2), 0 MALL | Same GC 10.3.6 IP (2 CU / 1 WGP; see §6 for live SKU probe) | 1 SE, 1 SA, 1 WGP, **2 CU** (128 SP), 2 RT (`RT_1_1`); RB/TCC assumed 1/2 (verify live §6) | 32–64 CU, 8–16 RB, 32–64 MiB MALL |
| **GC IP & FW Blobs** | **GC `10.3.6`**: `gc_10_3_6_{ce,pfp,me,mec,mec2,rlc}.bin` (F32 v1.0) | **GC `10.3.6`**: identical to Raphael | **GC `10.3.7`**: `gc_10_3_7_{ce,pfp,me,mec,mec2,rlc}.bin` (F32 v1.0) | GC `12.0.0`/`12.0.1`: RS64 v2.0 + IMU + MES |
| **CP Scheduler** | Classic CP + **RLC + KIQ + KCQ** (no IMU, no MES) | Classic CP + **RLC + KIQ + KCQ** (no IMU, no MES) | Classic CP + **RLC + KIQ + KCQ** (no IMU, no MES) | IMU + RS64 CP + **MES / Uni-MES** |
| **PSP (MP0) IP & FW** | **MP0 `13.0.5`**: BIOS runs SOS; OS loads `psp_13_0_5_{toc,ta}.bin` | **MP0 `13.0.5`**: identical to Raphael | **MP0 `13.0.8`**: BIOS runs SOS; OS loads `psp_13_0_8_{toc,ta}.bin` | MP0 `14.0.2`/`14.0.3`: OS loads SOS/KDB/SYS_DRV/TOC/TA |
| **SMU (MP1) IP & FW** | **MP1 `13.0.5`** (`smu_v13_0_5_ppt.c`, `C2PMSG_2/33/34`): **BIOS-loaded** | **MP1 `13.0.5`**: identical to Raphael | **MP1 `13.0.8`** (`yellow_carp_ppt.c`, `SMN_C2PMSG_66/90/82`): **BIOS-loaded** | MP1 `14.0.2`/`14.0.3`: OS-loaded SMC blob |
| **SDMA IP & FW** | **SDMA `5.2.6`**: `sdma_5_2_6.bin` | **SDMA `5.2.6`**: `sdma_5_2_6.bin` | **SDMA `5.2.7`**: `sdma_5_2_7.bin` | SDMA `7.0.0`/`7.0.1` |
| **VCN IP & FW** | **VCN `3.1.2`**: `vcn_3_1_2.bin` (split DEC + 2×ENC rings) | **VCN `3.1.2`**: `vcn_3_1_2.bin` | **VCN `3.1.1`**: **`yellow_carp_vcn.bin`** (legacy name; split DEC + 2×ENC) | VCN `5.0.0` (unified ring) |
| **VCN Codecs** | Dec: H.264/HEVC/VP9/AV1/JPEG; Enc: H.264/HEVC (no AV1 enc) | Same VCN `3.1.2` table | Same VCN `3.1.1` table (check `vcn_config` harvest §6) | Dec+Enc incl. AV1 encode |
| **DCN (Optional)** | **DCN `3.1.5`**: `dcn_3_1_5_dmcub.bin` (skippable headless) | **DCN `3.1.5`**: `dcn_3_1_5_dmcub.bin` | **DCN `3.1.6`**: `dcn_3_1_6_dmcub.bin` (skippable headless) | DCN `4.0.1` |
| **GMC / Memory** | GMC `10.0` (`gfxhub_v2_1` + `mmhub_v2_3`), UMA BAR0 (~512 MiB default), 1 GiB GART, 4-lvl 48-bit VM, **44-bit DMA** | Same GMC `10.0` | Same GMC `10.0` (+ TMZ enabled by default) | GMC `12.0` (`gfxhub_v12` + `mmhub_v4_1`), 8–16 GiB GDDR6, 48-bit DMA |
| **Reset Method** | **`AMD_RESET_METHOD_MODE2`** (`GfxDeviceDriverReset`) | **`AMD_RESET_METHOD_MODE2`** | **`AMD_RESET_METHOD_MODE2`** | Mode1 / BACO |
| **Apple Stock Conflict** | **None** (`AMDRadeonX6000*` matches discrete Navi only) | **None** | **None** | **None** |

---

## 1. AMD Radeon 610M Hardware Variants, Exact PCI IDs & Die Geometry

### 1.1 Linux PCI Matching & Complete PCI ID Inventory

Since Beige Goby (`Navi 24`), the upstream Linux `amdgpu` driver no longer enumerates individual device IDs in `pciidlist[]`. Instead, `drivers/gpu/drm/amd/amdgpu/amdgpu_drv.c` matches all modern AMD GPUs via a PCI class wildcard carrying `CHIP_IP_DISCOVERY`:
- `{ PCI_DEVICE(0x1002, PCI_ANY_ID), .class = PCI_CLASS_DISPLAY_VGA << 8, .class_mask = 0xffffff, .driver_data = CHIP_IP_DISCOVERY }` (plus `PCI_CLASS_DISPLAY_OTHER` and `PCI_CLASS_ACCELERATOR_PROCESSING`), then parses the hardware IP Discovery table in `amdgpu_discovery_set_ip_blocks()` (`drivers/gpu/drm/amd/amdgpu/amdgpu_discovery.c`), setting `adev->family` and `adev->flags |= AMD_IS_APU` based on `GC_HWIP` version.

Cross-referencing OpenBSD's explicit PCI match list ([`openbsd/src/sys/dev/pci/drm/amd/amdgpu/amdgpu_devlist.h`](https://github.com/openbsd/src/blob/master/sys/dev/pci/drm/amd/amdgpu/amdgpu_devlist.h)), `libdrm`'s PCI database ([`android.googlesource.com/platform/external/libdrm/+/refs/heads/main/data/amdgpu.ids`](https://android.googlesource.com/platform/external/libdrm/+/refs/heads/main/data/amdgpu.ids)), Linux's official APU table ([`torvalds/linux/Documentation/gpu/amdgpu/apu-asic-info-table.csv`](https://github.com/torvalds/linux/blob/master/Documentation/gpu/amdgpu/apu-asic-info-table.csv)), and `drmdb.emersion.fr` confirms **exactly three PCI Device IDs** for all `GC 10.3.6` and `GC 10.3.7` 2-CU RDNA 2 APUs:

1. **`1002:164E` — Raphael (Ryzen 7000 AM5 desktop) & Dragon Range (Ryzen 7045HX FL1 mobile)**
   - **IP / Family:** `GC 10.3.6`, `AMDGPU_FAMILY_GC_10_3_6` (`149`, defined in `include/uapi/drm/amdgpu_drm.h`), `AMD_IS_APU` (`amdgpu_discovery.c`).
   - **Known PCI Revisions:**
     - `libdrm/data/amdgpu.ids` lists revisions `D8`, `D9`, `DA`, `DB`, `DC` as **`AMD Radeon 610M`** (Dragon Range mobile SKUs).
     - Desktop Raphael SKUs use earlier revision IDs (`C1` Ryzen 9 7950X — captured in Mesa's `src/amd/common/amdgpu_devices.c` as `.device_id = 0x164e, .pci_rev = 0xc1`; `C2` Ryzen 9 7900X; `C9` Ryzen 9 7950X3D) marketed as "AMD Radeon Graphics" (listed as `Raphael [Radeon 610M]` in `pci.ids` / `drmdb.emersion.fr`).
   - **Linux `external_rev_id`:** `adev->external_rev_id = adev->rev_id + 0x01` (`drivers/gpu/drm/amd/amdgpu/nv.c`, `nv_common_early_init()`).

2. **`1002:13C0` — Granite Ridge (Ryzen 9000 AM5 desktop) & Fire Range (Ryzen 9000HX FL1 mobile)**
   - **IP / Family:** `GC 10.3.6`, `AMDGPU_FAMILY_GC_10_3_6` (`149`), `AMD_IS_APU`.
   - **IP Parity with Raphael:** Linux `Documentation/gpu/amdgpu/apu-asic-info-table.csv` records **100% identical major/minor/rev IP versions** for Raphael, Granite Ridge, and Dragon Range: `DCN 3.1.5`, `GC 10.3.6`, `VCN 3.1.2`, `SDMA 5.2.6`, `MP0 13.0.5`, `MP1 13.0.5` (Granite Ridge reuses Raphael's cIOD silicon).
   - **Device ID Source:** Confirmed in OpenBSD `amdgpu_devlist.h` (`{0x1002, 0x13c0}, /* GC 10.3.6, DCN 3.1.5, APU, Ryzen 9000 "Granite Ridge" / "Fire Range" */`) and `drmdb.emersion.fr` (`1002:13C0 Granite Ridge [Radeon 610M]`). Note: older snapshots of `libdrm/data/amdgpu.ids` omit `13C0`; Linux binds via `CHIP_IP_DISCOVERY` regardless.

3. **`1002:1506` — Mendocino (Ryzen 7020 / Athlon 7020 FT6 mobile: 7520U, 7320U, 7120U, 7220U)**
   - **IP / Family:** `GC 10.3.7`, `AMDGPU_FAMILY_GC_10_3_7` (`151`), `AMD_IS_APU`.
   - **Known PCI Revisions:** `libdrm/data/amdgpu.ids` lists revisions `C1`, `C2`, `C3`, `C4` explicitly as **`AMD Radeon 610M`**.
   - **Linux `external_rev_id`:** `adev->external_rev_id = adev->rev_id + 0x01` (`nv.c`).
   - **TMZ Difference:** `amdgpu_gmc_tmz_set()` (`drivers/gpu/drm/amd/amdgpu/amdgpu_gmc.c`) enables Trusted Memory Zone (`AMDGPU_IDS_FLAGS_TMZ`) by default on `IP_VERSION(10, 3, 7)` (Mendocino), whereas `IP_VERSION(10, 3, 6)` (Raphael/Granite Ridge) is not in the TMZ allowlist.

**Exhaustiveness check:** No other PCI Device IDs exist for `GC 10.3.6` or `GC 10.3.7` in `openbsd/src/sys/dev/pci/drm/amd/amdgpu/amdgpu_devlist.h` or `libdrm/data/amdgpu.ids`. (Other RDNA 2 APUs are distinct larger IP families: Van Gogh `10.3.1` = `1435`/`163F`, Rembrandt `10.3.3` = `1681`.)

### 1.2 LLVM / Mesa Target Mapping (No `gfx1037` ISA Target)

A critical distinction verified against upstream LLVM and Mesa: **there is no `gfx1037` LLVM target or ELF machine ID.**
- **LLVM ([`https://llvm.org/docs/AMDGPUUsage.html`](https://llvm.org/docs/AMDGPUUsage.html)):** The `gfx10-3-generic` RDNA 2 family ends at `gfx1036` (`EF_AMDGPU_MACH_AMDGCN_GFX1036 = 0x045`). `gfx1037` does not exist in LLVM's processor table.
- **Mesa (`src/amd/common/amd_family.h`, `src/amd/common/amd_family.c`, `src/amd/common/ac_gpu_info.c` in [`InSnh-Gd/mesa`](https://raw.githubusercontent.com/InSnh-Gd/mesa/garnet-radv-darwin-v27-hardened/src/amd/common/ac_gpu_info.c)):**
  - Both `FAMILY_RPL` (`AMDGPU_FAMILY_GC_10_3_6 = 149`) and `FAMILY_MDN` (`AMDGPU_FAMILY_GC_10_3_7 = 151`) map to the single enum **`CHIP_RAPHAEL_MENDOCINO`** with `gfx_level = GFX10_3`.
  - `ac_get_llvm_processor_name(CHIP_RAPHAEL_MENDOCINO)` returns **`"gfx1036"`**.

### 1.3 Exact Die Geometry, Caches & `gc_info` Table Format

From the real-silicon Linux `DRM_AMDGPU_INFO_DEV_INFO` dump embedded in Mesa (`InSnh-Gd/mesa` branch `garnet-radv-darwin-v27-hardened`, `src/amd/common/amdgpu_devices.c`, entry `.name = "raphael_mendocino"`, captured on `0x164e` rev `0xc1`) combined with `src/amd/common/ac_gpu_info.c` and Linux `drivers/gpu/drm/amd/include/discovery.h`:

| Metric | Verified Value (`1002:164E` rev `0xC1`) | Primary Source |
| :--- | :--- | :--- |
| **Shader Engines (`num_shader_engines`)** | `1` | `amdgpu_devices.c` (`raphael_mendocino`) |
| **Shader Arrays / SE (`num_shader_arrays_per_engine`)** | `1` | `amdgpu_devices.c` (`raphael_mendocino`) |
| **WGPs (`wgp_per_sa`)** | `1` (`2 CUs = 1 WGP`) | `amdgpu_discovery.c` (`max_cu_per_sh = 2 * (wgp0 + wgp1)`) |
| **Active CUs (`cu_active_number` / `cu_bitmap`)** | **`2`** (`cu_bitmap[0][0] = 0x3`, `cu_ao_mask = 0x3`) | `amdgpu_devices.c` (`raphael_mendocino`) |
| **Stream Processors / Wavefront** | `128 SPs` (4× SIMD32), `wave_front_size = 32`, `max_waves_per_simd = 16`, `1024` VGPRs | `amdgpu_devices.c`, `ac_gpu_info.c` |
| **Ray Accelerators / RT IP** | **2** (1 per CU), `rt_ip_version = RT_1_1` (`image_bvh_intersect_ray`) | `ac_gpu_info.c`, `AMDGPUUsage.html` |
| **Render Backends (`num_rb_pipes`)** | **`1`** (`enabled_rb_pipes_mask = 0x1`; 4 ROPs) | `amdgpu_devices.c` (`raphael_mendocino`) |
| **TCC / GL2C Blocks (`num_tcc_blocks`)** | **`2`** (`tcc_disabled_mask = 0`) | `amdgpu_devices.c` (`raphael_mendocino`) |
| **L2 Cache (`l2_cache_size`)** | **`256 KiB`** (`num_tcc_blocks * 128 KiB`, `tcc_cache_line_size = 128 B`) | `ac_gpu_info.c` (`case CHIP_RAPHAEL_MENDOCINO`) |
| **L1 (GL1C) / L0 (TCP) / SMEM** | `128 KiB` GL1C; `16 KiB` SMEM (`128 B` line) | `ac_gpu_info.c` |
| **Infinity Cache / MALL (L3)** | **`0 MiB`** (`adev->gmc.mall_size = 0`) | `gmc_v10_0.c` (`gmc_v10_0_sw_init`) |
| **Constant Engine RAM (`ce_ram_size`)** | `65536 B` (`64 KiB`) | `amdgpu_devices.c` |
| **`GB_ADDR_CONFIG` (dword `0x263e`)** | `0x00000042` | `amdgpu_devices.c` (`.mmr_regs`) |
| **Parameter Cache / PBB** | `pc_lines = 256`, `pbb_max_alloc_count = 85` (`256 / 3`) | `ac_gpu_info.c` |
| **GPU Timestamp Counter (`gpu_counter_freq`)** | `100000 kHz` (`100 MHz`) | `amdgpu_devices.c` |
| **Memory Bus (captured AM5 DDR5)** | `vram_type = 10` (`DDR5`), `vram_bit_width = 128` | `amdgpu_devices.c` (Mendocino uses LPDDR5 64-bit) |

**`gc_info` Table Versions (`drivers/gpu/drm/amd/include/discovery.h`, `amdgpu_discovery.c`):**
- `amdgpu_discovery_get_gfx_info()` switches on `gc_info->v1.header.version_major`:
  - **Major `1` (`gc_info_v1_0` .. `gc_info_v1_5`)** is the RDNA (`GFX10+`) WGP-based format (`gc_num_se`, `gc_num_wgp0_per_sa`, `gc_num_wgp1_per_sa`, `gc_num_rb_per_se`, `gc_num_gl2c`, `gc_num_sa_per_se`). `gc_info_v1_1` adds `gc_num_tcp_per_sa`/`gc_num_sdp_interface`/`gc_num_tcps`; `gc_info_v1_2` adds GL1C/SQC/GL2C cache fields; `gc_info_v1_3` adds cache line sizes.
  - **Major `2` (`gc_info_v2_0`, `gc_info_v2_1`)** is the GCN/CDNA CU-per-SH format (`gc_num_cu_per_sh`, `gc_num_sh_per_se`), NOT used by RDNA 2.
- Thus `GC 10.3.6` and `GC 10.3.7` use `gc_info` Major `1` (exact minor version `1.1` vs `1.2` should be logged from live IP discovery — see §6).

---

## 2. Exact IP Block Versions & `linux-firmware` Blobs (Per Variant)

### 2.1 IP Block Table & Linux Kernel Handler Mapping

Primary sources: `torvalds/linux` `Documentation/gpu/amdgpu/apu-asic-info-table.csv`, `amdgpu_discovery.c`, `gmc_v10_0.c`, `gfx_v10_0.c`, `psp_v13_0.c`, `sdma_v5_2.c`, `amdgpu_vcn.c`, `vcn_v3_0.c`, `amdgpu_ucode.c`, `amdgpu_smu.c`, `smu_v13_0_5_ppt.c`, `yellow_carp_ppt.c`, `amdgpu_dm_dmub.h`.

| IP Block | Raphael / Granite Ridge (`164E` / `13C0`) | Mendocino (`1506`) | Linux Handler / IP Block | Firmware Owner |
| :--- | :--- | :--- | :--- | :--- |
| **Common / SOC** | `GC 10.3.6` | `GC 10.3.7` | `nv_common_ip_block` (`nv.c`) | None |
| **GC (GFX/Compute)** | **`10.3.6`** | **`10.3.7`** | `gfx_v10_0_ip_block` (`gfx_v10_0.c`) | **OS driver** (6 blobs) |
| **GMC / GFXHUB / MMHUB** | GMC `10.0`, GFXHUB `2.1`, MMHUB `2.3`/`2.4.x`\* | GMC `10.0`, GFXHUB `2.1`, MMHUB `2.3`/`2.4.x`\* | `gmc_v10_0_ip_block` (`gfxhub_v2_1_funcs` + `mmhub_v2_3_funcs`) | None |
| **ATHUB / HDP** | ATHUB `>= 2.1.0`\*, HDP `5.x`\* | ATHUB `>= 2.1.0`\*, HDP `5.x`\* | `athub_v2_1` (`gmc_v10_0.c`), `hdp_v5_0` (`amdgpu_discovery.c`) | None |
| **IH (OSSSYS)** | OSSSYS `5.2.x`\* | OSSSYS `5.2.x`\* | `navi10_ih_ip_block` (`navi10_ih.c`) | None |
| **PSP (MP0)** | **`13.0.5`** | **`13.0.8`** | `psp_v13_0_ip_block` (`psp_v13_0.c`) | **Hybrid**: BIOS loads SOS; **OS loads TOC + TA** |
| **SMU (MP1)** | **`13.0.5`** | **`13.0.8`** | `smu_v13_0_ip_block` → **`smu_v13_0_5_ppt.c`** (13.0.5) vs **`yellow_carp_ppt.c`** (13.0.8) | **Platform BIOS / AGESA only** (0 OS blobs) |
| **SDMA** | **`5.2.6`** (1 instance) | **`5.2.7`** (1 instance) | `sdma_v5_2_ip_block` (`sdma_v5_2.c`) | **OS driver** (1 blob) |
| **VCN + JPEG** | **VCN `3.1.2`** + JPEG `3.x` | **VCN `3.1.1`** + JPEG `3.x` | `vcn_v3_0_ip_block` + `jpeg_v3_0_ip_block` | **OS driver** (1 blob) |
| **DCN / DMU** | **`3.1.5`** (optional) | **`3.1.6`** (optional) | `dm_ip_block` (`dcn315` / `dcn316`) | **OS driver** (`dmcub`, skipped headless) |
| **NBIO / SMUIO** | NBIO `7.2.x`/`7.5.x`\*, SMUIO `13.0.x`\* | NBIO `7.2.x`/`7.5.x`\*, SMUIO `13.0.x`\* | `nbio_v7_2` / `smuio_v13_0_*` (`amdgpu_discovery.c`) | None |

*\*Exact minor/revision digits of secondary IP blocks (MMHUB, ATHUB, HDP, OSSSYS, NBIO, SMUIO, JPEG, DF, THM) are read dynamically from the IP Discovery binary at runtime; see §6 for live-dump verification.*

### 2.2 Exact `linux-firmware/amdgpu/` Blobs & Header Formats

Verified against `linux-firmware/amdgpu/` tree and Linux `MODULE_FIRMWARE()` / `amdgpu_ucode_ip_version_decode()` (`drivers/gpu/drm/amd/amdgpu/amdgpu_ucode.c`, `gfx_v10_0.c`, `psp_v13_0.c`, `sdma_v5_2.c`, `amdgpu_vcn.c`, `amdgpu_dm_dmub.h`):

#### Raphael / Granite Ridge (`1002:164E`, `1002:13C0` — `GC 10.3.6`)
- **Graphics/Compute (6 blobs — required for GFX/Compute):**
  - `amdgpu/gc_10_3_6_ce.bin` — Constant Engine (`struct gfx_firmware_header_v1_0`, F32 CP)
  - `amdgpu/gc_10_3_6_pfp.bin` — Pre-Fetch Parser (`struct gfx_firmware_header_v1_0`, F32 CP)
  - `amdgpu/gc_10_3_6_me.bin` — Micro Engine (`struct gfx_firmware_header_v1_0`, F32 CP)
  - `amdgpu/gc_10_3_6_mec.bin` — Compute Micro Engine 1 (`struct gfx_firmware_header_v1_0`, F32 CP; require `ver >= 18` to avoid `has_taskmesh_indirect0_bug`)
  - `amdgpu/gc_10_3_6_mec2.bin` — Compute Micro Engine 2 (`struct gfx_firmware_header_v1_0`, F32 CP)
  - `amdgpu/gc_10_3_6_rlc.bin` — RunList Controller (`struct rlc_firmware_header_v2_0` / `v2_x`, parsed by `amdgpu_gfx_rlc_init_microcode()`)
- **PSP (2 blobs — required for PSP autoload/TMR):**
  - `amdgpu/psp_13_0_5_toc.bin` — PSP Table of Contents (`struct psp_firmware_header_v1_0`)
  - `amdgpu/psp_13_0_5_ta.bin` — Trusted Applications bundle (`struct ta_firmware_header_v2_0` or `v1_0`, parsed by `psp_init_ta_microcode()` in `amdgpu_psp.c`)
  - *(Note: `psp_13_0_5_asd.bin` also exists in `linux-firmware`, while `psp_13_0_5_ta.bin` v2 packages TAs/ASD; **no `psp_13_0_5_sos.bin` exists** because AGESA boots SOS.)*
- **SDMA (1 blob):**
  - `amdgpu/sdma_5_2_6.bin` (`struct sdma_firmware_header_v1_0`)
- **VCN (1 blob — required only if hardware video decode/encode enabled):**
  - `amdgpu/vcn_3_1_2.bin` (`struct common_firmware_header`)
- **DCN (1 blob — NOT loaded in headless mode):**
  - `amdgpu/dcn_3_1_5_dmcub.bin` (`struct dmcub_firmware_header_v1_0`)
- **SMU / IMU / MES:** **None** (SMU is BIOS/AGESA-loaded; GFX10.3 has neither IMU nor MES).

#### Mendocino (`1002:1506` — `GC 10.3.7`)
- **Graphics/Compute (6 blobs):**
  - `amdgpu/gc_10_3_7_{ce,pfp,me,mec,mec2,rlc}.bin` (same `gfx_firmware_header_v1_0` and `rlc_firmware_header_v2_*` formats; no IMU, no MES)
- **PSP (2 blobs):**
  - `amdgpu/psp_13_0_8_toc.bin`, `amdgpu/psp_13_0_8_ta.bin` (plus `psp_13_0_8_asd.bin` in `linux-firmware`; **no `sos.bin`**)
- **SDMA (1 blob):**
  - `amdgpu/sdma_5_2_7.bin` (note: `sdma_v5_2.c` gates MGCG on `fw_version >= 9`)
- **VCN (1 blob — CRITICAL NAMING DIFFERENCE):**
  - **`amdgpu/yellow_carp_vcn.bin`** — NOT `vcn_3_1_1.bin`! `amdgpu_ucode_legacy_naming()` in `drivers/gpu/drm/amd/amdgpu/amdgpu_ucode.c` maps `VCN IP_VERSION(3, 1, 1)` to legacy name `"yellow_carp_vcn"`.
- **DCN (1 blob — NOT loaded in headless mode):**
  - `amdgpu/dcn_3_1_6_dmcub.bin`
- **SMU / IMU / MES:** **None**.

**Firmware Header Comparison vs Garnet GFX12:**
- Garnet (`src/garnet/src/amd/amdgpu_ucode_extract.*`, `amdgpu_init.cpp`) parses **RS64 `gfx_firmware_header_v2_0`** (separate instruction + data streams for `pfp`, `me`, `mec`), **`imu_firmware_header_v1_0`**, and **`mes_firmware_header_v1_0`**, and omits `ce` and `mec2`.
- GFX10.3 uses **classic F32 `gfx_firmware_header_v1_0`** (single ucode stream + jump table) for **CE, PFP, ME, MEC1, MEC2**, with **zero IMU and zero MES**.

---

## 3. Key Kernel Bring-Up Differences vs Garnet's RDNA 4 (`GFX12`) Stack

### 3.1 No IMU, No MES: Classic CP + RLC + KIQ + KCQ (`gfx_v10_0.c`)

Garnet's current Navi 44/48 bring-up (`src/garnet/src/amd/amdgpu_init.cpp`, `amdgpu_imu.h`, `amdgpu_mes.h`) powers GFX via **IMU**, loads RS64 microcode, and schedules GFX/compute/SDMA queues through **MES / Uni-MES** (`MAP_QUEUES` over MES ring). **GFX10.3 (`GC 10.3.6` / `10.3.7`) has neither IMU nor MES.**

Upstream `drivers/gpu/drm/amd/amdgpu/gfx_v10_0.c` initializes GFX10.3 in this order:
1. **Golden registers & RLC funcs:** Programs `golden_settings_gc_10_3_6` / `golden_settings_gc_10_3_7` and selects `gfx_v10_0_rlc_funcs` (`gfx_v10_0_set_rlc_funcs`).
2. **RLC start (`gfx_v10_0_rlc_resume`):**
   - Programs Save-Restore Machine (`gfx_v10_0_rlc_enable_srm` → `mmRLC_SRM_CNTL`), RLC clear-state buffer (`CSIB`), and safe-mode registers.
   - If GFXOFF is disabled (`!(pp_feature_mask & PP_GFXOFF_MASK)`), disables RLC-SMU handshake (`gfx_v10_0_rlc_smu_handshake_cntl(adev, false)`).
   - Under `AMDGPU_FW_LOAD_PSP` (the production path on APUs), PSP loads RLC/CP/SDMA/VCN ucode into TMR and executes `RLC autoload`; the driver enables `RLC_CNTL.RLC_ENABLE_F32 = 1` (50 µs settle).
3. **Classic CP GFX Ring (`num_me = 1`, `num_pipe_per_me = 2`, `num_queue_per_pipe = 2`):**
   - Unlike GFX12 (which dropped CE and runs RS64 PFP/ME), GFX10.3 runs **CE + PFP + ME** (32-bit F32 engines).
   - Graphics ring 0 is configured via MQD (`mmCP_GFX_MQD_BASE_ADDR_LO/HI`, `mmCP_RB_DOORBELL_CONTROL`) and unhalted via `mmCP_ME_CNTL` (`CE`/`PFP`/`ME` unhalt).
4. **KIQ (Kernel Interface Queue) & KCQ (Kernel Compute Queues) (`num_mec = 2`, `num_pipe_per_mec = 4`, `num_queue_per_pipe = 4`):**
   - `gfx_v10_0_cp_compute_enable()` halts/unhalts MEC1 & MEC2 via **`mmCP_MEC_CNTL_Sienna_Cichlid`** (note the `_Sienna_Cichlid` register offset suffix used for all `GC 10.3.x`!).
   - **`gfx_v10_0_kiq_setting()`** tells RLC which queue is KIQ by writing **`mmRLC_CP_SCHEDULERS_Sienna_Cichlid`**.
   - **KIQ** (`adev->gfx.kiq[0].ring`, polling fence, no scheduler) is brought up first via direct HQD programming, then used to map/unmap **KCQ compute rings** via PM4 `PACKET3_SET_RESOURCES` (`set_resources_size = 8`), `PACKET3_MAP_QUEUES` (`map_queues_size = 7`), `PACKET3_UNMAP_QUEUES` (`unmap_queues_size = 6`), and to perform **register read/write/wait (`PACKET3_WRITE_DATA` / `WAIT_REG_MEM`)** across GFXOFF boundaries.
   - **Critical GFXOFF interaction (`gmc_v10_0.c` `gmc_v10_0_flush_gpu_tlb`):** On bare-metal APUs with GFXOFF enabled, `gmc_v10_0_flush_gpu_tlb()` routes GPUVM TLB invalidation through **KIQ (`amdgpu_gmc_fw_reg_write_reg_wait`)** rather than direct MMIO, because direct MMIO register writes while GC is in GFXOFF can lose invalidation acks or hang!

### 3.2 APU PSP Bring-Up (`psp_v13_0.c`, `amdgpu_psp.c`)

On discrete Navi 44/48, Garnet must load PSP KDB/SYS_DRV/SOS firmware itself. On Raphael, Granite Ridge (`MP0 13.0.5`), and Mendocino (`MP0 13.0.8`), **AGESA / platform BIOS already boots PSP Secure OS (SOS) before OS handoff**:
- **Alive check (`psp_v13_0.c`):** Driver verifies SOS is already running by polling `regMP0_SMN_C2PMSG_81 != 0` (`psp_v13_0_wait_for_bootloader` / `psp_v13_0_is_sos_alive`). **SOS, KDB, and SYS_DRV are NEVER loaded by the OS driver on APUs.**
- **Flags (`amdgpu_psp.c` `psp_early_init`):** `psp->autoload_supported = true`, `psp->boot_time_tmr = false`.
- **Exact bring-up sequence (`amdgpu_psp.c` `psp_hw_start` / `psp_hw_init`):**
  1. `psp_ring_init(psp, PSP_RING_TYPE__KM)` + `psp_ring_create()` using MP0 mailbox registers `C2PMSG_64/67/69/70/71` to register the Kernel Mode (KM) command ring in VRAM/FB aperture.
  2. `psp_load_toc()` sends `GFX_CMD_ID_LOAD_TOC` with `psp_13_0_5_toc.bin` (or `psp_13_0_8_toc.bin`), receiving the required `tmr_size` back from PSP.
  3. Allocate naturally aligned **TMR (Trusted Memory Region)** BO in VRAM/carveout (`amdgpu_bo_create_kernel`) and submit `GFX_CMD_ID_SETUP_TMR` (`psp_tmr_load`).
  4. `psp_load_non_psp_fw()` submits `GFX_CMD_ID_LOAD_IP_FW` for each OS-owned IP firmware (`CE`, `PFP`, `ME`, `MEC1`, `MEC2`, `RLC`, `SDMA0`, `VCN`, optional `DMCUB`), **explicitly skipping SMU (`AMDGPU_UCODE_ID_SMC`)** on APUs.
  5. `psp_asd_initialize()` loads the Authenticated System Driver TA (from `ta.bin` v2 or `asd.bin`), followed by `psp_rl_load()` / autoload trigger (`GFX_CMD_ID_AUTOLOAD_RLC`) so PSP authenticates and starts RLC + CP + SDMA + VCN.

### 3.3 APU SMU Bring-Up (`smu_v13_0_5_ppt.c`, `yellow_carp_ppt.c`, `smu_v13_0.c`)

On all 610M variants, **SMU (MP1) firmware is embedded in platform BIOS/AGESA and already running at boot**. The OS driver NEVER loads an SMU binary, NEVER initializes a discrete PPTable, and NEVER invokes `EnableAllSmuFeatures` (DPM features are pre-enabled by AGESA).

However, **Raphael/Granite Ridge (`MP1 13.0.5`) and Mendocino (`MP1 13.0.8`) use DIFFERENT mailbox registers and PPT drivers**:

| SMU Aspect | Raphael / Granite Ridge (`MP1 13.0.5`) | Mendocino (`MP1 13.0.8`) |
| :--- | :--- | :--- |
| **Linux Driver File** | `drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0_5_ppt.c` | `drivers/gpu/drm/amd/pm/swsmu/smu13/yellow_carp_ppt.c` |
| **Mailbox Msg Reg** | `SOC15_REG_OFFSET(MP1, 0, mmMP1_C2PMSG_2)` (`0xbee142 + 0xb00000/4`) | `SOC15_REG_OFFSET(MP1, 0, mmMP1_SMN_C2PMSG_66)` (`smu_v13_0_init_msg_ctl`) |
| **Mailbox Resp Reg** | `SOC15_REG_OFFSET(MP1, 0, mmMP1_C2PMSG_33)` (`0xbee261 + 0xb00000/4`) | `SOC15_REG_OFFSET(MP1, 0, mmMP1_SMN_C2PMSG_90)` |
| **Mailbox Arg0 Reg** | `SOC15_REG_OFFSET(MP1, 0, mmMP1_C2PMSG_34)` (`0xbee262 + 0xb00000/4`) | `SOC15_REG_OFFSET(MP1, 0, mmMP1_SMN_C2PMSG_82)` |
| **GFXOFF Init** | Direct `AllowGfxOff` / `DisallowGfxOff` (no `EnableGfxOff` msg) | **Must send `SMU_MSG_EnableGfxOff` first** (`yellow_carp_post_smu_init`), then `AllowGfxOff`/`DisallowGfxOff` |
| **GFXOFF Status Reg** | Not hooked in `smu_v13_0_5_ppt_funcs` | `SMUIO` `regSMUIO_GFX_MISC_CNTL` (`0x00c5`, bits `[2:1]`: `0`=GFXOFF, `2`=ON) |
| **`DALNotPresent`** | **Not mapped** in `smu_v13_0_5_message_map` (not needed) | **Not mapped** in `yellow_carp_message_map` (not needed) |
| **VCN/JPEG Power** | `PowerUpVcn`/`PowerDownVcn`, `PowerUpJpeg`/`PowerDownJpeg` (param `0`) | `PowerUpVcn`/`PowerDownVcn`, `PowerUpJpeg`/`PowerDownJpeg` (param `0`) |
| **GPU Reset** | `GfxDeviceDriverReset` → **`AMD_RESET_METHOD_MODE2`** (`nv.c`) | `GfxDeviceDriverReset` → **`AMD_RESET_METHOD_MODE2`** (`nv.c`) |
| **Driver Unload** | `PrepareMp1ForUnload` | `PrepareMp1ForUnload` |
| **Clocks / Telemetry** | `SetDriverDramAddrHigh/Low` + `TransferTableSmu2Dram` (`SMU_METRICS`, `DPMCLOCKS`), `GetGfxclkFrequency` | Same (`SMU_METRICS`, `DPMCLOCKS`, `GetGfxclkFrequency`, `GetFclkFrequency`; UMD P-state `533/533/800 MHz`) |

**Minimal SMU sequence for headless compute + video:**
1. Verify MP1 alive (`TestMessage`, `GetSmuVersion`, `GetDriverIfVersion`).
2. Keep GFX awake during ring/KIQ init (`DisallowGfxOff`); on `MP1 13.0.8` send `EnableGfxOff` once post-init (`yellow_carp_post_smu_init`), then `AllowGfxOff` once KIQ TLB flush is active (or keep `DisallowGfxOff` initially during early macOS bring-up to eliminate GFXOFF race hazards!).
3. Gate VCN/JPEG power on demand via `PowerUpVcn`/`PowerUpJpeg` before touching VCN/JPEG registers, and `PowerDownVcn`/`PowerDownJpeg` on idle/teardown.
4. On hang recovery, issue `GfxDeviceDriverReset` (`MODE2`), NOT Mode1 or BACO (APUs share SoC power rails with CPU/DF and cannot do BACO).
5. On kext unload / sleep, send `PrepareMp1ForUnload`.

### 3.4 APU Memory Architecture (UMA Carveout + GTT + GMC 10.0)

Primary sources: `drivers/gpu/drm/amd/amdgpu/gmc_v10_0.c`, `amdgpu_gmc.c`, `amdgpu_vm.c`, `gfxhub_v2_1.c`, `mmhub_v2_3.c`.

1. **PCIe BAR Layout & No BAR Resize:**
   - **BAR0:** UMA VRAM carveout aperture (typically **512 MiB** BIOS default on AM5/laptops; BIOS-configurable from 64 MiB up to 2–16 GiB, or 0 MiB on some firmware). `gmc_v10_0_mc_init()` skips `amdgpu_device_resize_fb_bar()` whenever `adev->flags & AMD_IS_APU`.
   - **BAR2:** 64-bit Doorbell aperture (WC).
   - **BAR5:** 32-bit MMIO register aperture (UC).
   - **Bare-metal x86_64 `aper_base` subtlety (`gmc_v10_0.c` lines 673–685):**
     ```c
     adev->gmc.aper_base = pci_resource_start(adev->pdev, 0);
     adev->gmc.aper_size = pci_resource_len(adev->pdev, 0);
     #ifdef CONFIG_X86_64
     if ((adev->flags & AMD_IS_APU) && !amdgpu_passthrough(adev)) {
         adev->gmc.aper_base = adev->gfxhub.funcs->get_mc_fb_offset(adev);
         adev->gmc.aper_size = adev->gmc.real_vram_size;
     }
     #endif
     ```
     On bare-metal x86_64 APUs, the entire UMA carveout is CPU-accessible (`visible_vram_size = real_vram_size`), and its GPU MC base (`vram_base_offset`) is read from `mmGCMC_VM_FB_OFFSET << 24` (`gfxhub_v2_1_get_mc_fb_offset`). In macOS `IOPCIDevice`, CPU mapping still goes through BAR0 (`deviceMemoryWithIndex(0)`), while GPU internal MC/FB addressing uses `GCMC_VM_FB_OFFSET` (`fb_start`..`fb_end`).

2. **MC Apertures (`FB`, `GART`, `AGP`):**
   - **GART size (`gmc_v10_0_mc_init`):** `GC 10.3.6` and `GC 10.3.7` explicitly set **`SZ_1G` (1 GiB)** GART (vs 512 MiB on discrete Navi 2x) to accommodate scatter-gather scanout/system surfaces.
   - **VRAM / FB location:** `amdgpu_gmc_vram_location()` places `vram_start = fb_start = GCMC_VM_FB_OFFSET`.
   - **GART & AGP:** Placed in the largest non-overlapping holes in the 48-bit MC address space (`amdgpu_gmc_gart_location`, `amdgpu_gmc_agp_location`, 16 GiB aligned for AGP). `mall_size = 0`.

3. **GPUVM Page Tables, PTE Flags & DMA Constraints (`gmc_v10_0_sw_init`, `amdgpu_vm.c`):**
   - **VM Hubs:** Both `AMDGPU_GFXHUB(0)` (`gfxhub_v2_1_funcs`) and `AMDGPU_MMHUB0(0)` (`mmhub_v2_3_funcs`) are programmed identically for VMID 0 (kernel GART) and VMIDs 1–15 (per-client GPUVM).
   - **4-Level Page Tables:** `amdgpu_vm_adjust_size(adev, 256 * 1024, 9, 3, 48)` configures **48-bit GPU VA (256 TiB)**, **4 levels (`max_level = 3`)**, **9-bit (512-entry) page table blocks**, and **2 MiB (9-bit) PTE fragment size**.
   - **Physical Address & DMA Mask:**
     - `adev->gmc.pte_addr_mask = 0x0000FFFFFFFFF000ULL` (48-bit PA field in PTE).
     - **`dma_set_mask_and_coherent(adev->dev, DMA_BIT_MASK(44))`** — **44-bit DMA limit (16 TiB)**. On macOS x86_64, `IODMACommand` / `IOBufferMemoryDescriptor` allocations for GTT/page tables MUST enforce a 44-bit physical address mask (`0x00000FFFFFFFFFFFULL`) and respect `AppleVTD` (VT-d / AMD-Vi IOMMU) DMA addresses rather than raw physical addresses if IOMMU is active!
   - **APU PTE Bits (`gmc_v10_0.c` `gmc_v10_0_get_vm_pte`):**
     - Bit 0: `AMDGPU_PTE_VALID`
     - Bit 1: `AMDGPU_PTE_SYSTEM` (set for all GTT / system RAM pages)
     - Bit 2: `AMDGPU_PTE_SNOOPED` (enables CPU-cache coherency snoop across Infinity Fabric on x86_64 UMA!)
     - Bits `[50:48]`: `AMDGPU_PTE_MTYPE_NV10` (`MTYPE_NC` default, `MTYPE_WC`, `MTYPE_CC`, `MTYPE_UC` for `COHERENT`/`UNCACHED` BOs and GART).

4. **Impact of Small 512 MiB Carveout on Metal Unified Memory & Garnet Budgets:**
   - Because UMA carveout is physical host DRAM partitioned by AGESA, an APU GPU has **zero discrete GDDR** and accesses all host RAM over the same memory controller via GTT (`SYSTEM | SNOOPED`). Metal accordingly expects `MTLDevice.hasUnifiedMemory == YES` and a working set proportional to system RAM (e.g., ~50–75% of host RAM, matching Linux TTM's GTT pool = 50% of host RAM), NOT capped to the 512 MiB carveout.
   - **Concrete Garnet bottlenecks with a 512 MiB carveout (verified in local repo):**
     - `src/garnet-metal/core/gm_vk_device.c:53-68` (`gm_vk_derive_bar_policy`): fails closed to Small-BAR (`pol.full_bar = false`) whenever `bar0_bytes < (1ull << 30)` (1 GiB)! A 512 MiB APU carveout trips this guard even though 100% of BAR0 is CPU-visible.
     - `src/garnet-metal/core/gm_memory_pool.h:16-25`: `GM_POOL_RECYCLE_CAP_DEFAULT = 256 MiB`, `GM_POOL_RETIRE_BACKLOG_CAP = 512 MiB` — sized for 8–32 GiB dGPUs. Holding 256 MiB of idle recycled VRAM blocks would consume 50% of a 512 MiB carveout.
     - `src/garnet-metal/core/gm_memory_pool.c:1127-1158` (`gm_heap_plan_placement`): routes `MTLStorageModePrivate` strictly to `VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT` (never GTT). Unless RADV exposes a unified `DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT | HOST_CACHED` heap (or kernel BO creation allows `VRAM | GTT` fallback/spillover as Linux TTM does), large `Private` textures/heaps will OOM at 512 MiB.

### 3.5 APU VBIOS / ACPI `VFCT` & IP Discovery (Headless Requirements)

Primary sources: `drivers/gpu/drm/amd/amdgpu/amdgpu_discovery.c`, `amdgpu_bios.c`, `amdgpu_device.c`.

1. **IP Discovery (`amdgpu_discovery.c`):**
   - `amdgpu_discovery_get_tmr_info()` reads `vram_size = RREG32(mmRCC_CONFIG_MEMSIZE) << 20` (`mmRCC_CONFIG_MEMSIZE = 0xde3`).
   - When `vram_size > 0` (standard UMA carveout >= 64 MiB), IP Discovery lives at **`vram_size - 64 KiB`** (`DISCOVERY_TMR_OFFSET = 64 KiB`, `DISCOVERY_TMR_SIZE = 10 KiB`), read via `MM_INDEX`/`MM_DATA` or BAR0 VRAM access (`amdgpu_discovery_read_binary_from_mem`), identical in mechanism to discrete Navi 44/48.
   - When `vram_size == 0` (zero-carveout BIOS mode), Linux checks PSP scratch registers `mmDRIVER_SCRATCH_0/1/2` (`0x94..0x96`) or falls back to ACPI (`amdgpu_acpi_get_tmr_info`) and maps the discovery TMR from reserved system memory via `memremap(..., MEMREMAP_WC)`.

2. **AtomBIOS via ACPI `VFCT` (`amdgpu_bios.c`):**
   - APUs have **no PCI Expansion ROM BAR** (`amdgpu_soc15_read_bios_from_rom()` explicitly returns `false` when `adev->flags & AMD_IS_APU`).
   - `amdgpu_get_bios_apu()` checks sources in strict priority order:
     1. **`amdgpu_acpi_vfct_bios()`** — reads the UEFI ACPI **`VFCT`** table (`UEFI_ACPI_VFCT` → `GOP_VBIOS_CONTENT` / `VFCT_IMAGE_HEADER`), matching `VendorID`, `DeviceID`, `PCIBus` (upstream bridge's firmware secondary bus number), `PCIDevice`, and `PCIFunction`, then validates the `"ATOM"` signature at offset `bios[0x48..0x49] + 4`.
     2. `amdgpu_read_bios_from_vram()` (VRAM offset 0 shadow fallback).
     3. `amdgpu_read_bios()` / `amdgpu_read_platform_bios()`.

3. **Is AtomBIOS / `VFCT` Needed in Headless Mode?**
   - **In upstream Linux:** `amdgpu_device_ip_early_init()` (`amdgpu_device.c`) still requires `amdgpu_get_bios()` for `GC 10.3.6`/`10.3.7` even when `amdgpu.dc=0`, because `gmc_v10_0_sw_init()` calls `amdgpu_atomfirmware_get_integrated_system_info()` (for `vram_type`, `vram_width`, `vram_vendor`) and `amdgpu_atombios_init()` populates `clock.default_sclk`/`default_mclk` and `vbios_bootup_values`.
   - **Does it execute `atom_asic_init` (cold POST)?** `amdgpu_device_need_post()` (`amdgpu_device.c`) checks `amdgpu_atombios_scratch_need_asic_init()` and skips `atom_asic_init` whenever AGESA/UEFI has already POSTed the APU (which is always true on a booted x86_64 host).
   - **For Garnet headless macOS driver:** **Executing AtomBIOS command tables is NOT needed** for GFX/SDMA/VCN bring-up on a POSTed APU. Reading the ACPI `VFCT` table from `IOACPIPlatformExpert` (`ACPI Tables` dictionary property on macOS) is still a clean, low-cost optional way to read read-only AtomFirmware data tables (`integratedsysteminfo` for DDR5/LPDDR5 memory type & width), or Garnet can supply memory geometry via SMU/SMBIOS/safe defaults and skip `VFCT` entirely if absent.

### 3.6 VCN 3.1.1 / 3.1.2 Capabilities & Hardware Encode Status

Primary sources: `drivers/gpu/drm/amd/amdgpu/nv.c`, `vcn_v3_0.c`, `amdgpu_vcn.c`, AMD's official AMF wiki ([`GPUOpen-LibrariesAndSDKs/AMF/wiki/GPU-and-APU-HW-Features-and-Support`](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/wiki/GPU-and-APU-HW-Features-and-Support)).

- **Exact Linux Codec Tables (`nv.c` `nv_query_video_codecs()`):** Both `IP_VERSION(3, 1, 1)` (Mendocino / Rembrandt) and `IP_VERSION(3, 1, 2)` (Raphael / Granite Ridge) return **`yc_video_codecs_decode`** and **`sc_video_codecs_encode`**:
  - **Hardware Decode (`yc_video_codecs_decode_array`):**
    - **H.264 / AVC:** up to `4096×4096`, Level `5.2` (`52`)
    - **HEVC / H.265:** up to `8192×4352` (8K), Level `6.2` (`186`), 8-bit & 10-bit 4:2:0
    - **VP9:** up to `8192×4352` (8K), 8-bit & 10-bit
    - **AV1:** up to `8192×4352` (8K), 8-bit & 10-bit
    - **JPEG:** up to `16384×16384` (via `jpeg_v3_0_ip_block`)
    - *(Legacy MPEG-2, MPEG-4, and VC-1 decode are NOT supported on VCN 3.1.x.)*
  - **Hardware Encode (`sc_video_codecs_encode_array`):**
    - **H.264 / AVC:** up to `4096×4096`
    - **HEVC / H.265:** up to `8192×4352`
    - **AV1 Encode:** **NOT supported** (introduced in VCN 4.0 on RDNA 3).
- **Is Encode Enabled or Fused Off?**
  - **Architecturally enabled on BOTH Raphael (`164E` / `13C0`) and Mendocino (`1506`):** `vcn_v3_0_early_init()` sets `num_enc_rings = 2` for VCN `3.1.1` and `3.1.2` (only Navi 24 `3.0.33` sets `num_enc_rings = 0` / `bg_video_codecs_encode = {0, NULL}`).
  - AMD's official AMF Hardware Features table lists Raphael (`VCN 3.1`) and Granite Ridge (`VCN 3.x`) with **no "Decode only" restriction** (unlike Navi 24 `RX 63xx`, which is explicitly marked `Decode only`).
  - Linux `dmesg` / `vainfo` logs from both `1002:164E` and `1002:1506` show `[drm] VCN(0) decode is enabled in VM mode` AND `[drm] VCN(0) encode is enabled in VM mode` (`VAEntrypointEncSlice` present for H.264/HEVC).
  - **Runtime fusing guard (`amdgpu_vcn.c`):** A driver must still inspect IP discovery's `VCN_INFO` / `vcn_config` via `amdgpu_vcn_is_disabled_vcn()` (`VCN_BLOCK_ENCODE_DISABLE_MASK` / `VCN_BLOCK_DECODE_DISABLE_MASK`) in case an OEM/SKU fuses off encode on a specific part.
- **Ring Architecture Difference vs Garnet VCN 5.0:** VCN 3.1.x uses **separate `AMDGPU_RING_TYPE_VCN_DEC` (1 decode ring) + `AMDGPU_RING_TYPE_VCN_ENC` (2 encode rings)** (`using_unified_queue = false`) and VCN 3.x DPG pause (`AMD_PG_SUPPORT_VCN_DPG`), whereas Garnet's Navi 44/48 VCN 5.0 uses a single unified queue (`RDNA4N_CAP_VCN_UNIFIED`).

### 3.7 Skipping DCN 3.1.5 / 3.1.6 in Headless Mode

Primary sources: `amdgpu_discovery.c`, `smu_v13_0.c`, `smu_v13_0_5_ppt.c`, `yellow_carp_ppt.c`, `display/amdgpu_dm/amdgpu_dm.c`.

- **Clean Skip Path:** In Linux `amdgpu_discovery_set_display_ip_blocks()`, when `!amdgpu_device_has_dc_support(adev)` (e.g., `amdgpu.dc=0` or IP block mask omitting display), the `DM` / `DCN` IP block is not added and `dcn_3_1_5_dmcub.bin` / `dcn_3_1_6_dmcub.bin` is never loaded.
- **SMU / GFXOFF / VCN Independence:**
  - `smu_v13_0_notify_display_change()` sends `SMU_MSG_DALNotPresent` only when hooked by a discrete GPU's `ppt_funcs`; neither `smu_v13_0_5_ppt_funcs` nor `yellow_carp_ppt_funcs` hooks `.notify_display_change` or maps `DALNotPresent`.
  - GFX (KIQ/GFX/KCQ), SDMA, VCN/JPEG power gating (`PowerUpVcn`/`PowerUpJpeg`), and `AllowGfxOff`/`DisallowGfxOff` operate independently of DCN.
- **CRITICAL Hardware Caveat — Dangling UEFI GOP Display Pipe (`amdgpu_dm.c`):**
  - If the motherboard firmware initialized UEFI GOP scanout on the 610M (common on single-GPU headless systems or AM5 boards with iGPU set as primary before OS handoff), a DCN **OPTC timing generator and HUBP surface fetch** remain actively scanning out of the UMA carveout.
  - Upstream `amdgpu_dm` explicitly invokes `dc_disable_dangling_timing_generators()` during init/suspend to shut down GOP-leftover OTG/HUBP engines so DCN can power-gate and allow SoC S0i3/deep idle.
  - **Driver rule:** If DCN is completely skipped in a headless macOS driver, either (a) ensure BIOS primary display is the dGPU (so 610M GOP never activates) or (b) add a minimal read-only check / clean disable of active DCN OTG/HUBP (or reserve the GOP framebuffer range read by `gmc_v10_0_get_vbios_fb_size()` from `mmHUBP0_DCSURF_PRI_VIEWPORT_DIMENSION` / `mmHUBPREQ0_DCSURF_SURFACE_PITCH`) so GPU allocations never corrupt an actively scanning GOP buffer or block SoC idle.

---

## 4. Mesa RADV Darwin & `GarnetMetal` / `metal2vulkan` Readiness

### 4.1 Upstream Mesa RADV Support (Already Present in Garnet's Fork)

Garnet's Mesa fork (`InSnh-Gd/mesa`, branch `garnet-radv-darwin-v27-hardened`, pinned in `deps/deps.lock`) **already carries full upstream RDNA 2 `CHIP_RAPHAEL_MENDOCINO` (`GFX10_3`) support**:
- **Compiler (ACO):** Full `GFX10_3` / `gfx1036` Wave32/Wave64 shader compilation, `rt_ip_version = RT_1_1` (`image_bvh_intersect_ray`).
- **Vulkan 1.4 & Ray Tracing (`radv_physical_device.c`):** Full Vulkan 1.4 core, `VK_KHR_acceleration_structure`, `VK_KHR_ray_tracing_pipeline`, `VK_KHR_ray_query` (hardware BVH4 ray-box/ray-triangle intersection via the 2 Ray Accelerators), `VK_EXT_mesh_shader` (subject to `mec_fw_version >= 18` to avoid `has_taskmesh_indirect0_bug` in `ac_gpu_info.c`), `VK_EXT_graphics_pipeline_library`, `VK_EXT_descriptor_buffer`, `VK_EXT_shader_object`.
- **Vulkan Video (`radv_video.c`):** Supports VCN 3.1.x H.264/HEVC/VP9/AV1 decode and H.264/HEVC encode using split `AMD_IP_VCN_DEC` and `AMD_IP_VCN_ENC` rings.
- **APU Memory Heaps (`radv_physical_device.c`):** When `AMDGPU_IDS_FLAGS_FUSION` is set (`has_dedicated_vram = false`), RADV configures APU heaps (by default split between visible VRAM carveout and GTT, or a single unified `DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT | HOST_CACHED` heap when `enable_unified_heap_on_apu` / `radv_enable_unified_heap_on_apu` is enabled).
- **Power / Perf Quirks Already Handled (`ac_gpu_info.c`):**
  - `use_display_dcc_with_retile_blit = info->num_cu > 4` → automatically `false` on 2-CU 610M.
  - `discardable_allows_big_page = ... && info->has_dedicated_vram` → automatically `false` on APU.
  - **Canned real-silicon profile ALREADY IN TREE:** `src/amd/common/amdgpu_devices.c` already contains `.name = "raphael_mendocino"` (`0x164e`, rev `0xc1`, `AMDGPU_FAMILY_GC_10_3_6`)!

### 4.2 Required Changes in Garnet's Darwin Mesa Shim (`darwin/ac_darwin_drm.c`)

Direct inspection of [`InSnh-Gd/mesa/.../src/amd/common/darwin/ac_darwin_drm.c`](https://raw.githubusercontent.com/InSnh-Gd/mesa/garnet-radv-darwin-v27-hardened/src/amd/common/darwin/ac_darwin_drm.c) identifies **five exact GFX12 / single-GPU assumptions** that must be generalized for 610M:

1. **`acd_chips[]` chip whitelist:** Currently holds only `{"gfx1201", 0x0c0001, ...}` and `{"gfx1200", 0x0c0000, ...}`. Any `GC 10.3.6` (`0x0a0306`) or `GC 10.3.7` (`0x0a0307`) kext returns `-ENODEV` (`unsupported GC version`). Must add entries mapping `0x0a0306` and `0x0a0307` to the existing `"raphael_mendocino"` canned profile in `amdgpu_devices.c` (with live `chip_info` overrides for `device_id`, `pci_rev`, `family`, `ids_flags`, and `gb_addr_config`).
2. **Process-global `g_core` singleton:** `static struct acd_core *g_core;` binds one process to one `'GRNT'` kext connection. Multi-GPU coexistence (610M + RX 9060 XT) requires keying `acd_core` instances by `io_registry_entry_id` / PCI BDF and enumerating all matching `GarnetDriver` / `GarnetAccelerator` IORegistry services in `ac_darwin_kext.c`.
3. **VCN split-ring support:** `acd_info()` currently hardcodes `AMDGPU_INFO_HW_IP_COUNT` for `AMDGPU_HW_IP_VCN_DEC` to `0` and maps video exclusively to `AMDGPU_HW_IP_VCN_ENC` gated on `RDNA4N_CAP_VCN_UNIFIED` (`src/garnet/src/GarnetNativeABI.h:280`). VCN 3.1.x needs split `VCN_DEC` + `VCN_ENC` IP count/info and submission ring tags in `GarnetNativeABI.h` + `ac_darwin_drm.c`.
4. **VA PRT reservation & DRM minor:** `acd_core_init()` passes `AMDGPU_VA_MGR_RESERVE_HALF_VA_FOR_PRT` (commented `/* gfx12 */`) and checks `has_gfx12_dcc` to report DRM minor `60`. For GFX10.3, `RDNA4N_CAP_GFX12_DCC` will be `0` (already handled safely), and `ids_flags` must carry `AMDGPU_IDS_FLAGS_FUSION` (`0x1`) from `'GRNT'` `QUERYINFO`.
5. **Memory domain / APU heap sizing:** `acd_bo_cpu_map()` already sets `write_combine = (bo->placed_domain == AMDGPU_GEM_DOMAIN_VRAM)` (correct for UMA BAR0 WC vs GTT WB). `AMDGPU_INFO_MEMORY` / `VRAM_GTT` must report the real UMA carveout as `vram` and host-RAM-scaled GTT budget (e.g., 50% of host RAM) so RADV allocates out of GTT seamlessly when carveout is 512 MiB.

### 4.3 `GarnetMetal` (`src/garnet-metal/`), `GarnetOpenCL`, and `GarnetVT` / `MediaExtension` Audit

| Layer / File | GFX12 / dGPU-Specific vs Reusable on 610M (`GFX10_3`) | Action Needed |
| :--- | :--- | :--- |
| **`src/garnet-metal/core/gm_vk_device.c`** | **Mostly reusable:** Vulkan 1.3/1.4 extension & feature negotiation (`mesh`, `RT`, `DGC`, `GPL`, `coop_matrix`, `bfloat16`, `fp8`) is purely capability-driven via `vkGetPhysicalDeviceFeatures2`. **Blocker:** `gm_vk_derive_bar_policy()` (`L53-68`) forces Small-BAR whenever `bar0_bytes < 1 GiB`, tripping on 512 MiB UMA carveout. | Add APU / unified-memory branch to `gm_vk_derive_bar_policy()` so full-visible UMA carveout + GTT is not misclassified as discrete Small-BAR. |
| **`src/garnet-metal/core/gm_hotpath_dispatch.c`** | **GFX12-only:** `gm_hotpath_derive_gc_version()` (`L1-80`) hardcodes Navi 48 (`0x755x`) vs Navi 44 (`12.0.0`) for native GFX12 PM4 compute & WS2D bypasses. | Gate off native PM4 hotpath whenever `gc_major < 12` so GFX10.3 cleanly uses standard RADV Vulkan submission. |
| **`src/garnet-metal/core/gm_pipeline_core.c`** | **Safe fail-closed:** CoreML/MPS WMMA (`VK_KHR_cooperative_matrix`, `bfloat16`, `float8`) is gated on `feats.cooperative_matrix` — RDNA 2 lacks WMMA HW, so it disables automatically. | No code break; document that ML/WMMA & FSR4 ML frame-gen are unavailable on 610M (falls back to standard shader compute / FSR3). |
| **`src/garnet-metal/core/gm_gate_policy.c`** | **Metal 4 (`MTLGPUFamilyMetal4 = 5002`):** Enabled when `GARNET_METAL4 != 0` (`L275-278`) and requests Vulkan 1.4 (`L324-336`). Core Metal 4 command/shader APIs work over RADV Vulkan 1.4 on GFX10.3, minus ML tensor/WMMA ops. | Keep `MTLGPUFamilyMac2` / `Common3` / `Metal3` enabled; decide whether `Metal4` stays enabled minus WMMA/ML or opt-in on GFX10.3. |
| **`src/garnet-metal/core/gm_memory_pool.h/.c`** | **dGPU-sized caps & strict Private VRAM:** `GM_POOL_RECYCLE_CAP_DEFAULT = 256 MiB`, `GM_POOL_RETIRE_BACKLOG_CAP = 512 MiB`; `gm_heap_plan_placement()` (`L1127-1145`) forces `MTLStorageModePrivate` to `DEVICE_LOCAL`. | Scale slab/recycle caps down for small UMA carveouts (e.g., 16–32 MiB) and permit `Private` allocations to use cached/unified GTT when `hasUnifiedMemory == YES` or carveout is tight. |
| **`src/garnet-metal/core/gm_surface_display.c`** | **GFX12 DCC:** Uses GFX12 DCC format/sRGB partner logic for WindowServer `OPTIMAL` VRAM surfaces. | Not used in headless mode; must be bypassed on `gc_major < 12` if display/virtual-display is enabled. |
| **`src/garnet-metal/garnet_device.m`** | **Hardcoded dGPU identity (`L675-679`):** `isLowPower -> NO`, `hasUnifiedMemory -> NO`, `location -> MTLDeviceLocationSlot`. | Derive dynamically from IORegistry / `'GRNT'` `QUERYINFO` (`AMDGPU_IDS_FLAGS_FUSION`): return `isLowPower = YES`, `hasUnifiedMemory = YES`, `location = MTLDeviceLocationBuiltIn`, and system-RAM-based `recommendedMaxWorkingSetSize`. |
| **`src/garnet-metal/garnet_backend.m`** | **Process-global singletons:** `rdna4_headless()` uses `static dispatch_once_t`, and `RDNA4R` / `RDNA4P` are single global Vulkan/pool structs. | Move `RDNA4R`, `RDNA4P`, and headless state into per-`GarnetDevice` ivars keyed by `_acceleratorPort` / `_regId` for multi-GPU support. |
| **`src/garnet-opencl/garnet_cl_vk.c`** | **Mostly reusable:** Pure Vulkan compute backend. Only `probe_platform_max_clock_mhz()` (`L168-171`) calls `IOServiceGetMatchingService("GarnetDriver")` (first match only). | Match IORegistry service by PCI BDF (`VkPhysicalDevicePCIBusInfoPropertiesEXT`) when multiple Garnet GPUs are present. |
| **`src/garnet-vt/` & `src/garnet-media-ext/`** | **GFX12 / VCN 5.0 specific:** Uses `garnet_vcn5_*` unified queue ABI (`RDNA4N_CAP_VCN_UNIFIED`) and GFX12 ADDR3 JPEG 5.0 swizzle. | Needs a VCN 3.1.x split-ring (`VCN_DEC`/`VCN_ENC`) + GFX10.3 linear/ADDR2 surface backend to expose 610M hardware decode/encode to VideoToolbox / `MediaExtension` (`MEVideoDecoder`). |

---

## 5. macOS Headless GPU Mode & Multi-GPU Coexistence Architecture

### 5.1 Apple Metal / IOKit Headless Device Semantics

Verified against Apple Developer Documentation ([`MTLDevice.isHeadless`](https://developer.apple.com/documentation/metal/mtldevice/isheadless), [`MTLDevice.hasUnifiedMemory`](https://developer.apple.com/documentation/metal/mtldevice/hasunifiedmemory), [`MTLCopyAllDevices()`](https://developer.apple.com/documentation/metal/1433367-mtlcopyalldevices), [`Finding multiple GPUs on an Intel-based Mac`](https://developer.apple.com/documentation/metal/gpu_selection_in_macos/finding_multiple_gpus_on_an_intel-based_mac)) and macOS accelerator studies (`Helemen7/RedNavi/docs/M6_DISPLAY_ACCEL.md`):

- **`MTLCopyAllDevices()`** enumerates every `IOAccelerator`-backed GPU that publishes a valid `MetalPluginName` / `MetalPluginClassName` bundle, **including headless GPUs** (`isHeadless == YES`) and integrated GPUs (`isLowPower == YES`, `hasUnifiedMemory == YES`, `location == MTLDeviceLocationBuiltIn`).
- **`MTLCreateSystemDefaultDevice()`** prefers the display-driving GPU (or first non-headless device), falling back to a headless device only if no display GPU exists.
- **`MTLDevice.isHeadless`:** In Apple's `MTLIOAccelDevice`, `isHeadless` reflects bit 11 of `_configBits` (from `IOAccelDeviceGetConfig64` selector 2) or is overridden by the Metal plugin (`GarnetDevice` currently calls `rdna4_headless(_acceleratorPort)` at `src/garnet-metal/garnet_device.m:677`, which checks whether an active display/framebuffer is attached).

### 5.2 Case A — True Displayless Headless (No `IOFramebuffer` Published)

**Topology:** `Garnet.kext` (`GarnetDriver`) + `GarnetAccel.kext` (`GarnetAccelerator`) attach to the 610M `IOPCIDevice`. **No `IOFramebuffer` child is published**, and DCN 3.1.5/3.1.6 is never initialized.

- **Metal enumeration:** `MTLCopyAllDevices()` enumerates the 610M with `isHeadless == YES`, `isLowPower == YES`, `isRemovable == NO`, `hasUnifiedMemory == YES`, `location == MTLDeviceLocationBuiltIn`.
- **`WindowServer` / `CoreDisplay`:** Ignores the headless 610M for display presentation and desktop compositing; if a discrete display GPU (e.g., Garnet RX 9060 XT or Apple-native RX 6600/6800) is present, `WindowServer` composites solely on the display GPU.
- **Usable Workloads:**
  - **Metal compute & offscreen render** (apps calling `MTLCopyAllDevices()` and selecting the 610M, or headless compute/CLI tools).
  - **Vulkan (RADV Darwin)** via direct `'GRNT'` user-client connection.
  - **OpenCL (`GarnetOpenCL`)** via Vulkan compute.
  - **Video decode/encode (`MediaExtension` `MEVideoDecoder` / custom VideoToolbox / FFmpeg Vulkan Video):** Works completely headlessly once VCN 3.1.x split rings are exposed — Apple's `MEVideoDecoder` (`MediaExtension`, macOS 14+) decodes into `CVPixelBuffer` / `IOSurface` without needing an `IOFramebuffer`.
- **Garnet Boot Sequencer Requirement:** Currently, `src/garnet/src/GarnetBootSequencer.cpp` blocks readiness on `wait_primary_fb_peer()` (waiting for `AMDGarnetPrimaryFramebuffer`). For a headless device, `GarnetBootSequencer` MUST bypass the framebuffer peer wait and publish `GarnetAccelerator` / `'GRNT'` readiness immediately upon GFX + SDMA (+ optional VCN) init completion.

### 5.3 Case B — Headless Single-GPU macOS System (No Physical Monitor, VNC / Screen Sharing / Virtual Display)

**Problem:** On a system where the 610M is the **only GPU** and no physical monitor is connected (accessed over SSH + Screen Sharing / VNC), `WindowServer` (`SkyLight`) evaluates **`WSSystemCanCompositeWithMetal`** once during startup (`Helemen7/RedNavi/docs/M6_DISPLAY_ACCEL.md`):
- If every enumerated `MTLDevice` reports `isHeadless == YES` and no `IOFramebuffer` + `IOAccelDisplayPipe` exists, `WindowServer` falls back to **`CompositorSW`** (unaccelerated CPU compositing; sluggish VNC, broken transparency/CoreAnimation, no Metal-backed Screen Sharing).
- Furthermore, Apple's `SkyLight` / `CoreDisplay` enforces `UseIOPresentment()` class-name checks (requiring a vendor-prefixed framebuffer class name such as `AMD...` — which Garnet's `AMDGarnetPrimaryFramebuffer` already satisfies) and queries AGDC (`IOGraphicsControl` commands `0x921` link timing and `0x711` extended capability).

**Comparing the Two Virtual/Headless Display Strategies:**

1. **Kernel-Side Minimal Virtual/Dummy `IOFramebuffer` + `IOAccelDisplayPipe` (Recommended for Single-GPU Headless):**
   - Publish a single virtual `AMDGarnetVirtualFramebuffer` (no DCN hardware programming required!) exposing a fixed virtual mode list (e.g. 1920×1080@60, 2560×1440@60, 3840×2160@60) backed by an offscreen VRAM/GTT surface, paired with `IOAccelDisplayPipe` + minimal AGDC timing responses and **`isHeadless == NO`**.
   - **Why it wins:** Available **before `WindowServer` launches** at early boot (including FileVault/loginwindow and pre-login VNC/Screen Sharing), guarantees `WSSystemCanCompositeWithMetal` selects the **Metal compositor**, requires **zero DCN 3.1.5/3.1.6 hardware modesetting**, and eliminates physical HDMI dummy dongles.

2. **Userspace `CGVirtualDisplay` (`com.apple.VirtualDisplay`, e.g., DeskPad / BetterDisplay / [`PrimeLab-Foundation/VirtualDisplay`](https://raw.githubusercontent.com/PrimeLab-Foundation/VirtualDisplay/main/docs/platform/macos-virtual-display-apis.md)):**
   - Uses CoreGraphics' private `CGVirtualDisplay` / `CGVirtualDisplayDescriptor` / `CGVirtualDisplayMode` Objective-C APIs backed by WindowServer's `com.apple.VirtualDisplay` Mach service (same path as Sidecar / AirPlay Display).
   - **Limitations for single-GPU headless bootstrap:**
     - Requires `WindowServer` to **already be running** and a daemon/agent process to stay alive (killing the owning process destroys the virtual display).
     - Because `WSSystemCanCompositeWithMetal` runs at `WindowServer` startup *before* a user LaunchAgent creates a `CGVirtualDisplay`, **it is not guaranteed to flip an already-latched `CompositorSW` session into Metal compositing** if the sole GPU reported `isHeadless == YES` at boot (flagged for live macOS 15/26 verification in §6).
   - **Where `CGVirtualDisplay` fits well:** Adding extra virtual monitors dynamically *after* Metal compositing is already active (either via a primary physical display or the kernel virtual `IOFramebuffer`).

### 5.4 Case C — Multi-GPU Coexistence & Open-Source Landscape

#### 1. Apple Stock Driver Conflict Check (`AMDRadeonX6000*`)
- Verified via `acidanthera/WhateverGreen`, `ChefKissInc/NootedRed`, and `winkleplex10-bit/MetalGPUDrivers`: Apple's built-in `AMDRadeonX6000.kext` and `AMDRadeonX6000Framebuffer.kext` match **only discrete Navi 10/12/14/21/23 PCI IDs** (`0x731x`, `0x734x`, `0x736x`, `0x73Ax`, `0x73Bx`, `0x73Dx`, `0x73Ex`, `0x73Fx`).
- **Apple's shipped kexts NEVER match `1002:164E`, `1002:13C0`, or `1002:1506`.** Therefore, a 610M driven by Garnet can coexist cleanly alongside an Apple-native discrete RX 6600 / RX 6800 / RX 6900 XT (which uses `AMDRadeonX6000*`) with zero PCI match collision, provided `Garnet.kext`'s `Info.plist` matches only explicit target PCI IDs (`IOPCIMatch` for `0x164E1002`, `0x13C01002`, `0x15061002`, plus Navi 44/48).

#### 2. Garnet Single-GPU Singletons Blocking Coexistence (610M + Navi 44/48)
To run a **610M iGPU (headless) + RX 9060 XT / 9070 XT dGPU (display)** simultaneously under Garnet, the following **seven concrete singletons** verified in the Garnet codebase must be refactored to per-device instances (keyed by `IOPCIDevice*` / `registryID`):

1. **`src/garnet/src/amd/amdgpu_asic.cpp`:** Global `static const amdgpu_asic_profile *g_current` → must become a field inside each per-GPU `amdgpu_device` / `GarnetDriver` instance.
2. **`src/garnet/src/GarnetBootSequencer.cpp`:** Global `gSeq`, `gActiveCap`, and mandatory `wait_primary_fb_peer()` → must be per-`GarnetDriver` instance, with a headless mode flag skipping framebuffer peer wait.
3. **`src/garnet/src/GarnetDriverCore.cpp`:** Global `gReadyDriver` / `primary_driver_unlocked()` / `garnet_driver_service_retained()` → must map per-instance (e.g., sibling lookup via parent `IOPCIDevice` property / `callPlatformFunction` instead of global pointer).
4. **`src/garnet-accel/src/GarnetAccel.cpp`:** Explicit single-GPU comment `// Global latched runtime state (single-GPU AuxKC shell)` holding global `gOps`, `gCtx`, `gGateState` → must move onto `GarnetAccelerator` instance ivars (per-provider `callPlatformFunction(GARNET_METAL_FN_SYMBOL)` already targets the sibling `GarnetDriver` on the same `IOPCIDevice`!).
5. **`InSnh-Gd/mesa` `src/amd/common/darwin/ac_darwin_drm.c`:** Global `static struct acd_core *g_core` → must become a table of `acd_core` instances keyed by IORegistry entry ID / PCI BDF, exposing multiple `VkPhysicalDevice`s in `vkEnumeratePhysicalDevices()`.
6. **`src/garnet-metal/garnet_backend.m` & `garnet_device.m`:** Global `RDNA4R`, `RDNA4P`, and `dispatch_once` in `rdna4_headless()` → must become per-`GarnetDevice` instance state bound to `_acceleratorPort` / `_regId`, and `gm_vk_device_open()` (`gm_vk_device.c:696-697`) must match the `VkPhysicalDevice` corresponding to `_acceleratorPort`'s PCI BDF instead of blindly taking `pd_cnt = 1` (the first Vulkan device)!
7. **`src/garnet-opencl/garnet_cl_vk.c`:** `probe_platform_max_clock_mhz()` (`L168-171`) queries the first `"GarnetDriver"` / `"GarnetAccelerator"` service → must match by PCI BDF.

#### 3. Status of Existing Open-Source macOS RDNA 2 APU Efforts
- **`ChefKissInc/NootedRed` ([`github.com/ChefKissInc/NootedRed`](https://github.com/ChefKissInc/NootedRed)):**
  - **Archived read-only on Nov 15, 2026.**
  - Matches **only GCN 5 / Vega APUs** (`0x15DD1002`, `0x15D81002`, `0x15E71002`, `0x164C1002`, `0x16381002`, `0x16361002` in `NootedRed/Personalities/com.apple.kext.AMDRadeonX6000Framebuffer.xml`), by binary-patching Apple's `AMDRadeonX5000` (Vega) + `AMDRadeonX6000Framebuffer`.
  - **Never supported RDNA 2 APUs:** Issue [#409](https://github.com/ChefKissInc/NootedRed/issues/409) (*"Will there eventually be support for the AMD Radeon 610m iGPU?"*, Ryzen 3 7320U) was closed as duplicate of `#92` with no implementation.
- **`ChefKissInc/NootRX` ([`chefkiss.dev/applehax/nootrx/`](https://chefkiss.dev/applehax/nootrx/)):** Patches Apple's `AMDRadeonX6000` strictly for **discrete** Navi 21/22/23 (and planned Navi 24 dGPU); does not handle APU PSP/SMU/UMA/VFCT bring-up.
- **`winkleplex10-bit/MetalGPUDrivers` (`ihv/amd-rdna2-igpu`):** Experimental open-source skeleton targeting `1002:164E` (Ryzen 9 7950X3D) — only at BAR map + VFCT parser + unaccelerated GOP-wrap stage (R3–R6 compute/Metal/acceleration not started).
- **Conclusion:** Because Apple never shipped an RDNA 2 APU in any Intel Mac (no APU PSP/SMU/UMA/DCN 3.1.5+ code exists in `AMDRadeonX6000`), a **clean-room Garnet-style native driver (kernel IP init + `'GRNT'` ABI + Mesa RADV Darwin + `GarnetMetal`)** is the only viable path to full Metal, Vulkan, OpenCL, and VCN hardware acceleration on Radeon 610M.

---

## 6. Open Technical Uncertainties / Needs Live Hardware Probing

The following items cannot be proven from static upstream source alone and must be probed on live `1002:164E` (Raphael), `1002:13C0` (Granite Ridge), and `1002:1506` (Mendocino) hardware:

1. **Exact Secondary IP Discovery Versions & `gc_info` Table Minor Version per Variant:**
   - Dump `/sys/bus/pci/devices/<BDF>/ip_discovery/die/0/` (or raw 10 KiB discovery blob at `VRAM_SIZE - 64 KiB`) on `164E`, `13C0`, and `1506` to record exact major.minor.rev for `MMHUB`, `ATHUB`, `HDP`, `OSSSYS`, `NBIO`, `SMUIO`, `JPEG`, `DF`, `THM`, and `gc_info.header.version_major.version_minor` (`1.1` vs `1.2`).
2. **Mendocino (`1002:1506`) & Granite Ridge (`1002:13C0`) Exact Die Geometry & VCN Harvest Bits:**
   - Mesa's `amdgpu_devices.c` capture is specifically `1002:164E` rev `0xC1` (`num_rb_pipes = 1`, `num_tcc_blocks = 2`, `GB_ADDR_CONFIG = 0x00000042`). Probe `DRM_AMDGPU_INFO_DEV_INFO` and `VCN_INFO` on live `1002:1506` (LPDDR5 64-bit) and `1002:13C0` to verify `num_rb_pipes`, `num_tcc_blocks`, `GB_ADDR_CONFIG`, `pci_rev` ranges, and confirm `VCN_BLOCK_ENCODE_DISABLE_MASK` is `0` across retail SKUs.
3. **macOS x86_64 `AppleVTD` (IOMMU) + 44-bit DMA Mask + BAR0 / `GCMC_VM_FB_OFFSET` Translation:**
   - Verify on a real AM5 / Ryzen 7020 macOS OpenCore boot whether `IODMACommand` with a 44-bit mask (`0x00000FFFFFFFFFFFULL`) produces valid GPUVM `SYSTEM | SNOOPED` DMA addresses under both `DisableIoMapper=true` and `AppleVTD` enabled, and confirm whether `mmGCMC_VM_FB_OFFSET << 24` matches `IOPCIDevice` BAR0 physical base or requires an offset translation for CPU vs GPU views of UMA carveout.
4. **macOS ACPI `VFCT` Accessibility & Zero-Carveout Behavior:**
   - Verify whether `IOACPIPlatformExpert`'s `ACPI Tables` dictionary exposes the `VFCT` table cleanly on AM5/laptop firmware (including when OpenCore/UEFI boots with a dGPU as primary display, where some BIOSes omit the iGPU `VFCT` entry unless "iGPU Multi-Monitor" is enabled in BIOS), and test BIOS 512 MiB vs "Auto" (0 MiB / minimal) UMA carveout modes.
5. **Dangling UEFI GOP OPTC / HUBP Behavior When Skipping DCN:**
   - Measure on live AM5 hardware (both with iGPU primary and dGPU primary in BIOS) whether skipping DCN 3.1.5 initialization leaves an active OPTC/HUBP reading from UMA offset 0, and verify whether disabling `OTG_MASTER_ENABLE` or reserving `gmc_v10_0_get_vbios_fb_size()` is needed for clean GFXOFF and sleep/wake.
6. **`CGVirtualDisplay` vs `WSSystemCanCompositeWithMetal` on Sole Headless GPU (macOS 15 / 26):**
   - Empirically verify on macOS 15 (Sequoia) and macOS 26 (Tahoe) whether launching a `CGVirtualDisplay` daemon on a single-GPU host whose sole `MTLDevice` reports `isHeadless == YES` can transition `WindowServer` out of `CompositorSW`, or if a kernel-side virtual `IOFramebuffer` + `IOAccelDisplayPipe` (`isHeadless == NO` at boot) is strictly required for Metal-accelerated Screen Sharing / VNC.
7. **Garnet `GarnetAccel` AuxKC Multi-Instance Matching:**
   - Verify on macOS 15/26 AuxKC loading that two `IOPCIDevice`s (e.g., `1002:164E` iGPU + `1002:7590` RX 9060 XT) each spawn independent `GarnetDriver` + `GarnetAccelerator` instances with distinct `registryID`s, clean `callPlatformFunction(GARNET_METAL_FN_SYMBOL)` sibling isolation, and correct per-device `VkPhysicalDevice` binding inside `GarnetMetal.bundle`.

---

## Primary Source Index

- **Linux Kernel (`torvalds/linux`, `master`):**
  - `Documentation/gpu/amdgpu/apu-asic-info-table.csv`
  - `include/uapi/drm/amdgpu_drm.h`
  - `drivers/gpu/drm/amd/include/discovery.h`
  - `drivers/gpu/drm/amd/amdgpu/{amdgpu_drv.c,amdgpu_discovery.c,amdgpu_bios.c,amdgpu_device.c,amdgpu_ucode.c,amdgpu_gmc.c,amdgpu_vm.c,amdgpu_psp.c,amdgpu_vcn.c,amdgpu_kms.c,nv.c,gmc_v10_0.c,gfx_v10_0.c,psp_v13_0.c,sdma_v5_2.c,vcn_v3_0.c}`
  - `drivers/gpu/drm/amd/pm/swsmu/smu13/{smu_v13_0.c,smu_v13_0_5_ppt.c,yellow_carp_ppt.c}`
  - `drivers/gpu/drm/amd/display/amdgpu_dm/{amdgpu_dm.c,amdgpu_dm_dmub.h}`
- **Firmware & PCI Databases:**
  - `linux-firmware/amdgpu/` (`gc_10_3_{6,7}_*`, `psp_13_0_{5,8}_*`, `sdma_5_2_{6,7}`, `vcn_3_1_2`, `yellow_carp_vcn`, `dcn_3_1_{5,6}_dmcub`)
  - `openbsd/src/sys/dev/pci/drm/amd/amdgpu/amdgpu_devlist.h`
  - `libdrm/data/amdgpu.ids` (`android.googlesource.com/platform/external/libdrm/+/refs/heads/main/data/amdgpu.ids`)
  - `drmdb.emersion.fr/devices?driver=amdgpu`
- **LLVM & Mesa (`InSnh-Gd/mesa`, branch `garnet-radv-darwin-v27-hardened`):**
  - `https://llvm.org/docs/AMDGPUUsage.html`
  - `src/amd/common/{amd_family.h,amd_family.c,ac_gpu_info.c,amdgpu_devices.c,meson.build,darwin/ac_darwin_drm.c}`
  - `src/amd/vulkan/{radv_physical_device.c,radv_video.c,winsys/amdgpu/radv_amdgpu_winsys.c}`
- **AMD AMF Official Docs:**
  - `github.com/GPUOpen-LibrariesAndSDKs/AMF/wiki/GPU-and-APU-HW-Features-and-Support`
- **Apple & macOS Primary Driver References:**
  - Apple Developer Documentation (`MTLDevice.isHeadless`, `MTLDevice.hasUnifiedMemory`, `MTLCopyAllDevices`, `MEVideoDecoder`)
  - `github.com/ChefKissInc/NootedRed` (`Personalities/com.apple.kext.AMDRadeonX6000Framebuffer.xml`, `X6000FB.cpp`, `Kexts.cpp`, Issue `#409`)
  - `github.com/acidanthera/WhateverGreen` (`Manual/FAQ.Chart.md`, `Manual/FAQ.Radeon.en.md`)
  - `github.com/Helemen7/RedNavi` (`docs/M6_DISPLAY_ACCEL.md`, `docs/M5_MESA_BUILD.md`)
  - `github.com/PrimeLab-Foundation/VirtualDisplay` (`docs/platform/macos-virtual-display-apis.md`)
  - `github.com/winkleplex10-bit/MetalGPUDrivers` (`ihv/amd-rdna2-igpu/README.md`)
- **Garnet Reference Codebase (sibling Garnet RDNA 4 repository):**
  - `src/garnet/src/{GarnetBootSequencer.cpp,GarnetDriverCore.cpp,GarnetMetalOps.h,GarnetNativeABI.h,amd/amdgpu_asic.cpp,amd/amdgpu_init.cpp}`
  - `src/garnet-accel/src/GarnetAccel.cpp`
  - `src/garnet-metal/{garnet_backend.m,garnet_device.m,core/gm_vk_device.c,core/gm_memory_pool.h,core/gm_memory_pool.c,core/gm_gate_policy.c,core/gm_hotpath_dispatch.c}`
  - `src/garnet-opencl/garnet_cl_vk.c`
  - `src/garnet-media-ext/README.md`
