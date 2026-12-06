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

bool findGcSlotPayload(const char *profile, uint32_t gcSlot, BlobView *outView) {
    if (!profile || !outView) {
        return false;
    }

    // Verified slot indices from Tahoe 25G332 _gc_10_3_4_get_fw_constants:
    // 0=rlc_srlist_cntl, 1=rlc_srlist_gpm, 2=rlc_srlist_srm, 3=rlc_ucode,
    // 4=me, 5=ce, 6=pfp, 7=mec, 9=mec_jt, 13=rlc_iram, 14=rlc_dram.
    switch (gcSlot) {
    case 0u:
    case 1u:
    case 2u:
    case 3u:
    case 13u:
    case 14u: {
        BlobView rlcRaw {};
        if (!findRaw(profile, "gc_rlc", &rlcRaw)) {
            return false;
        }
        gapu_fw_rlc_t rlc {};
        if (gapu_fw_parse_rlc_v2(rlcRaw.data, rlcRaw.size, &rlc) != GAPU_FW_OK) {
            return false;
        }
        gapu_fw_slice_t sl { 0, 0 };
        if (gcSlot == 0u)      sl = rlc.sr_list_cntl;
        else if (gcSlot == 1u) sl = rlc.sr_list_gpm;
        else if (gcSlot == 2u) sl = rlc.sr_list_srm;
        else if (gcSlot == 3u) sl = rlc.common.payload;
        else if (gcSlot == 13u) sl = rlc.iram;
        else if (gcSlot == 14u) sl = rlc.dram;
        if (sl.size == 0 || sl.offset + sl.size > rlcRaw.size) {
            return false;
        }
        outView->data = rlcRaw.data + sl.offset;
        outView->size = sl.size;
        return true;
    }
    case 4u: return findPayload(profile, "gc_me", outView);
    case 5u: return findPayload(profile, "gc_ce", outView);
    case 6u: return findPayload(profile, "gc_pfp", outView);
    case 7u: return findPayload(profile, "gc_mec", outView);
    case 9u: return findPayload(profile, "gc_mec2", outView);
    default: return false;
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
        return findRaw(profile, "psp_toc", outView);
    }
    if (containsSubstrCI(ttlName, "_ta") || containsSubstrCI(ttlName, "ta_") ||
        containsSubstrCI(ttlName, "hdcp") || containsSubstrCI(ttlName, "dtm")) {
        return findRaw(profile, "psp_ta", outView);
    }
    if (containsSubstrCI(ttlName, "dmcub")) {
        return findRaw(profile, "dmcub", outView);
    }
    if (containsSubstrCI(ttlName, "cp_pfp")) {
        return findPayload(profile, "gc_pfp", outView);
    }
    if (containsSubstrCI(ttlName, "cp_ce")) {
        return findPayload(profile, "gc_ce", outView);
    }
    if (containsSubstrCI(ttlName, "cp_mec2")) {
        return findPayload(profile, "gc_mec2", outView);
    }
    if (containsSubstrCI(ttlName, "cp_mec")) {
        return findPayload(profile, "gc_mec", outView);
    }
    if (containsSubstrCI(ttlName, "cp_me")) {
        return findPayload(profile, "gc_me", outView);
    }
    return false;
}

} // namespace GapuFwStore
