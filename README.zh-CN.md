# GarnetAPU

[English](README.md) | 简体中文

GarnetAPU 是面向 x86_64 OpenCore macOS 26 的 AMD Radeon 610M（RDNA 2）核显驱动，涵盖图形、显示、计算与视频编解码。驱动本体是一个 BootKC `Lilu.kext` 插件（`GarnetAPU.kext`），另带一个可选的 AV1/VP9 `MediaExtension`。

> [!WARNING]
> GarnetAPU 直接操作显卡硬件，目前仅通过离线编译与内核缓存检查，**尚未在真机上测试**（待测清单见 [docs/testing.md](docs/testing.md)）。系统版本不匹配、主板 BIOS 差异或构建异常，都可能导致死机、重启、黑屏或花屏。试用前请先在 OpenCore 保留带 `-gapuoff` 的启动项，只在可随时恢复的测试机上使用并自担风险，详见 [LICENSE](LICENSE)。

## 支持的显卡

| 核显型号 | PCI 设备 ID | IP 配置 | 当前状态 |
| --- | --- | --- | --- |
| Radeon 610M（Raphael / Dragon Range） | `1002:164E` | `GC 10.3.6`、`PSP 13.0.5`、`SMU 13.0.5`、`SDMA 5.2.6`、`VCN 3.1.2`、`DCN 3.1.5` | 主目标，未实机验证 |
| Radeon 610M（Granite Ridge / Fire Range） | `1002:13C0` | `GC 10.3.6`、`PSP 13.0.5`、`SMU 13.0.5`、`SDMA 5.2.6`、`VCN 3.1.2`、`DCN 3.1.5` | 主目标，未实机验证 |
| Radeon 610M（Mendocino 7020 移动平台） | `1002:1506` | `GC 10.3.7`、`PSP 13.0.8`、`SMU 13.0.8`、`SDMA 5.2.7`、`VCN 3.1.1`、`DCN 3.1.6` | 实验性，未实机验证 |

构建时按 [deps/firmware.lock.json](deps/firmware.lock.json) 从 `linux-firmware` 拉取并校验微码（`gc_10_3_6` 与 `gc_10_3_7`），设置 `EMBED_FW=1` 后编入 `GarnetAPU.kext`。开机时自动从 ACPI `VFCT` 表读取核显 VBIOS；若 OpenCore 已通过 `DeviceProperties` 注入 `ATY,bin_image`，则优先保留注入项。离线内核缓存与用户态核验基于 x86_64 macOS 26.7.2（`25G332`），动态探测与 [tools/kc-audit.py](tools/kc-audit.py) 也兼容 macOS 15 Sequoia。

## 核心功能

默认安装后会开启以下功能，正常开机无需额外启动参数。

| 模块 | 默认启用内容 |
| --- | --- |
| 安装与安全 | 单个 `EFI/OC/Kexts/GarnetAPU.kext`，不静态依赖 `IOGraphicsFamily` 或 `IONDRVSupport`。支持完整 SIP（`0x00000000`）、SSV 密封、原版 AMFI（原生或 `AMFIAnchor`）和 `SecureBootModel=Default`，也兼容低 SIP 下的 NullMoth v3.2。自带 60 秒启动看门狗（正常开机不写 NVRAM），安全模式（`-x`）与恢复模式自动绕过。 |
| 图形与计算 | 接入苹果原生 `AMDRadeonX6000` 图形栈，支持 Metal 3、OpenGL、OpenCL 和 MPS。只绑定原始 `164E`/`13C0`/`1506` 设备，不影响同机独显；自动对齐 Metal、OpenGL、VA 驱动的纹理平铺方式，并在系统和 Metal 中报告内建低功耗显卡（`isLowPower=YES`、`AAPL,slot-name="Built In"`）。 |
| 硬件 IP 与电源 | 内置 PSP `13.0.5`/`13.0.8` 加载（保留 UEFI GOP 的 DMCUB 固件不重载）、SMU `13.0.5`/`13.0.8` 电源与频率管理（默认透传 `AllowGfxOff`）、IH 5.2 硬件中断控制器、单 SDMA 通道映射、重置后黄金寄存器重放，以及 S3 睡眠唤醒联动。 |
| 共享系统内存 | 固件、页表和显示扫描留在低端 BIOS UMA，大块显存按需分配到 44-bit DDR5 系统内存，打破 512 MiB BIOS UMA 上限；超过阈值（默认 3072 MiB）时后台异步回收闲置映射（`vtrim`）。 |
| 无头与虚拟显示 | 在 `GarnetAPU.kext` 内运行时延迟绑定 `IOFramebuffer` 与精简 AGDC。默认 `gapumode=auto`：同机有其他有效显示显卡时进入无头模式（`headless`，并关闭 UEFI GOP 遗留扫描）；单核显或独显关闭时进入虚拟显示模式（`vfb`，登录界面前拉起最高 4K@120Hz HiDPI 虚拟屏，不写 DCN 寄存器）。 |
| 硬件视频编解码 | 通过苹果原生 `AMDRadeonVADriver2` / `AppleGVA` 在 VCN `3.1.2`/`3.1.1` 上支持 H.264 与 HEVC（8/10-bit）硬解、硬编及 HEIC/QuickLook，带 VCN 频率提速（空闲 3 秒回落）和独立硬编开关。同时开放内核 VCN 接口，供可选的 AV1/VP9 `MediaExtension` 使用。 |
| 多显卡共存 | 完整 SIP 下与 Garnet RDNA 4 共存，默认将 `AppleGVA` 让给 Garnet VCN 5.0，Garnet 关闭或看门狗触发后自动接管为 `vfb`。低 SIP 下与 NullMoth v3.2 共存，`nmhybrid=1..4` 未加 `-nmgopfboff` 时保持原始设备 ID 让位给 `NMGopFB`，加 `-nmgopfboff` 后收回 610M 控制权。 |
| 脚本与核验工具 | 纯 Bash 3.2 编写的 `install.sh`、`watchdog.sh`、`probe-collect.sh`，离线内核缓存与钩子审计脚本 `audit-kext.py`、`kc-audit.py`，以及 Metal / OpenGL / VideoToolbox 探测程序。 |

## 可选与实验性功能

| 类别 | 入口或参数 | 说明 |
| --- | --- | --- |
| 物理显示输出（Mode 3） | `gapumode=display` | 驱动 DCN `3.1.5`/`3.1.6` 物理接口（HDMI、DP、混合本 eDP 背光、DMCUB 切模、EDID、IH 5.2 VBL 与热插拔、10-bit 夜览 Gamma LUT）。未检测到显示器时退回 `vfb` 或 `headless`。 |
| DCN 3.1 扩展功能 | `gapudcnadv=1` | 在 Mode 3 上启用 DSC 1.2a、HDMI 2.1 FRL、DP 1.4 冷链路训练与 HDAU 音频 ELD。 |
| AV1 / VP9 MediaExtension | `src/mediaext/`、`make -C src/mediaext register` | 编译并注册 `GarnetAPU.app` 与 `GarnetAPUVideoDecoder.appex`，通过 VCN 硬解 AV1（8/10-bit）和 VP9（`-gapunomediaext` 可关闭内核通道）。 |
| 动态 VM 用户态补丁 | `gapuumd=vm` | 改用 `vm_map_write_user` 动态扫描修补用户态驱动，替代默认的代码签名校验回调路径。 |
| 只读硬件探测 | `-gapuprobe`、`tools/probe-collect.sh` | 不挂载苹果内核钩子、不写 MMIO 或 NVRAM，仅读取并导出 PCI、BAR、UMA、IP Discovery、ACPI `VFCT` 和 GOP 状态。 |
| 排障回退开关 | `gapupsp=apple`、`gapunogfxoff=1`、`gapuvcnenc=0`、`gapudcc=0` | 分别用于切回苹果兼容 PSP 钩子、关闭 GFXOFF、单独关闭 VCN 硬编、关闭非扫描 DCC。 |

## 已知限制

所有目标硬件（Raphael `1002:164E`、Granite Ridge `1002:13C0`、Mendocino `1002:1506`）及 macOS 15 Sequoia 目前都尚未上真机测试，只通过了宿主单元测试、模拟硬件点亮、Darwin kext 编译与 `25G332` 内核缓存检查。真机验证顺序见 [docs/testing.md](docs/testing.md)。

苹果 x86_64 `AMDRadeonX6000` 驱动栈最高只支持 RDNA 2，因此不支持 RDNA 3 / 3.5 核显（`760M`、`780M`、`890M`）。PSP 13 会拒绝 Navi 23 的 TA 签名，不支持 FairPlay 硬件 DRM。图形 API 上限为苹果 x86_64 Metal 3，不提供原生 Vulkan 1.4 或 Metal 4。

如果同机插有苹果原生支持的 Navi 21/23 独显，两张卡共用同一套 `AMDRadeonX6000` 用户态库。GarnetAPU 检测到原生 Navi 21/23 设备 ID（`73A*`/`73B*`/`73E*`/`73F*`）后会自动跳过全局用户态平铺补丁，避免影响独显画面。

## 安装指南

> [!IMPORTANT]
> 仅适用于运行 macOS 26.x 的 x86_64 OpenCore 物理机，需要 `Lilu.kext` 1.7.2 或更高版本（旧版 Lilu 需额外加 `-lilubetaall`）。请在主板 BIOS 开启核显并分配至少 512 MiB UMA 显存；执行 `tools/install.sh` 前先挂载 EFI 分区，并在 OpenCore 保留带 `-gapuoff` 的启动项。

> [!NOTE]
> 多显卡配置要点：搭配 Garnet RDNA 4 时保持完整 SIP（`0x00000000`），将 `GarnetAPU.kext` 放在 `Lilu`、`AMFIAnchor`、`GarnetAnchorInjector`、`Garnet`、`GarnetAccel` 之后。搭配 NullMoth v3.2（低 SIP `0x0A43`）时，`GarnetAPU.kext` 放 `EFI/OC/Kexts/` 即可；若启用 `nmhybrid=1..4` 且想让 GarnetAPU 接管 610M，需附加 `-nmgopfboff`。不要同时安装 `NMXGPU.kext`。详见 [docs/coexistence.md](docs/coexistence.md)。

> [!WARNING]
> 安装任何 macOS 系统更新（包括小版本更新）前，请先加 `-gapuoff` 或运行 `tools/install.sh --restore` 还原 EFI。系统更新会重建内核集合，升级后应先用 `tools/audit-kext.py` 核对新内核缓存再重新启用。

### 工作模式

| 模式 | 启动参数 | 适用场景 |
| --- | --- | --- |
| Mode 1（`headless`） | `gapumode=auto`（有其他有效独显）或 `gapumode=headless` | 无显示协处理器，关闭 UEFI GOP 遗留扫描，不创建帧缓冲 |
| Mode 2（`vfb`） | `gapumode=auto`（单核显或独显关闭）或 `gapumode=vfb` | 无显示器虚拟输出（1080p/1440p/4K HiDPI 60/120 Hz，不写 DCN 寄存器） |
| Mode 3（`display`） | `gapumode=display` | 物理 DCN 显示输出（HDMI/DP/eDP），未接显示器时自动退回 `vfb` 或 `headless` |

### 1. 准备 `GarnetAPU.kext`

直接解压预发布包，或按下面步骤从源码编译（详见 [docs/building.md](docs/building.md)）：

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6 gc_10_3_7"
make -C src/plugin EMBED_FW=1
```

### 2. 先跑一次只读硬件探测（`-gapuprobe`）

挂载 EFI 分区，先用 `--dry-run` 预览改动，再以只读探测模式开机一次，确认硬件寄存器和 ACPI `VFCT` 读取正常：

```sh
bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe" --dry-run
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe"
```

重启后采集探测信息：

```sh
bash tools/probe-collect.sh
```

### 3. 安装并检查状态

1. 去掉 `-gapuprobe` 写入 EFI（首次真机点亮请按 [docs/testing.md](docs/testing.md) 的分阶段参数逐步放开）：

   ```sh
   sudo bash tools/install.sh --install-efi --esp /Volumes/EFI
   ```

   安装脚本会备份原配置到 `EFI/OC/config.plist.garnetapu-pre`，按顺序写入 `Kernel -> Add`，并安装 `/Library/Application Support/GarnetAPU/watchdog.sh` 和 `org.garnetapu.watchdog` 守护进程，不触碰 Garnet 或 NullMoth 的备份文件。

2. 重启后查看状态：

   ```sh
   sysctl debug.gapu_status
   bash tools/install.sh --verify-full-sip
   bash tools/watchdog.sh --status
   ```

3. 可选：写入 `com.apple.AppleGVA` AMD 硬件默认项，或在本机编译注册 AV1/VP9 `MediaExtension`：

   ```sh
   sudo bash tools/install.sh --apply-gva-defaults
   make -C src/mediaext register
   ```

### 排障、卸载与恢复

| 场景 | 操作 |
| --- | --- |
| 单次开机禁用驱动 | 在 OpenCore `boot-args` 加 `-gapuoff`；安全模式（`-x`）和恢复模式会自动绕过。 |
| 查看运行状态与日志 | `sysctl debug.gapu_status`；`log show --last 5m --predicate 'eventMessage CONTAINS "GarnetAPU" OR eventMessage CONTAINS "gapu"'`。 |
| 调整 VCN 提速 | `sudo sysctl debug.gapu_vcnboost=1`（`0` 关闭、`1` 自动 3 秒回落、`2` 常驻）。 |
| 重置 60 秒看门狗 | 连续两次开机未满 60 秒即重启后，驱动会在下次开机前自动休眠。单次忽略可加 `-gapunowatchdog`，手动复位执行 `sudo bash tools/watchdog.sh --disarm`。 |
| 卸载并还原 EFI | `sudo bash tools/install.sh --restore --esp /Volumes/EFI`（还原 `config.plist.garnetapu-pre`，清除 GarnetAPU 文件和看门狗）。 |

## 从源码构建

仓库不保存 AMD 微码、苹果内核集合和外部 SDK。编译 `GarnetAPU.kext` 前需准备：

| 依赖项 | 来源 / 版本 | 用途 |
| --- | --- | --- |
| `MacKernelSDK` | [Acidanthera MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)（BSD-3-Clause） | 编译 `GarnetAPU.kext`（`MKSDK`） |
| `Lilu` | [Acidanthera Lilu](https://github.com/acidanthera/Lilu)（BSD-3-Clause，1.7.2+） | 头文件与 `Lilu/Library/plugin_start.cpp`（`LILU_DIR`） |
| `linux-firmware` | [deps/firmware.lock.json](deps/firmware.lock.json) 锁定标签 `20261124` | 由 `tools/fetch-firmware.sh` 拉取校验至 `build/fw/` |
| macOS 26.x 内核集合 | `BootKernelExtensions.kc` / `SystemKernelExtensions.kc` | 可选，供 `audit-kext.py` 与 `kc-audit.py` 做离线核验 |

宿主单元测试、模拟硬件点亮和 20,000 轮模糊测试无需苹果 SDK 或固件，Linux 和 macOS 都能直接运行：

```sh
make CC=gcc test
make CC=clang test
make CC=clang fuzz
```

编译 `GarnetAPU.kext` 并运行离线核验（支持 macOS 原生编译或 Linux 下 `clang` + cctools `ld64` 交叉编译，详见 [docs/building.md](docs/building.md) 和 [third_party/README.md](third_party/README.md)）：

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6 gc_10_3_7"
make -C src/plugin EMBED_FW=1
make audit-kext KC_DIR=/path/to/kc/dir
```

在 macOS 上编译探测程序与可选 `MediaExtension`：

```sh
make probes
make -C src/mediaext
```

### 目录结构

| 路径 | 说明 |
| --- | --- |
| `src/common/` | 跨平台 C11 核心（ASIC 表、ACPI `VFCT`/ATOM、模式与看门狗策略、IP Discovery、PSP 13、SMU 13、IH 5.2、DCN 3.1/EDID、VCN 3 RDECODE、AV1/VP9 码流解析、Mach-O 扫描） |
| `src/plugin/` | `GarnetAPU.kext` 源码（PCI 绑定、模式策略、VFCT、符号解析、`hw_ip/`、`power/`、`mem/`、`vcn/`、`display/`、`umd/`、`probe/`） |
| `src/mediaext/` | 可选的 `GarnetAPU.app` 与 `GarnetAPUVideoDecoder.appex` |
| `tests/` | 单元测试（`test_common.c`）、模拟硬件点亮（`test_sim_bringup.c`）与模糊测试（`fuzz_parsers.c`） |
| `deps/firmware.lock.json` | 锁定的 `linux-firmware` 路径、大小与 SHA-256 |
| `third_party/` | 外部 SDK 放置说明与固件重分发条款 |
| `tools/` | 离线审计脚本、固件拉取脚本、安装脚本、看门狗、硬件探测脚本及 `probes/` |
| `docs/` | [文档索引](docs/README.md)与各子系统文档 |

## 架构与启动参数

```text
  Metal 3 / OpenGL / OpenCL / MPS / VideoToolbox / Safari / WindowServer
         │                                               │
         ▼                                               ▼
  AMDRadeonX6000MTLDriver / GLDriver /        GarnetAPUVideoDecoder.appex
  AMDRadeonVADriver2（pipeBankXor=0）         （AV1/VP9 MediaExtension）
         │                                               │
         ▼                                               ▼ IOUserClient（vcnLock）
  Apple AMDRadeonX6000 / HWServices / HWLibs   AMDGarnetAPUBootDisplayController
  （Navi 23 模板，替换 APU IP 与微码）           └── AMDGarnetAPUFramebuffer（运行时延迟绑定）
         ▲                                               ▲
         └───────────────┬───────────────────────────────┘
                         │  routeMultipleLong（6B PIC 安全）+ BootKC IOService
                  GarnetAPU.kext（EFI/OC/Kexts/）
                         │
                  Lilu.kext（1.7.2+）-> OpenCore BootKC
```

内核部分把 610M 映射到 `AMDRadeonX6000` 的 Navi 23 路径，并在底层替换为 APU 的 IP Discovery、PSP 13、SMU 13、IH 5.2、MMHUB `2.3`/`2.4` 与共享内存管理；显示部分由 `AMDGarnetAPUBootDisplayController`（`IOProbeScore = 31000`）承载 AGDC，等 `IOGraphicsFamily` 加载后再动态挂出 `AMDGarnetAPUFramebuffer` 子节点。详细设计与锁顺序见 [docs/architecture.md](docs/architecture.md) 和 [docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md)。

### 常用参数与 sysctl

完整说明见 [docs/configuration.md](docs/configuration.md)。

| 分类 | 参数 |
| --- | --- |
| 禁用与排障开关 | `-gapuoff`（停用驱动）、`-gapunowatchdog`（忽略看门狗）、`-gapunobootkcfb`（禁用帧缓冲）、`-gapunoih`（关闭 IH 5.2）、`-gapunopm`（关闭 S3 钩子）、`-gapunogtt`（关闭共享内存）、`-gapunovtrim`（关闭 `vtrim`）、`-gapunoumd`（关闭用户态平铺补丁）、`-gapunovcn`（关闭 VCN 并移除 `IOGVA*`）、`-gapunostamppoll`（关闭 1 ms 完成轮询）、`-gapunomediaext`（关闭 VCN UserClient）、`gapuvcnenc=0`（只关闭 VCN 硬编）、`gapudcc=0`（关闭非扫描 DCC） |
| 模式与按需参数 | `-gapuprobe`（只读探测）、`gapumode=auto\|headless\|vfb\|display`、`gapugva=auto\|prefer\|off`、`gapupsp=apple`（苹果兼容 PSP）、`gapunogfxoff=1` 或 `-gapunogfxoff`（关闭 GFXOFF）、`gapuvtrim=<MB>`（默认 `3072`，最小 `256`）、`gapuumd=cs\|vm`、`gapudcnadv=1`（Mode 3 高级 DCN）、`gapuwatchdog-eager=1`（每次开机启用看门狗） |
| 运行时 sysctl | `debug.gapu_status`（只读状态摘要）、`debug.gapu_vcnboost=0\|1\|2`（VCN 提速：`0` 关闭、`1` 自动 3 秒回落、`2` 常驻） |

更多文档：[CHANGES.md](CHANGES.md)、[docs/README.md](docs/README.md)、[docs/architecture.md](docs/architecture.md)、[docs/configuration.md](docs/configuration.md)、[docs/coexistence.md](docs/coexistence.md)、[docs/building.md](docs/building.md)、[docs/testing.md](docs/testing.md)、[docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md)、[CONTRIBUTING.md](CONTRIBUTING.md)。

## 致谢与许可证

GarnetAPU 源码以 [MIT 许可证](LICENSE)发布。构建脚本在开启 `EMBED_FW=1` 时从上游 `linux-firmware` 拉取校验过的微码，并将 `LICENSE.amdgpu` 原样打包进 `GarnetAPU.kext/Contents/Resources/`。外部编译依赖（`MacKernelSDK` 与 `Lilu`，BSD-3-Clause）按 [third_party/README.md](third_party/README.md) 单独准备。

硬件寄存器定义与通信结构参考了上游 MIT 许可的 Linux `amdgpu` 与 Mesa 头文件。AMD 与 Apple 未赞助或背书本项目。
