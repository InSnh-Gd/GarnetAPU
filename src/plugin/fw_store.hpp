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

// Look up sliced payload for AMDRadeonX6000HWLibs _gc_10_3_4_get_fw_constants slot (0..15).
bool findGcSlotPayload(const char *profile, uint32_t gcSlot, BlobView *outView);

// Look up firmware payload by AmdTtlServices::getFirmware name (e.g. "ativvaxy_vcn3_1.dat").
bool findByTtlName(const char *profile, const char *ttlName, BlobView *outView);

bool isEmbeddedBuild();

} // namespace GapuFwStore

#endif // GARNETAPU_FW_STORE_HPP
