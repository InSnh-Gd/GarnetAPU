// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_DISPLAY_FB_LATEBIND_HPP
#define GARNETAPU_DISPLAY_FB_LATEBIND_HPP

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOService.h>
#include <stdint.h>

class AMDGarnetAPUBootDisplayController;

namespace GapuFbLateBind {

bool init();

// Install kernel _OSRuntimeInitializeCPP hook via Lilu onPatcherLoad so late-bound
// OSMetaClass registration executes synchronously under XNU's OSKext::sKextLock
// (strict sKextLock -> OSMetaClass::loadLock order, eliminating AB/BA deadlock).
bool installKernelHooks(KernelPatcher &patcher);

// Invoked from Lilu onKextLoad(com.apple.iokit.IOGraphicsFamily) after SysKC loads.
// Resolves IOFramebuffer vtable/metaClass with zero static IOGraphicsFamily imports.
bool onIOGraphicsLoaded(KernelPatcher &patcher, size_t ioGfxIndex);

// Signal late-bind unavailable (e.g. -gapunobootkcfb or global fail-closed).
void signalUnavailable();

// Bounded wait for IOGraphicsFamily late-bind registration (returns true when armed).
bool waitUntilReady(uint32_t timeoutMs);
bool isArmed();

// Compact diagnostic state for debug.gapu_status (0=idle, 1=pending, 2=armed, -1=off/failed).
int getDiagState();

// Allocate and initialize a runtime late-bound AMDGarnetAPUFramebuffer head (returns IOService*
// backed by a verified IOFramebuffer subclass whose OSMetaClass inherits IOFramebuffer::metaClass).
IOService *createFramebufferForHead(AMDGarnetAPUBootDisplayController *controller,
                                    uint32_t                           headIndex);

// Forward a Mode 3 hardware VBL interrupt to the registered framebuffer head.
void deliverHwVbl(uint32_t headIndex, void *fbSelf);

// Forward a Mode 3 hardware HPD connect/disconnect event to the registered framebuffer head.
void deliverHwHpd(uint32_t headIndex, bool connected, void *fbSelf);

} // namespace GapuFbLateBind

#endif // GARNETAPU_DISPLAY_FB_LATEBIND_HPP
