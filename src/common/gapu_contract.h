/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_CONTRACT_H
#define GARNETAPU_CONTRACT_H

/*
 * Single source of truth for IORegistry keys, boot-args, and diagnostic
 * contracts shared by BootKC GarnetAPU.kext, MediaExtension, probes, and
 * host tests (100% single-kext BootKC architecture; legacy /L/E AuxKC retired).
 */

/* Bundle and kext identifiers */
#define GAPU_PLUGIN_BUNDLE_ID       "org.garnetapu.GarnetAPU"
#define GAPU_MODEL_DEFAULT          "AMD Radeon 610M"

/* IORegistry ownership & mode handshake keys (published on IOPCIDevice) */
#define GAPU_PROP_OWNER             "GarnetAPUOwner"
#define GAPU_PROP_MODE              "GarnetAPUMode"
#define GAPU_PROP_GVA_STATE         "GarnetAPUGVA"
#define GAPU_PROP_STATUS            "GarnetAPUStatus"
#define GAPU_PROP_REAL_DEV_ID       "GarnetAPURealDeviceID"
#define GAPU_PROP_REAL_REV_ID       "GarnetAPURealRevisionID"
#define GAPU_PROP_VBIOS_SOURCE      "GarnetAPUVBIOSSource"

/* Mode string values for GAPU_PROP_MODE and status strings for GAPU_PROP_STATUS */
#define GAPU_MODE_STR_OFF           "off"
#define GAPU_MODE_STR_HEADLESS      "headless"
#define GAPU_MODE_STR_VFB           "vfb"
#define GAPU_MODE_STR_DISPLAY       "display"
#define GAPU_STATUS_YIELDED_NMGOPFB "yielded-to-nmgopfb"

/* Phase 0 read-only probe IORegistry keys (published under -gapuprobe) */
#define GAPU_PROBE_PROP_ACTIVE      "GapuProbe,Active"
#define GAPU_PROBE_PROP_BDF         "GapuProbe,BDF"
#define GAPU_PROBE_PROP_VENDOR_ID   "GapuProbe,VendorID"
#define GAPU_PROBE_PROP_DEVICE_ID   "GapuProbe,DeviceID"
#define GAPU_PROBE_PROP_REV_ID      "GapuProbe,RevisionID"
#define GAPU_PROBE_PROP_CLASS_CODE  "GapuProbe,ClassCode"
#define GAPU_PROBE_PROP_FAMILY      "GapuProbe,Family"
#define GAPU_PROBE_PROP_BAR0_PHYS   "GapuProbe,BAR0Phys"
#define GAPU_PROBE_PROP_BAR0_SIZE   "GapuProbe,BAR0Size"
#define GAPU_PROBE_PROP_BAR2_PHYS   "GapuProbe,BAR2Phys"
#define GAPU_PROBE_PROP_BAR2_SIZE   "GapuProbe,BAR2Size"
#define GAPU_PROBE_PROP_BAR5_PHYS   "GapuProbe,BAR5Phys"
#define GAPU_PROBE_PROP_BAR5_SIZE   "GapuProbe,BAR5Size"
#define GAPU_PROBE_PROP_MEMSIZE_MB  "GapuProbe,ConfigMemsizeMB"
#define GAPU_PROBE_PROP_FB_OFFSET   "GapuProbe,GcmcVmFbOffset"
#define GAPU_PROBE_PROP_FB_LOC_BASE "GapuProbe,GcmcVmFbLocBase"
#define GAPU_PROBE_PROP_FB_LOC_TOP  "GapuProbe,GcmcVmFbLocTop"
#define GAPU_PROBE_PROP_IPDISC_SIG  "GapuProbe,IpDiscoverySig"
#define GAPU_PROBE_PROP_IPDISC_RAW  "GapuProbe,IpDiscoveryRaw"
#define GAPU_PROBE_PROP_VFCT_STATUS "GapuProbe,VFCTStatus"
#define GAPU_PROBE_PROP_VFCT_LEN    "GapuProbe,VFCTRomLength"
#define GAPU_PROBE_PROP_VFCT_RAW    "GapuProbe,VFCTRomRaw"
#define GAPU_PROBE_PROP_GOP_ACTIVE  "GapuProbe,DcnGopActiveMask"
#define GAPU_PROBE_PROP_NVRAM_INFO  "GapuProbe,NvramReadOnlyInfo"

/* Boot arguments */
#define GAPU_ARG_OFF                "-gapuoff"
#define GAPU_ARG_PROBE              "-gapuprobe"
#define GAPU_ARG_MODE               "gapumode"
#define GAPU_ARG_GVA                "gapugva"
#define GAPU_ARG_NOVCN              "-gapunovcn"
#define GAPU_ARG_VCN_ENC            "gapuvcnenc"
#define GAPU_ARG_NOSTAMPPOLL        "-gapunostamppoll"
#define GAPU_ARG_NOGTT              "-gapunogtt"
#define GAPU_ARG_NOVTRIM            "-gapunovtrim"
#define GAPU_ARG_VTRIM_MB           "gapuvtrim"
#define GAPU_ARG_NOUMD              "-gapunoumd"
#define GAPU_ARG_UMD_BACKEND        "gapuumd"
#define GAPU_ARG_NO_WATCHDOG        "-gapunowatchdog"
#define GAPU_ARG_WATCHDOG_EAGER     "gapuwatchdog-eager"
#define GAPU_ARG_NO_BOOTKC_FB       "-gapunobootkcfb"
#define GAPU_ARG_NOIH               "-gapunoih"
#define GAPU_ARG_NOPM               "-gapunopm"
#define GAPU_ARG_NOMEDIAEXT         "-gapunomediaext"
#define GAPU_ARG_DCC                "gapudcc"
#define GAPU_ARG_DCN_ADV            "gapudcnadv"
#define GAPU_ARG_PSP                "gapupsp"
#define GAPU_ARG_NOGFXOFF           "gapunogfxoff"

/* Dedicated Full-SIP non-system vendor GUID NVRAM watchdog key (zero-wear, disjoint from Garnet) */
#define GAPU_WATCHDOG_VENDOR_GUID   "47415055-6172-4E65-8061-707557646F67"
#define GAPU_WATCHDOG_NVRAM_KEY     GAPU_WATCHDOG_VENDOR_GUID ":GarnetAPUBootWatchdog"

/* Coexistence boot arguments & read-only NVRAM keys (Garnet RDNA 4 + NullMoth v3.2) */
#define GAPU_ARG_GARNET_OFF         "-garnetoff"
#define GAPU_ARG_GARNET_EQ          "garnet"
#define GAPU_ARG_GARNET_GVA         "garnet-gva"
#define GAPU_ARG_GARNET_VCN         "garnet-vcn"
#define GAPU_ARG_GARNET_VT          "garnet-vt"
#define GAPU_GARNET_WATCHDOG_KEY    "6E727447-6172-4E65-9452-65636F766572:GarnetBootWatchdog"

#define GAPU_ARG_NV_OFF             "-nvoff"
#define GAPU_ARG_NV_DISABLE         "nv_disable"
#define GAPU_ARG_WEG_NOEGPU         "-wegnoegpu"
#define GAPU_ARG_NV_FB              "nvfb"
#define GAPU_ARG_NM_HYBRID          "nmhybrid"
#define GAPU_ARG_NM_GOPFB_OFF       "-nmgopfboff"
#define GAPU_NM_REMOVE_NVRAM_KEY    "nullmoth-remove"
#define GAPU_NM_STARTS_NVRAM_KEY    "nullmoth-nv-starts"
#define GAPU_NM_GUARD_BOOT_KEY      "nullmoth-guard-off-this-boot"

/* Framebuffer / AMDRadeonX6000 handshake properties */
#define GAPU_PROP_ATY_FB_OFFSET     "ATY,fb_offset"
#define GAPU_PROP_ATY_FB_SIZE       "ATY,fb_size"
#define GAPU_PROP_ATY_BIN_IMAGE     "ATY,bin_image"
#define GAPU_PROP_IGNORE_NDRV       "AAPL,iokit-ignore-ndrv"

/* Minimal UMA floor reservation alignment for non-zero ATY,fb_offset (2 MiB) */
#define GAPU_FB_OFFSET_ALIGN_BYTES  (2u * 1024u * 1024u)

#endif /* GARNETAPU_CONTRACT_H */
