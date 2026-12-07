// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_FW_STORE_HPP
#define GARNETAPU_FW_STORE_HPP

#include <stddef.h>
#include <stdint.h>

namespace GapuFwStore {

struct BlobView {
    const uint8_t *data;
    size_t         size;
};

// Look up raw embedded AMD firmware blob by (profile, role), e.g. ("gc_10_3_6", "vcn").
bool findRaw(const char *profile, const char *role, BlobView *outView);

// Look up sliced payload (after common_firmware_header) by (profile, role).
bool findPayload(const char *profile, const char *role, BlobView *outView);

// Look up signed GFX v1.0 code slice (excluding optional MEC jump table) or jump table slice.
bool findGfxCode(const char *profile, const char *role, BlobView *outView);
bool findGfxJt(const char *profile, const char *role, BlobView *outView);

// Look up a signed PSP TA sub-image (1=ASD, 4=HDCP, 5=DTM) inside psp_ta v2.0 bundle.
bool findTaPayload(const char *profile, uint32_t taType, BlobView *outView);

// Look up sliced payload for AMDRadeonX6000HWLibs _IpiSetFwEntry CGS firmware type (0..0x2c).
// Sets *outShouldDrop=true for discrete-only Navi 23 FWs absent on 610M APUs.
bool findCgsFwPayload(const char *profile,
                      uint32_t    cgsFwType,
                      BlobView   *outView,
                      bool       *outShouldDrop);

// Look up sliced payload for AMDRadeonX6000HWLibs _gc_10_3_4_get_fw_constants slot (0..15).
bool findGcSlotPayload(const char *profile, uint32_t gcSlot, BlobView *outView);

// Look up firmware payload by AmdTtlServices::getFirmware name (e.g. "ativvaxy_vcn3_1.dat").
bool findByTtlName(const char *profile, const char *ttlName, BlobView *outView);

bool isEmbeddedBuild();

} // namespace GapuFwStore

#endif // GARNETAPU_FW_STORE_HPP
