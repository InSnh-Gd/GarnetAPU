# GarnetAPU

[English](README.md) | 简体中文

GarnetAPU 是面向 x86_64 OpenCore macOS 26 的开源 AMD Radeon 610M（RDNA 2）核显图形、显示、计算与视频驱动。它以单个 BootKC `Lilu.kext` 插件（`GarnetAPU.kext`）加可选 AV1/VP9 `MediaExtension` 的形式交付，不改动 `/Library/Extensions`。

> [!WARNING]
> GarnetAPU 直接操作显卡硬件，且**尚未完成实体机验证**（当前延后，作为发布阻塞项记录在 [docs/testing.md](docs/testing.md)）。系统版本不匹配、主板 BIOS 差异或构建异常，都可能导致死机、重启，或输出黑屏、花屏。试用前请务必在 OpenCore 中保留可用的 `-gapuoff` 兜底启动项，仅在可随时恢复的独立测试机上使用并自担风险，详见 [LICENSE](LICENSE)。

## 支持的显卡

| 核显型号 | PCI 设备 ID | 架构与 IP 配置 | 当前状态 |
| --- | --- | --- | --- |
| Radeon 610M（Raphael / Dragon Range） | `1002:164E` | `GC 10.3.6`（`gfx1036`）、`PSP 13.0.5`、`SMU 13.0.5`、`SDMA 5.2.6`、`VCN 3.1.2`、`DCN 3.1.5` | 主目标，尚未实机验证 |
| Radeon 610M（Granite Ridge / Fire Range） | `1002:13C0` | `GC 10.3.6`（`gfx1036`）、`PSP 13.0.5`、`SMU 13.0.5`、`SDMA 5.2.6`、`VCN 3.1.2`、`DCN 3.1.5` | 主目标，尚未实机验证 |
| Radeon 610M（Mendocino 7020 移动平台） | `1002:1506` | `GC 10.3.7`（`gfx1036`）、`PSP 13.0.8`、`SMU 13.0.8`、`SDMA 5.2.7`、`VCN 3.1.1`、`DCN 3.1.6` | 实验性支持，尚未实机验证 |

固件集合（`gc_10_3_6` 与 `gc_10_3_7`）在构建时按 [deps/firmware.lock.json](deps/firmware.lock.json) 中锁定的 SHA-256 从上游 `linux-firmware` 拉取，开启 `EMBED_FW=1` 后原样内嵌进 `GarnetAPU.kext`。VBIOS 在开机时直接从 ACPI `VFCT` 表自动提取（若 OpenCore 已通过 `DeviceProperties` 提供 `ATY,bin_image`，则会保留该覆盖项）。离线内核集合与用户态 ABI 审计基线为 x86_64 macOS 26.7.2 Tahoe（`25G332`）；动态 ABI 探测与 [tools/kc-audit.py](tools/kc-audit.py) 同时兼顾 macOS 15 Sequoia。

## 核心功能

默认构建的 `GarnetAPU.kext` 安装后即启用以下能力，正常开机不需要额外启动参数。

| 模块 | 默认启用内容 |
| --- | --- |
| 安装与安全 | 单一 BootKC 驱动 `EFI/OC/Kexts/GarnetAPU.kext`，不在 `/Library/Extensions` 写入任何文件，也不静态导入 `IOGraphicsFamily` 或 `IONDRVSupport`。支持完整 SIP（`0x00000000`）、SSV 密封、原版 AMFI（原生或 `AMFIAnchor`）与 `SecureBootModel=Default`，同时兼容低 SIP 环境下与 NullMoth v3.2 共存。内置 60 秒自定义 GUID NVRAM 启动看门狗（正常开机不写 NVRAM）、ESP-UUID 回退，以及安全模式（`-x`）与恢复环境（`root-dmg`）自动绕过。 |
| Metal 3、OpenGL、OpenCL 与 MPS | 将 Radeon 610M 接入苹果 x86_64 `AMDRadeonX6000` 图形栈，严格按设备实例绑定 `164E`/`13C0`/`1506`（不干扰同机其他显卡）。支持开机自动提取 ACPI `VFCT` VBIOS，通过无锁 `_cs_validate_range`/`_cs_validate_page` 在 `AMDRadeonX6000MTLDriver`、`AMDRadeonX6000GLDriver` 与 `AMDRadeonVADriver2` 中统一对齐 `HwlComputePipeBankXor = 0`，并向系统和 Metal 暴露 `MTLDevice.isLowPower = YES` 与 `AAPL,slot-name = "Built In"`。 |
| APU IP 引擎与电源管理 | 原生 PSP `13.0.5`/`13.0.8` 走 `cgsSvcs` GPU-MC 分配（始终跳过 `DMCUB` 以保留 UEFI GOP 固件）；原生 SMU `13.0.5`/`13.0.8` 实现全部 21 个 `_smu_hw_init` 回调、支持 `TransferTableSmu2Dram` 遥测并默认透传 `AllowGfxOff`；内置 44-bit DMA IH 5.2 硬件中断控制器（读取 MMIO `IH_RB_WPTR` 并执行 `clflush`）、单 SDMA 通道映射、黄金寄存器重放（`GB_ADDR_CONFIG`、`GL2C_ADDR_MATCH_MASK`、MMHUB ADM）以及 S3 睡眠唤醒联动（`-gapunopm` 可关闭）。 |
| 共享系统内存与 `vtrim` | 复用 `AMDRadeonX6000` 原生双池显存分配器：固件、GPUVM 页表与显示扫描缓冲保留在低端 BIOS UMA（`+0x68`），高端不可见显存（`+0x70`）按需从 44-bit DDR5 系统内存分配并映射（`PTE_SYSTEM \| PTE_SNOOPED`，`-gapunogtt` 可关闭）。配合异步 `vtrim` 孤立映射回收（默认阈值 `gapuvtrim=3072` MiB，通过 `acceleratorLock()`、`getPrepareCount() == 0` 与 `AMDAccelVidMemory::free()` 同步生命周期）。 |
| 无头与虚拟显示 | 在 `GarnetAPU.kext` 内部托管一跳延迟绑定显示栈 `AMDGarnetAPUBootDisplayController` -> `AMDGarnetAPUFramebuffer`（含精简 AGDC 响应）。`gapumode=auto` 下，检测到有效独显时自动进入 Mode 1（`headless`，静默残留的 UEFI GOP）；单核显或独显关闭时自动进入 Mode 2（`vfb`，登录界面前即拉起最高 4K@120Hz HiDPI 的 Metal 3 虚拟显示器，不写 DCN 寄存器）。 |
| 硬件视频编解码 | 基于苹果原生签名的 `AMDRadeonVADriver2` / `AppleGVA` 在 VCN `3.1.2`/`3.1.1` 上提供 H.264 与 HEVC（8/10-bit）硬解、硬编以及 HEIC/QuickLook，包含 MMHUB `2.3`/`2.4` 寄存器重映射、`debug.gapu_vcnboost` 频率提速（空闲 3 秒回落）、独立编码开关（`gapuvcnenc=0`）与异常时自动撤销 `IOGVA*` 能力。同时提供 `AMDGarnetAPUVcnUserClient`（受 `GapuVcn3::lockVcn()` 串行保护的 RBC 保存/切换/恢复）支撑 AV1/VP9 MediaExtension。 |
| 多显卡共存 | 与 Garnet RDNA 4 同处完整 SIP 环境（PCI ID 与看门狗互斥，`gapugva=auto` 自动让位给 Garnet VCN 5.0，Garnet 关闭或看门狗触发后自动接管为 Mode 2 `vfb`）；与 NullMoth v3.2 NVIDIA RTX 在低 SIP 下共存（`nmhybrid=1..4` 未加 `-nmgopfboff` 时自动保持未伪装状态让位给 `NMGopFB`，加 `-nmgopfboff` 可收回 610M 控制权，NullMoth 关闭或触发启动保护时自动接管）。 |
| 命令行工具与离线审计 | 纯 Bash 3.2 的 `tools/install.sh`、`tools/watchdog.sh` 与 `tools/probe-collect.sh`；离线审计工具 `tools/audit-kext.py`（检查 6 字节 PIC 跳板安全、零 SysKC 静态导入及 Lilu `< 3072 B` 跳板池预算）与 `tools/kc-audit.py`；原生 Objective-C 探测程序（`mtl_probe`、`gl_probe`、`vcn_probe`）。 |

## 可选与实验性功能

以下组件和开关默认关闭或处于实验阶段，按需启用。

| 类别 | 入口或开关 | 说明 |
| --- | --- | --- |
| Mode 3 物理显示输出 | `gapumode=display` | 按需开启 DCN `3.1.5`/`3.1.6` 物理输出（接管 GOP 链路、HUBP/DPP 缩放、DMCUB Inbox1 `SET_PIXEL_CLOCK` 切模、AUX/DDC EDID、IH 5.2 硬件 VBL 与热插拔、10-bit 夜览 Gamma LUT、eDP PWM 背光）。未检测到物理显示器时自动安全回退到 `vfb` 或 `headless`。 |
| 高级 DCN 3.1 路径 | `gapudcnadv=1` | 在 Mode 3 基础上按需开启 DSC 1.2a、HDMI 2.1 FRL、DP 1.4 冷链路训练与 HDAU Azalia ELD。 |
| AV1 / VP9 MediaExtension | `src/mediaext/`、`make -C src/mediaext register` | 完整 SIP 兼容的 `GarnetAPU.app` 与 `GarnetAPUVideoDecoder.appex`，通过 `AMDGarnetAPUVcnUserClient` 实现 AV1（8/10-bit）与 VP9 硬件解码（`-gapunomediaext` 可关闭内核桥接）。 |
| 动态 VM 用户态补丁 | `gapuumd=vm` | 按需改用延迟 `newUserClient` + 动态 Mach-O `__TEXT` 扫描 + `vm_map_write_user`，替代默认的 `_cs_validate_range`/`_cs_validate_page` 路径。 |
| 只读硬件探测 | `-gapuprobe`、`tools/probe-collect.sh` | 不挂载任何苹果内核钩子、不写 MMIO 或 NVRAM，仅把 PCI、BAR、UMA、IP Discovery、ACPI `VFCT` 与 GOP 状态发布到 `GapuProbe,*`。 |
| 点亮排障回退开关 | `gapupsp=apple`、`gapunogfxoff=1`、`gapuvcnenc=0`、`gapudcc=0` | 分别用于 A/B 切换苹果兼容 PSP 路径、禁用 GFXOFF、独立关闭 VCN 硬编以及关闭非扫描输出 DCC。 |

## 已知限制

实体机验证目前尚未开始（`UNTESTED / RELEASE-BLOCKING`）。Raphael（`1002:164E`）、Granite Ridge（`1002:13C0`）、Mendocino（`1002:1506`）以及 macOS 15 Sequoia 目前仅通过了离线宿主测试、模拟硬件点亮、Darwin kext 编译与 `25G332` 内核缓存审计。实体机恢复测试时请按 [docs/testing.md](docs/testing.md) 中的分阶段清单逐项核验。

RDNA 3 与 RDNA 3.5 核显（`760M`、`780M`、`890M`）不在支持范围内，因为苹果原生的 `AMDRadeonX6000` 驱动栈最高只到 RDNA 2（`gfx10.3`）。受限于 PSP 13 对 TA 签名的校验，不支持 FairPlay 2.x/3.x/4.x 硬件 DRM。原生 Vulkan 1.4 与 Metal 4 不在支持范围内（x86_64 苹果图形栈上限为 Metal 3）。

当 610M 与苹果原生支持的 Navi 21/23 独立显卡同时启用时，两者共享 `AMDRadeonX6000` 用户态库；GarnetAPU 检测到原生 Navi 21/23 PCI ID（`73A*`/`73B*`/`73E*`/`73F*`）后会自动拒绝全局 `_cs_validate_range` 补丁，避免破坏独显纹理平铺。

## 安装指南

> [!IMPORTANT]
> 仅支持运行 macOS 26.x 的 x86_64 OpenCore 物理机，且需要 `Lilu.kext` 1.7.2 或更高版本（旧版 Lilu 需额外传 `-lilubetaall`）。请在 BIOS 中开启核显并分配至少 512 MiB UMA 显存；运行 `tools/install.sh` 前先手动挂载 EFI 分区，并务必在 OpenCore 保留带 `-gapuoff` 的兜底启动项。

> [!NOTE]
> 多显卡共存要点：搭配 **Garnet RDNA 4** 时保持完整 SIP（`0x00000000`），将 `GarnetAPU.kext` 放在 `Kernel -> Add` 中的 `Lilu.kext`、`AMFIAnchor.kext`、`GarnetAnchorInjector.kext`、`Garnet.kext`、`GarnetAccel.kext` 之后。搭配 **NullMoth v3.2**（低 SIP `0x0A43`）时，`GarnetAPU.kext` 仅放在 `EFI/OC/Kexts/` 且不依赖 `IONDRVSupport`；开启 `nmhybrid=1..4` 且未传 `-nmgopfboff` 时，GarnetAPU 会自动保持未伪装状态让位给 `NMGopFB`（传 `-nmgopfboff` 可收回 610M 控制权）。不要同时安装 `NMXGPU.kext`。详见 [docs/coexistence.md](docs/coexistence.md)。

> [!WARNING]
> 安装任何 macOS 系统更新（包括小版本更新）之前，请先添加 `-gapuoff` 或使用 `tools/install.sh --restore` 还原 EFI 配置。系统更新会重建内核集合，升级后建议先用 `tools/audit-kext.py` 审计新内核缓存再重新启用。

### 工作模式对比

| 模式 | 启动参数 | SIP 状态 | 行为说明 |
| --- | --- | --- | --- |
| Mode 1（`headless`） | `gapumode=auto`（存在有效独显）或 `gapumode=headless` | Full SIP（`0x00000000`）或 NullMoth 低 SIP | 无显示协处理器（`isHeadless=YES`、`isLowPower=YES`，静默残留 UEFI GOP，不创建帧缓冲） |
| Mode 2（`vfb`） | `gapumode=auto`（单核显或独显已关闭）或 `gapumode=vfb` | Full SIP（`0x00000000`） | 登录界面前即就绪的 Metal 3 虚拟显示（1080p/1440p/4K HiDPI 60/120 Hz，定时器 VBL，不写 DCN 寄存器） |
| Mode 3（`display`，按需开启） | `gapumode=display` | Full SIP（`0x00000000`） | 直接驱动 DCN `3.1.5`/`3.1.6` 物理显示器（HDMI/DP/eDP）；未检测到物理显示器时安全回退到 `vfb` 或 `headless` |

### 1. 拉取固件并编译 `GarnetAPU.kext`

先下载通过 SHA-256 校验的微码并编译内嵌固件的 `GarnetAPU.kext`（详见[从源码构建](#从源码构建)与 [docs/building.md](docs/building.md)）：

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6"
make -C src/plugin EMBED_FW=1
```

### 2. 先做一次只读硬件探测（`-gapuprobe`）

挂载 EFI 分区后，先预览改动，再以只读探测模式启动一次，确认硬件寄存器、IP Discovery 与 ACPI `VFCT` 正常读取：

```sh
bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe" --dry-run
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe"
```

重启进入系统后采集诊断包：

```sh
bash tools/probe-collect.sh
```

### 3. 正式安装到 EFI 并验证

1. 去掉 `-gapuprobe` 写入 EFI（首次点亮请参考 [docs/testing.md](docs/testing.md) 中的分阶段最小排障参数）：

   ```sh
   sudo bash tools/install.sh --install-efi --esp /Volumes/EFI
   ```

   `tools/install.sh` 会把原有配置备份为 `EFI/OC/config.plist.garnetapu-pre`，按正确顺序写入 `Kernel -> Add`，并安装 `/Library/Application Support/GarnetAPU/watchdog.sh` 与 `org.garnetapu.watchdog` 守护进程（不触碰 Garnet 或 NullMoth 的任何备份路径）。

2. 重启后检查驱动运行状态与安全状态：

   ```sh
   sysctl debug.gapu_status
   bash tools/install.sh --verify-full-sip
   bash tools/watchdog.sh --status
   ```

3. 可选：写入 `com.apple.AppleGVA` AMD 硬件默认项（用户态，完整 SIP 兼容），并编译注册 AV1/VP9 `MediaExtension`：

   ```sh
   sudo bash tools/install.sh --apply-gva-defaults
   make -C src/mediaext register
   ```

### 排障、卸载与恢复

| 场景 | 命令行或引导操作 |
| --- | --- |
| 单次开机绕过 GarnetAPU | 在 OpenCore `boot-args` 中加入 `-gapuoff`（以安全模式 `-x` 或恢复环境启动也会自动绕过）。 |
| 查看实时运行状态 | 运行 `sysctl debug.gapu_status` 及 `log show --last 5m --predicate 'eventMessage CONTAINS "GarnetAPU" OR eventMessage CONTAINS "gapu"'`。 |
| 调节 VCN 频率提速策略 | `sudo sysctl debug.gapu_vcnboost=1`（`0` 关闭、`1` 自动并在空闲 3 秒后回落、`2` 常驻提速）。 |
| 收集只读硬件信息包 | 使用 `-gapuprobe` 启动并运行 `bash tools/probe-collect.sh`。 |
| 查看或重置 60 秒看门狗 | 连续两次未满 60 秒即重启时（自定义 GUID NVRAM `47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog` 计数 `>= 2`），下次开机会在挂钩前自动休眠。可用 `-gapunowatchdog` 单次跳过，或执行 `sudo bash tools/watchdog.sh --disarm` 复位。 |
| 卸载并还原 EFI | 运行 `sudo bash tools/install.sh --restore --esp /Volumes/EFI`，还原 `EFI/OC/config.plist.garnetapu-pre` 并清理 GarnetAPU 文件与看门狗，不影响 Garnet 或 NullMoth。 |

## 从源码构建

本仓库不保存二进制微码、苹果内核集合或外部 SDK 源码。编译 `GarnetAPU.kext` 前请准备以下依赖：

| 依赖项 | 来源 / 版本 | 用途 |
| --- | --- | --- |
| `MacKernelSDK` | [Acidanthera MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)（BSD-3-Clause） | 编译 `GarnetAPU.kext` 时通过 `MKSDK` 指定 |
| `Lilu` | [Acidanthera Lilu](https://github.com/acidanthera/Lilu)（BSD-3-Clause，1.7.2+） | 提供头文件与 `Lilu/Library/plugin_start.cpp`（`LILU_DIR`） |
| `linux-firmware` | [deps/firmware.lock.json](deps/firmware.lock.json) 锁定标签 `20261124` | 由 `tools/fetch-firmware.sh` 拉取并校验 `gc_10_3_6` / `gc_10_3_7` 微码到 `build/fw/` |
| 目标 macOS 26.x 内核集合 | `BootKernelExtensions.kc` / `SystemKernelExtensions.kc` | 可选，供 `tools/audit-kext.py` 与 `tools/kc-audit.py` 做离线钩子、PIC 与符号审计 |

宿主单元测试、模拟硬件点亮测试以及 20,000 轮解析器模糊测试在 Linux 和 macOS 上均可直接运行，不需要苹果 SDK 或固件：

```sh
make CC=gcc test
make CC=clang test
make CC=clang fuzz
```

快速编译 `GarnetAPU.kext` 并运行离线内核缓存审计（支持 macOS Xcode CLT 本机编译，或在 Linux 上使用 `clang` 与 cctools `ld64` 交叉编译；详见 [docs/building.md](docs/building.md) 与 [third_party/README.md](third_party/README.md)）：

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6"
make -C src/plugin EMBED_FW=1
make audit-kext KC_DIR=/path/to/kc/dir
```

在 macOS 上编译原生探测程序（`mtl_probe`、`gl_probe`、`vcn_probe`）与可选 AV1/VP9 `MediaExtension`：

```sh
make probes
make -C src/mediaext
```

### 目录结构

| 路径 | 说明 |
| --- | --- |
| `src/common/` | 共享 C11 核心：ASIC 表、ACPI `VFCT`/ATOM、模式/共存/看门狗策略、IP Discovery 归一化、PSP 13、SMU 13、IH 5.2、DCN 3.1/DMCUB/EDID、VCN 3 RDECODE、AV1/VP9 码流解析器与 Mach-O 扫描器 |
| `src/plugin/` | `GarnetAPU.kext`（BootKC Lilu 插件：PCI 所有权、模式策略、VFCT、符号解析器、固件仓库、`hw_ip/`、`power/`、`mem/`、`vcn/`、`display/` 延迟绑定显示栈与 DCN 3.1、`umd/`、`probe/`） |
| `src/mediaext/` | 可选的 `GarnetAPU.app` 宿主应用与 `GarnetAPUVideoDecoder.appex`（AV1/VP9 `MediaExtension`） |
| `tests/` | ASan/UBSan 单元测试（`test_common.c`）、模拟 MMIO/SMN/GPU-MC 点亮仿真器（`test_sim_bringup.c`）与解析器模糊测试（`fuzz_parsers.c`） |
| `deps/firmware.lock.json` | 锁定的 `linux-firmware` 下载路径、文件大小与 SHA-256 校验值 |
| `third_party/` | `MacKernelSDK`、`Lilu` 及 AMD 微码重分发说明 |
| `tools/` | `audit-kext.py`、`kc-audit.py`、`check-hygiene.sh`、`fetch-firmware.sh`、`gen-fw-asm.sh`、`install.sh`、`watchdog.sh`、`probe-collect.sh`、`audit-userspace-macos.sh` 及 `probes/` |
| `docs/` | [文档索引](docs/README.md)、架构、配置、共存、编译、实体机验证清单与 Tahoe ABI 记录 |

## 架构与运行时开关

```text
  Metal 3 / OpenGL / OpenCL / MPS / VideoToolbox / Safari / WindowServer
         │                                               │
         ▼                                               ▼
  AMDRadeonX6000MTLDriver / GLDriver /        GarnetAPUVideoDecoder.appex
  AMDRadeonVADriver2（pipeBankXor=0）         （AV1/VP9 MediaExtension）
         │                                               │
         ▼                                               ▼ IOUserClient（vcnLock）
  Apple AMDRadeonX6000 / HWServices / HWLibs   AMDGarnetAPUBootDisplayController
  （Navi 23 模板，替换 APU IP 与微码）           └── AMDGarnetAPUFramebuffer（一跳延迟绑定）
         ▲                                               ▲
         └───────────────┬───────────────────────────────┘
                         │  routeMultipleLong（6B PIC 安全）+ BootKC IOService
                  GarnetAPU.kext（EFI/OC/Kexts/，0 SysKC 静态导入）
                         │
                  Lilu.kext（1.7.2+）-> OpenCore BootKC
```

`GarnetAPU.kext` 只绑定原始 `1002:164E`、`1002:13C0` 与 `1002:1506` PCI 设备，在开机阶段从 ACPI `VFCT` 提取 VBIOS，在 `_create_discovery_tbl` 中归一化 IP Discovery 版本，由原生 PSP 13、SMU 13 和 IH 5.2 引擎完成硬件初始化，并重放 APU 黄金寄存器与 MMHUB `2.3`/`2.4` 映射。显存管理将固件、页表与显示扫描保留在低端 BIOS UMA 中，把大块用户态显存按需映射到 44-bit DDR5 系统内存并由异步 `vtrim` 回收；VCN `3.1.x` 的所有硬件访问在 `AMDRadeonX6000` 与 `AMDGarnetAPUVcnUserClient` 之间统一串行化。

显示栈方面，`AMDGarnetAPUBootDisplayController` 以 `IOProbeScore = 30000`（`IOMatchCategory = IOFramebuffer`，承载 AGDC）直接挂在 `IOPCIDevice` 上；待 `SystemKernelExtensions.kc` 加载 `IOGraphicsFamily` 后，再通过 `LateMetaClass` 与克隆的 `IOFramebuffer` 虚表动态合成一跳子节点 `AMDGarnetAPUFramebuffer`。无头、虚拟显示和按需物理 DCN `3.1.5`/`3.1.6` 三种模式共用同一个 BootKC 二进制。

### 启动参数与 sysctl

正常使用无需添加任何 `gapu*` 启动参数，下表仅用于切换模式、排障或开启按需功能。

| 分类 | 参数与 sysctl |
| --- | --- |
| 应急与功能关闭开关 | `-gapuoff`（完全禁用 GarnetAPU）、`-gapunowatchdog`（忽略已触发的看门狗）、`-gapunobootkcfb`（关闭延迟绑定 BootKC 帧缓冲）、`-gapunoih`（关闭 IH 5.2 硬件中断控制器）、`-gapunopm`（关闭 S3 电源管理联动）、`-gapunogtt`（关闭共享内存 Mechanism B）、`-gapunovtrim`（关闭异步 `vtrim`）、`-gapunoumd`（关闭用户态 `HwlComputePipeBankXor` 补丁）、`-gapunovcn`（关闭 VCN 并撤销 `IOGVA*`）、`-gapunostamppoll`（关闭 1 ms VCN 完成轮询）、`-gapunomediaext`（关闭 `AMDGarnetAPUVcnUserClient`）、`gapuvcnenc=0`（仅关闭 VCN 硬件编码，保留解码）、`gapudcc=0`（关闭非扫描输出 DCC） |
| 模式、排障与按需开关 | `-gapuprobe`（只读硬件探测）、`gapumode=auto\|headless\|vfb\|display`（工作模式；`display` 按需开启 Mode 3）、`gapugva=auto\|prefer\|off`（`AppleGVA` 仲裁）、`gapupsp=apple`（回退苹果兼容 PSP 钩子）、`gapunogfxoff=1` 或 `-gapunogfxoff`（强制关闭 SMU `AllowGfxOff`）、`gapuvtrim=<MB>`（`vtrim` 阈值，默认 `3072`，最小 `256`）、`gapuumd=cs\|vm`（用户态补丁后端）、`gapudcnadv=1`（开启 Mode 3 DSC/FRL/DP-LT/HDAU）、`gapuwatchdog-eager=1`（每次开机都启用看门狗） |
| 运行时 sysctl | `debug.gapu_status`（只读状态摘要：驱动、PSP、GFXOFF、HWLibs、帧缓冲、VCN、共享内存与用户态补丁计数）、`debug.gapu_vcnboost=0\|1\|2`（VCN 提速模式：`0` 关闭、`1` 自动 3 秒回落、`2` 常驻） |

更多文档：[docs/README.md](docs/README.md)、[docs/architecture.md](docs/architecture.md)、[docs/configuration.md](docs/configuration.md)、[docs/coexistence.md](docs/coexistence.md)、[docs/building.md](docs/building.md)、[docs/testing.md](docs/testing.md)、[docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md)、[CONTRIBUTING.md](CONTRIBUTING.md)。

## 致谢与许可证

GarnetAPU 源码采用 [MIT 许可证](LICENSE)发布。本仓库不包含 AMD 闭源微码或苹果二进制文件；构建脚本按 [deps/firmware.lock.json](deps/firmware.lock.json) 从上游 `linux-firmware` 拉取并校验微码，在 `EMBED_FW=1` 构建时将 AMD 的 `LICENSE.amdgpu` 原样打包至 `GarnetAPU.kext/Contents/Resources/`。外部编译 SDK（`MacKernelSDK` 与 `Lilu`，BSD-3-Clause）按 [third_party/README.md](third_party/README.md) 单独获取。

硬件寄存器偏移、通信结构体与协议定义参考了上游 MIT 许可的 Linux `amdgpu` 与 Mesa 头文件。AMD 与 Apple 均未赞助或背书 GarnetAPU。
