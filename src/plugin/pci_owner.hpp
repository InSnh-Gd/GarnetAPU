// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_PCI_OWNER_HPP
#define GARNETAPU_PCI_OWNER_HPP

#include "gapu_asic.h"
#include "gapu_mode.h"

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <stdint.h>

static constexpr size_t kGapuMaxDevices = 4;

struct GapuDeviceRecord {
    IOPCIDevice               *pci;
    const gapu_asic_profile_t *profile;
    uint16_t                   realVendorId;
    uint16_t                   realDeviceId;
    uint8_t                    realRevId;
    uint32_t                   classCode;
    uint8_t                    bus;
    uint8_t                    dev;
    uint8_t                    func;

    uint64_t                   bar0Phys;
    uint64_t                   bar0Size;
    uint64_t                   bar5Phys;
    uint64_t                   bar5Size;
    IOMemoryMap               *mmioMap;
    volatile uint8_t          *mmioBase;
    size_t                     mmioLen;

    // Discovered IP segment bases (in dwords) from IP Discovery TMR
    bool                       ipDiscReady;
    uint32_t                   gcSeg0Base;
    uint32_t                   mmhubSeg1Base;
    uint32_t                   sdma0Seg0Base;
    uint32_t                   dmuSeg2Base;
    uint32_t                   configMemsizeMB;

    // Resolved policy & runtime state
    gapu_mode_t                mode;
    gapu_gva_state_t           gvaState;
    bool                       spoofArmed;
    bool                       propertiesPublished;
    bool                       vcnHealthy;
    bool                       vcnBoost;
    bool                       coreFailed;
    uint32_t                   ttlInitRc;

    // Linked Apple runtime objects (for multi-GPU isolation)
    void                      *accelObj;
    void                      *hwObj;
    void                      *hwMemObj;
    void                      *ttlServicesObj;
    void                      *smuCtx;
    void                      *pspCtx;
};

namespace GapuPciOwner {

bool init();

// Install early IOPCIFamily extendedConfigRead{8,16,32} hooks (Core tier).
bool installPciHooks(KernelPatcher &patcher, size_t pciKextIndex);

// Register IOPCIDevice publish observer after BootKC kext hooks/symbols are ready.
void startDeviceObserver();

// Mark global or per-device fail-closed state (stops PCI spoofing and Apple takeover).
void setGlobalCoreFailed();
bool isGlobalCoreFailed();
void markDeviceCoreFailed(GapuDeviceRecord &rec);

// Ownership & lookup queries (strict per-instance matching for multi-GPU coexistence).
GapuDeviceRecord *findByPci(IOPCIDevice *pci);
GapuDeviceRecord *findByAccel(void *accelObj);
GapuDeviceRecord *findByHw(void *hwObj);
GapuDeviceRecord *findByHwMem(void *hwMemObj);
GapuDeviceRecord *findByTtlServices(void *ttlServicesObj);
GapuDeviceRecord *findBySmuCtx(void *smuCtx);
GapuDeviceRecord *findByPspCtx(void *pspCtx);
GapuDeviceRecord *getPrimaryDevice();
OSObject         *copyPrimaryAccel();
size_t            getOwnedDeviceCount();

void bindAccel(IOPCIDevice *pci, void *accelObj);
void bindHw(GapuDeviceRecord *rec, void *hwObj);
void bindHwMem(GapuDeviceRecord *rec, void *hwMemObj);
void bindTtlServices(GapuDeviceRecord *rec, void *ttlServicesObj);
void bindPspCtx(GapuDeviceRecord *rec, void *pspCtx);

// Enforce fail-closed IOGVA* codec property suppression on PCI & accelerator nodes.
void syncGvaProperties(GapuDeviceRecord &rec);

// Companion GPU flags gathered during PCI config inspection.
bool hasGarnetRdna4();
bool hasNvidiaGpu();
bool hasAppleNavi2xDgpu();
bool hasOtherDisplayGpu();

// Publish IORegistry ownership/matching properties & extract VFCT VBIOS.
void finalizeMatchedDevice(GapuDeviceRecord &rec);

// Bounded BAR5 MMIO helpers (byte offsets).
bool ensureMmioMapped(GapuDeviceRecord &rec);
bool readMmio32(GapuDeviceRecord &rec, uint32_t byteOffset, uint32_t *outVal);
bool writeMmio32(GapuDeviceRecord &rec, uint32_t byteOffset, uint32_t val);

// Safe SMN register access via NBIO PCIE_INDEX2 (0x38) / PCIE_DATA2 (0x3c).
bool readSmn32(GapuDeviceRecord &rec, uint32_t smnAddr, uint32_t *outVal);
bool writeSmn32(GapuDeviceRecord &rec, uint32_t smnAddr, uint32_t val);

} // namespace GapuPciOwner

#endif // GARNETAPU_PCI_OWNER_HPP
