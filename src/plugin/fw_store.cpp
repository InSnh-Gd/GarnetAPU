// SPDX-License-Identifier: MIT
#include "fw_store.hpp"

#include "gapu_fw.h"

#include <string.h>

#ifdef GAPU_EMBED_FW
#include "gapu_fw_blobs.h"
#endif

namespace {

inline char toLowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool containsSubstrCI(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    const size_t nlen = strlen(needle);
    for (const char *p = haystack; *p != '\0'; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] != '\0' && toLowerAscii(p[i]) == toLowerAscii(needle[i])) {
            ++i;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

} // namespace

namespace GapuFwStore {

bool isEmbeddedBuild() {
#ifdef GAPU_EMBED_FW
    return kGapuEmbeddedFirmwareCount > 0;
#else
    return false;
#endif
}

bool findRaw(const char *profile, const char *role, BlobView *outView) {
    if (!profile || !role || !outView) {
        return false;
    }
#ifdef GAPU_EMBED_FW
    for (size_t i = 0; i < kGapuEmbeddedFirmwareCount; ++i) {
        if (strcmp(kGapuEmbeddedFirmware[i].profile, profile) == 0 &&
            strcmp(kGapuEmbeddedFirmware[i].role, role) == 0) {
            outView->data = kGapuEmbeddedFirmware[i].data;
            outView->size = kGapuEmbeddedFirmware[i].size;
            return true;
        }
    }
#endif
    return false;
}

bool findPayload(const char *profile, const char *role, BlobView *outView) {
    BlobView raw {};
    if (!findRaw(profile, role, &raw)) {
        return false;
    }
    gapu_fw_common_t hdr {};
    if (gapu_fw_parse_common(raw.data, raw.size, &hdr) != GAPU_FW_OK) {
        return false;
    }
    outView->data = raw.data + hdr.payload.offset;
    outView->size = hdr.payload.size;
    return true;
}

bool findGfxCode(const char *profile, const char *role, BlobView *outView) {
    BlobView raw {};
    if (!findRaw(profile, role, &raw)) {
        return false;
    }
    gapu_fw_gfx_t gfx {};
    if (gapu_fw_parse_gfx_v1(raw.data, raw.size, &gfx) != GAPU_FW_OK || gfx.code.size == 0u) {
        return false;
    }
    outView->data = raw.data + gfx.code.offset;
    outView->size = gfx.code.size;
    return true;
}

bool findGfxJt(const char *profile, const char *role, BlobView *outView) {
    BlobView raw {};
    if (!findRaw(profile, role, &raw)) {
        return false;
    }
    gapu_fw_gfx_t gfx {};
    if (gapu_fw_parse_gfx_v1(raw.data, raw.size, &gfx) != GAPU_FW_OK || gfx.jt.size == 0u) {
        return false;
    }
    outView->data = raw.data + gfx.jt.offset;
    outView->size = gfx.jt.size;
    return true;
}

bool findTaPayload(const char *profile, uint32_t taType, BlobView *outView) {
    BlobView raw {};
    if (!findRaw(profile, "psp_ta", &raw)) {
        return false;
    }
    gapu_fw_ta_entry_t entry {};
    if (gapu_fw_find_ta_v2(raw.data, raw.size, taType, &entry) != GAPU_FW_OK ||
        entry.slice.size == 0u) {
        return false;
    }
    outView->data = raw.data + entry.slice.offset;
    outView->size = entry.slice.size;
    return true;
}

static bool findRlcSlice(const char *profile, uint32_t which, BlobView *outView) {
    BlobView rlcRaw {};
    if (!findRaw(profile, "gc_rlc", &rlcRaw)) {
        return false;
    }
    gapu_fw_rlc_t rlc {};
    if (gapu_fw_parse_rlc_v2(rlcRaw.data, rlcRaw.size, &rlc) != GAPU_FW_OK) {
        return false;
    }
    gapu_fw_slice_t sl { 0, 0 };
    switch (which) {
    case 0u:  sl = rlc.sr_list_cntl;   break;
    case 1u:  sl = rlc.sr_list_gpm;    break;
    case 2u:  sl = rlc.sr_list_srm;    break;
    case 3u:  sl = rlc.common.payload; break;
    case 13u: sl = rlc.iram;           break;
    case 14u: sl = rlc.dram;           break;
    default:  return false;
    }
    if (sl.size == 0u || sl.offset + sl.size > rlcRaw.size) {
        return false;
    }
    outView->data = rlcRaw.data + sl.offset;
    outView->size = sl.size;
    return true;
}

bool findCgsFwPayload(const char *profile,
                      uint32_t    cgsFwType,
                      BlobView   *outView,
                      bool       *outShouldDrop) {
    if (outShouldDrop) {
        *outShouldDrop = false;
    }
    if (!profile || !outView) {
        return false;
    }

    // Verified Tahoe 25G332 _ipiPspCgsFwToPspFw (0xc77c5ec) & _ipi_gc_sw_init (0xc77c534):
    switch (cgsFwType) {
    case 0x00u: // SMU (APU MP1 is already loaded by platform BIOS)
    case 0x0fu: // SDMA1 (610M has only SDMA0)
    case 0x15u: // VCN1 (610M has only VCN0)
    case 0x19u: // RLC_P (discrete Navi 2x only, absent on gc_10_3_6 / gc_10_3_7)
    case 0x1fu: // GLOBAL_TAP_DELAYS (discrete Navi 2x only)
    case 0x20u: // SE0_TAP_DELAYS
    case 0x21u: // SE1_TAP_DELAYS
    case 0x22u: // SE2_TAP_DELAYS
    case 0x23u: // SE3_TAP_DELAYS
        if (outShouldDrop) {
            *outShouldDrop = true;
        }
        return false;
    case 0x01u: return findPayload(profile, "gc_ce", outView);
    case 0x02u: return findPayload(profile, "gc_pfp", outView);
    case 0x03u: return findPayload(profile, "gc_me", outView);
    case 0x04u: return findGfxJt(profile, "gc_mec", outView);
    case 0x05u: return findGfxJt(profile, "gc_mec2", outView);
    case 0x06u: return findGfxCode(profile, "gc_mec", outView);
    case 0x07u: return findGfxCode(profile, "gc_mec2", outView);
    case 0x09u: return findRlcSlice(profile, 3u, outView);
    case 0x0eu: return findPayload(profile, "sdma", outView);
    case 0x14u: return findPayload(profile, "vcn", outView);
    case 0x1au: return findRlcSlice(profile, 0u, outView);
    case 0x1bu: return findRlcSlice(profile, 1u, outView);
    case 0x1cu: return findRlcSlice(profile, 2u, outView);
    case 0x1du: return findRlcSlice(profile, 13u, outView);
    case 0x1eu: return findRlcSlice(profile, 14u, outView);
    case 0x24u: return findPayload(profile, "psp_toc", outView);
    case 0x25u: return findPayload(profile, "dmcub", outView);
    default:    return false;
    }
}

bool findGcSlotPayload(const char *profile, uint32_t gcSlot, BlobView *outView) {
    if (!profile || !outView) {
        return false;
    }

    // Verified slot indices from Tahoe 25G332 _gc_10_3_4_get_fw_constants:
    // 0=rlc_srlist_cntl, 1=rlc_srlist_gpm, 2=rlc_srlist_srm, 3=rlc_ucode,
    // 4=me, 5=ce, 6=pfp, 7=mec, 9=mec_jt, 13=rlc_iram, 14=rlc_dram, 15=rlc_toc.
    switch (gcSlot) {
    case 0u:
    case 1u:
    case 2u:
    case 3u:
    case 13u:
    case 14u:
        return findRlcSlice(profile, gcSlot, outView);
    case 4u:  return findPayload(profile, "gc_me", outView);
    case 5u:  return findPayload(profile, "gc_ce", outView);
    case 6u:  return findPayload(profile, "gc_pfp", outView);
    case 7u:  return findGfxCode(profile, "gc_mec", outView);
    case 9u:  return findGfxJt(profile, "gc_mec", outView);
    case 15u: return findPayload(profile, "psp_toc", outView);
    default:  return false;
    }
}

bool findByTtlName(const char *profile, const char *ttlName, BlobView *outView) {
    if (!profile || !ttlName || !outView) {
        return false;
    }
    // Apple AMDRadeonX6000HWLibs uses both uppercase tokens (VCN/SDMA/TOC/DMCUB) and
    // ttl_fw_id__uvd / ttl_fw_id__sdma0 / ttl_fw_id__cp_* identifiers.
    if (containsSubstrCI(ttlName, "vcn") || containsSubstrCI(ttlName, "uvd") ||
        containsSubstrCI(ttlName, "ativvaxy")) {
        return findPayload(profile, "vcn", outView);
    }
    if (containsSubstrCI(ttlName, "sdma")) {
        return findPayload(profile, "sdma", outView);
    }
    if (containsSubstrCI(ttlName, "toc")) {
        return findPayload(profile, "psp_toc", outView);
    }
    if (containsSubstrCI(ttlName, "asd")) {
        return findTaPayload(profile, 1u, outView);
    }
    if (containsSubstrCI(ttlName, "hdcp")) {
        return findTaPayload(profile, 4u, outView);
    }
    if (containsSubstrCI(ttlName, "dtm")) {
        return findTaPayload(profile, 5u, outView);
    }
    if (containsSubstrCI(ttlName, "dmcub")) {
        return findPayload(profile, "dmcub", outView);
    }
    if (containsSubstrCI(ttlName, "cp_pfp")) {
        return findPayload(profile, "gc_pfp", outView);
    }
    if (containsSubstrCI(ttlName, "cp_ce")) {
        return findPayload(profile, "gc_ce", outView);
    }
    if (containsSubstrCI(ttlName, "cp_mec2")) {
        return findGfxCode(profile, "gc_mec2", outView);
    }
    if (containsSubstrCI(ttlName, "cp_mec")) {
        return findGfxCode(profile, "gc_mec", outView);
    }
    if (containsSubstrCI(ttlName, "cp_me")) {
        return findPayload(profile, "gc_me", outView);
    }
    return false;
}

} // namespace GapuFwStore
