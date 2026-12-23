#!/usr/bin/env python3
"""Bind the owned GOP backend to the original IOMobileFramebufferLegacy of the iPadOS 27 (24A446) fileset.

The class ABI (vtable targets and diversities, instance size, field offsets, original bindings) comes from the reviewed fixture
legacy-display-24A446.json. The kernel is arm64e: every vtable entry of the owned subclass must carry the diversity the original
callers authenticate with, so every original slot is declared under a name whose discriminator is that slot's diversity. Original
code is bound at its fileset address plus the collection slide; no original instruction or vtable is changed.
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE
# The OS profile's build selects the class fixtures: the reviewed iPadOS 27 ones, or the macOS 27.3 ones that
# gen-board-abi.py writes from the symbols of the macOS collection.
BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or (BUILD, MACOS) not in (('24A446', False), ('26C5035r', True)):
    raise SystemExit('This Legacy display builder supports arm64e iPadOS 27 (24A446) and macOS 27.3 (26C5035r).')
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
ABI_PATH = Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')
abi = json.loads(ABI_PATH.read_text())
# IOService's vtable length in this kernel and the pure-virtual target of the collection: fixed for iPadOS 27, recorded
# in the fixture for macOS.
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
# Original targets are fixed collection addresses. XnuPrelink recomputes the
# BTI/B adapter displacement after placing native text; no prior build is needed.
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R, N = abi['display'], abi['request'], abi.get('notify', {})


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()',
    # Slot 367 (macOS 26C5035r) / 263 (iPadOS 24A446): IOMobileFramebuffer::protection_bits() (div 0x3ede)
    # feeds IOMobileFramebufferGetProtectionOptions (selector 82); returning 0 prevents protected IOSurfaces.
    'protectionBits': 'uint64_t protectionBits()'}
# A macOS fixture carries its own prototypes (the reference labels plus the family hooks it implements).
PROTOTYPES = abi.get('prototypes', PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
# The macOS family's swap request and notification fields (gen-board-abi.py); the iPadOS header has none of them.
MACOS_CONSTANTS = ('#define NATIVE_LEGACY_MACOS 1\n'
    f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
    f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
    f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
    f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
    ) if MACOS else ''
PROTECTION_DEFINE = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iPadOS 27 (24A446) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
{PROTECTION_DEFINE}{MACOS_CONSTANTS}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)

def patch_display_optional_hooks():
    """Bind the optional board hooks statically instead of through chained-fixup imports.

    GopFramebuffer 53f49cd declares its optional board hooks weak_import. The arm64e
    kext link keeps a weak_import reference as a chained-fixup weak-lookup import even
    when LegacyDisplaySupport27.cpp defines a fallback, and XnuPrelink refuses any
    native image with chained fixup imports. Every referenced hook is either exported
    by the kernel (native_adreno_fences(_detail)/surface_fence/display watch,
    native_ufs_dpu_map/state) or defined by the strong fallbacks in the generated
    LegacyDisplaySupport27.cpp, so drop the attribute to bind them statically.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: optional board hooks resolved statically'
    if marker in text:
        return
    # The eight hooks exported by the kernel keep weak_import (their strong kernel
    # definitions bind statically); the 13 hooks without a driver bind to the strong
    # fallbacks in LegacyDisplaySupport27.cpp.
    hooks = (
        'extern "C" void sheng_gpu_note_display_wait(void) __attribute__((weak_import));',
        'extern "C" int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) __attribute__((weak_import));',
        'extern "C" void sheng_dpu_vblank_arm(bool enable) __attribute__((weak_import));',
        'extern "C" uint64_t sheng_dpu_vblank_last_abs(void) __attribute__((weak_import));',
        'extern "C" bool native_adreno_both_rings_fences(uint32_t *r0_sub,uint32_t *r0_hw,uint32_t *r1_sub,uint32_t *r1_hw) __attribute__((weak_import));',
        'extern "C" bool native_adreno_ring_done_lockfree(uint32_t ring_done[2],uint32_t *recovery_epoch) __attribute__((weak_import));',
        'extern "C" bool native_dpu_ubwc_ready(void) __attribute__((weak_import));',
        'extern "C" void native_dpu_set_scanout_slot(unsigned slot,uint64_t physical) __attribute__((weak_import));',
        'extern "C" bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa,IOMemoryDescriptor **out_comp,\n'
        '    uint32_t *out_total_bytes,uint32_t *out_pixel_offset,uint32_t *out_pixel_pitch,uint32_t *out_flag_pitch) __attribute__((weak_import));',
        'extern "C" bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa,const IOMemoryDescriptor *comp_desc,bool cur_active) __attribute__((weak_import));',
        'extern "C" void sheng_display_standby_notify(bool off) __attribute__((weak_import));',
        'extern "C" void sheng_display_standby_wait_awake(void) __attribute__((weak_import));',
        'extern "C" void native_adreno_scanout_released(void) __attribute__((weak_import));',
    )
    attr = ' __attribute__((weak_import))'
    for hook in hooks:
        require(text.count(hook) == 1, 'display optional hook declaration missing: ' + hook)
        text = text.replace(hook, hook.replace(attr, ''), 1)
    head = '#define NATIVE_GPU_TRACE_OPTIONAL\n'
    require(text.count(head) == 1, 'display header anchor missing')
    text = text.replace(head, '/* ' + marker + ' */\n' + head, 1)
    require(marker in text, 'display optional hooks patch did not apply')
    source.write_text(text)

def patch_display_copy_fence_wait():
    """Wait for the GPU fences submitted with a swap before the CPU copy reads its surface.

    iPadOS 27's compositor renders asynchronously. The CPU copy fallback can read a surface
    whose GPU job is still in flight and show a noisy frame until the GPU catches up.
    GopFramebuffer 53f49cd waits per-surface before direct scanout; the copy fallback still
    needs the global fence wait and a retry timer even when dpu-scanout is off. Keep the
    2 s escape so a stuck provider cannot hold the display work loop forever.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: wait for the GPU fences submitted with a swap before reading its surface'
    if marker in text:
        return
    require('startVsync();startDirect();return true;' in text, 'display start anchor missing')
    text = text.replace(
        '        startVsync();startDirect();return true;\n',
        '''        startVsync();startDirect();
        /* TB710FU iPadOS 27: the copy path waits on the swap's GPU fences, so its retry timer exists even without dpu-scanout. */
        if(!fenceTimer) {
            IOWorkLoop *loop=getWorkLoop();
            if(loop) {
                fenceTimer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired);
                if(fenceTimer && loop->addEventSource(fenceTimer)!=kIOReturnSuccess)OSSafeReleaseNULL(fenceTimer);
            }
        }
        return true;
''', 1)
    old_tail = '''        if(useIrq) {
            const bool useSurf=gopSurfaceFence && e1HaveSurf && !(e1Flags&((1u<<0)|(1u<<4)));
            fenceWatchArmed=true;
            native_adreno_arm_display_watch(e1SurfTarget[0],e1SurfTarget[1],fenceTarget,useSurf);
            fenceTimer->setTimeoutUS(12000);
        } else {
            fenceTimer->setTimeoutUS(200);
        }
        return false;'''
    require(text.count(old_tail) == 1, 'display fence timer anchor missing')
    new_tail = '''        if(useIrq) {
            const bool useSurf=gopSurfaceFence && e1HaveSurf && !(e1Flags&((1u<<0)|(1u<<4)));
            fenceWatchArmed=true;
            native_adreno_arm_display_watch(e1SurfTarget[0],e1SurfTarget[1],fenceTarget,useSurf);
            fenceTimer->setTimeoutUS(12000);
        } else if(fenceTimer) {
            fenceTimer->setTimeoutUS(200);
        } else {
            fenceFor=nullptr;
            return true;
        }
        return false;'''
    text = text.replace(old_tail, new_tail, 1)
    old_trace = '''        gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),known?3:4,fenceTarget,submitted,retired,ns,detail[0],detail[1],detail[2]);
        const bool useIrq='''
    require(text.count(old_trace) == 1, 'display fence trace anchor missing')
    text = text.replace(old_trace,
        '''        /* TB710FU iPadOS 27: wait for the GPU fences submitted with a swap before reading its surface. */
        if(ns>=2000000000ull){fenceFor=nullptr;return true;}
        gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),known?3:4,fenceTarget,submitted,retired,ns,detail[0],detail[1],detail[2]);
        const bool useIrq=''', 1)
    old_copy = '        if(!nativeFull && directOn && fenceTimer && !latchRequest) {\n'
    require(text.count(old_copy) == 1, 'display copy fence condition anchor missing')
    text = text.replace(old_copy,
        '        /* TB710FU iPadOS 27: the copy fallback waits for the swap\'s GPU fences too. */\n'
        '        if(fenceTimer && !latchRequest) {\n', 1)
    require(marker in text, 'display fence wait patch did not apply')
    source.write_text(text)

def patch_display_scanout_pacing():
    """Pace the CPU copy to the DPU frame boundary.

    iPadOS 27's compositor presents through the legacy single-buffer GOP path. Starting the
    25.6 MiB copy anywhere inside the active scanout shows a partly written frame (flat-green
    tiles / torn bands). GopDisplaySupport.cpp solved this in prepare_scanout(), but the
    iPadOS 27 build links LegacyDisplayProbe.cpp's boot-progress prepare_scanout instead, so
    the pacing never ran. Call a dedicated native_legacy_pace_scanout() right before each
    copy, after the GPU fence wait, so fence retries do not each wait for a frame.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: pace the CPU copy to a DPU frame boundary'
    if marker in text:
        return
    decl = 'extern "C" bool native_legacy_prepare_scanout(void);'
    require(text.count(decl) == 1, 'display prepare_scanout declaration missing')
    text = text.replace(decl, decl + '\nextern "C" bool native_legacy_pace_scanout(void);', 1)
    half = '            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}'
    require(text.count(half) == 2, 'display scaled/half copy anchor missing')
    text = text.replace(half, half + '\n'
        '            /* TB710FU iPadOS 27: pace the CPU copy to a DPU frame boundary. */\n'
        '            if(!native_legacy_pace_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}', 2)
    plain = ('        if(!native_legacy_prepare_scanout()) {\n'
             '            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n'
             '        }')
    require(text.count(plain) == 1, 'display copy anchor missing')
    text = text.replace(plain, plain + '\n'
        '        /* TB710FU iPadOS 27: pace the CPU copy to a DPU frame boundary. */\n'
        '        if(!native_legacy_pace_scanout()) {\n'
        '            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;\n'
        '        }', 1)
    require(marker in text, 'display scanout pacing patch did not apply')
    source.write_text(text)

def patch_display_direct_panel_wake():
    """Let DPU direct scanout restore the panel after a compositor blank.

    The CPU-copy paths call native_legacy_copy_timing_observed(), which clears the blanked state and
    powers the backlight on the first frame after a blank. The direct-scanout branch (dpu-scanout=2)
    flips the DPU to the surface's own IOVA and never reaches the copy, so the backlight would stay
    off after a display wake. Call the same panel-wake hook from both direct flip paths.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: direct scanout restores the panel after a blank'
    if marker in text:
        return
    decl = 'extern "C" bool native_legacy_prepare_scanout(void);'
    require(text.count(decl) == 1, 'display pace declaration missing')
    text = text.replace(decl, decl + '\nextern "C" void native_legacy_panel_frame_observed(void);', 1)
    anchor = '        flip(directSlots[slot].iova,stride,&directSlots[slot]);directBoot=false;\n'
    require(text.count(anchor) == 1, 'display staged flip anchor missing')
    text = text.replace(anchor, anchor + '        /* TB710FU iPadOS 27: direct scanout restores the panel after a blank. */\n'
        '        native_legacy_panel_frame_observed();\n', 1)
    anchor2 = '                flip(directSlots[slot].iova,uint32_t(sourceStride),&directSlots[slot]);directBoot=false;\n'
    require(text.count(anchor2) == 1, 'display direct flip anchor missing')
    text = text.replace(anchor2, anchor2 + '                /* TB710FU iPadOS 27: direct scanout restores the panel after a blank. */\n'
        '                native_legacy_panel_frame_observed();\n', 1)
    require(marker in text, 'display direct panel wake patch did not apply')
    source.write_text(text)

def patch_display_plane_layout():
    """Honour the IOSurface plane base offset in both scanout paths.

    Reference build-tb710fu-gop-display.py (PL181-191): an IOSurface's visible pixels can
    start at a non-zero plane base offset inside the backing descriptor (the plane table's
    getPlaneBase). The direct flip and the CPU copy both started at offset 0, so any
    surface with a plane offset (seen on app cold start and widget/IOSurface-backed cards)
    scanned out unrelated allocation bytes as garbage/white blocks. Resolve the plane base
    once per swap, validate the visible span against the descriptor, add the offset to the
    DPU IOVA and read the CPU copy from the same plane base. GopDisplayLayout.h holds the
    checked span/iova helpers; native_legacy_surface_base_offset() is defined in the generated
    LegacyDisplaySupport27.cpp because iPadOS's original family exposes no base-offset getter.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    header = ROOT / 'kits/tb710fu/GopDisplayLayout.h'
    if not header.is_file():
        header = Path(__file__).resolve().parents[1] / 'package/GopDisplayLayout.h'
    require(header.is_file(), 'display GopDisplayLayout.h missing')
    (OUT / 'GopDisplayLayout.h').write_bytes(header.read_bytes())
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: honour the IOSurface plane base offset in direct and CPU scanout'
    if marker in text:
        return

    inc_old = '#include "NativeLegacyRequest.h"\n'
    require(text.count(inc_old) == 1, 'display request include anchor missing')
    text = text.replace(inc_old, inc_old + '#include "GopDisplayLayout.h"\n', 1)

    decl_old = 'extern "C" uint64_t native_legacy_surface_stride(OSObject *),native_legacy_surface_allocation(OSObject *);\n'
    require(text.count(decl_old) == 1, 'display surface stride declaration missing')
    text = text.replace(decl_old, decl_old +
        '/* TB710FU iPadOS 27: honour the IOSurface plane base offset in direct and CPU scanout. */\n'
        'extern "C" uint64_t native_legacy_surface_base_offset(OSObject *);\n', 1)

    slot_struct_old = '''        uint64_t used,physical,midPhysical,lastPhysical,anchorPhysical;
        native_dpu::UbwcInfo ubwc;
    };'''
    require(text.count(slot_struct_old) == 1, 'display DirectSlot anchor missing')
    text = text.replace(slot_struct_old, '''        uint64_t used,physical,midPhysical,lastPhysical,anchorPhysical;
        native_dpu::UbwcInfo ubwc;
        uint64_t planeOffset;
    };''', 1)

    slot_init_old = '        slot={surface,memory,compMem,iova,count,directClock,firstPa,midPa,lastPa,anchorPa,ubwc};\n'
    require(text.count(slot_init_old) == 1, 'display direct slot anchor missing')
    text = text.replace(slot_init_old,
        '        slot={surface,memory,compMem,iova,count,directClock,firstPa,midPa,lastPa,anchorPa,ubwc,'
        'ubwc.active?0ull:native_legacy_surface_base_offset(surface)};\n', 1)

    validate_old = ('                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,\n'
                    '                           native_legacy_surface_stride(surface),\n'
                    '                           native_legacy_surface_allocation(surface),memory->getLength())) {\n')
    require(text.count(validate_old) == 1, 'display validate anchor missing')
    text = text.replace(validate_old,
        '                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,\n'
        '                           native_legacy_surface_stride(surface),\n'
        '                           native_legacy_surface_allocation(surface),memory->getLength()) &&\n'
        '                       tb710fu_gop_plane_span(native_legacy_surface_base_offset(surface),\n'
        '                           native_legacy_surface_stride(surface),srcRect[1]+srcRect[3],memory->getLength(),nullptr,nullptr)) {\n', 1)

    staged_old = ('        if(!memory || !memory->metaCast("IOMemoryDescriptor") ||\n'
                  '           !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||\n'
                  '           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||\n'
                  '           !nativeBgra(format,planes))return;\n'
                  '        const int slot=directSlot(surface,memory);\n'
                  '        if(slot<0 || slot==shownSlot || slot==pendingSlot)return;\n')
    require(text.count(staged_old) == 1, 'display staged validation anchor missing')
    text = text.replace(staged_old,
        '        if(!memory || !memory->metaCast("IOMemoryDescriptor") ||\n'
        '           !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||\n'
        '           !tb710fu_gop_plane_span(native_legacy_surface_base_offset(surface),sourceStride,height,memory->getLength(),nullptr,nullptr) ||\n'
        '           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||\n'
        '           !nativeBgra(format,planes))return;\n'
        '        const int slot=directSlot(surface,memory);\n'
        '        if(slot<0 || slot==shownSlot || slot==pendingSlot)return;\n'
        '        {\n'
        '            uint32_t planeIova=0;\n'
        '            if(!tb710fu_gop_plane_iova(directSlots[slot].iova,directSlots[slot].planeOffset,memory->getLength(),&planeIova))return;\n'
        '        }\n', 1)

    kick_validate_old = ('           !native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,sourceStride,allocation,memory->getLength()) ||\n'
                         '           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||\n')
    require(text.count(kick_validate_old) == 1, 'display kick validation anchor missing')
    text = text.replace(kick_validate_old,
        '           !native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,sourceStride,allocation,memory->getLength()) ||\n'
        '           !tb710fu_gop_plane_span(native_legacy_surface_base_offset(surface),sourceStride,srcRect[1]+srcRect[3],memory->getLength(),nullptr,nullptr) ||\n'
        '           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||\n', 1)

    stride_old = ('        uint64_t sourceStride=native_legacy_surface_stride(surface);\n'
                  '        uint64_t allocation=native_legacy_surface_allocation(surface);\n')
    require(text.count(stride_old) == 1, 'display source stride anchor missing')
    text = text.replace(stride_old,
        '        uint64_t sourceStride=native_legacy_surface_stride(surface);\n'
        '        uint64_t sourceBaseOffset=native_legacy_surface_base_offset(surface);\n'
        '        uint64_t allocation=native_legacy_surface_allocation(surface);\n', 1)

    center_old = '                if(descriptor && offset+8<=descriptor->getLength() && descriptor->readBytes(offset,pixel,8)==8) {\n'
    require(text.count(center_old) == 1, 'display half center anchor missing')
    text = text.replace(center_old,
        '                if(descriptor && sourceBaseOffset<=descriptor->getLength() && offset+8<=descriptor->getLength()-sourceBaseOffset &&\n'
        '                   descriptor->readBytes(sourceBaseOffset+offset,pixel,8)==8) {\n', 1)

    staged_flip_old = ('        clearStaged();\n'
                       '        native_legacy_swap_stage(1);\n'
                       '        flip(directSlots[slot].iova,stride,&directSlots[slot]);directBoot=false;\n'
                       '        /* TB710FU iPadOS 27: direct scanout restores the panel after a blank. */\n'
                       '        native_legacy_panel_frame_observed();\n')
    require(text.count(staged_flip_old) == 1, 'display staged flip plane anchor missing')
    text = text.replace(staged_flip_old,
        '        clearStaged();\n'
        '        uint32_t planeIova=0;\n'
        '        if(!tb710fu_gop_plane_iova(directSlots[slot].iova,directSlots[slot].planeOffset,directSlots[slot].memory->getLength(),&planeIova)) {\n'
        '            untake(request);transferred=false;timedKickDeferred=false;kickSwapQueue();return;\n'
        '        }\n'
        '        native_legacy_swap_stage(1);\n'
        '        flip(planeIova,stride,&directSlots[slot]);directBoot=false;\n'
        '        /* TB710FU iPadOS 27: direct scanout restores the panel after a blank. */\n'
        '        native_legacy_panel_frame_observed();\n', 1)

    direct_old = ('            if(!gpuWrote(request,slot>=0?&directSlots[slot]:nullptr,&pendingE1)) {transferred=true;return;}\n'
                  '            if(slot>=0) {\n')
    require(text.count(direct_old) == 1, 'display direct slot guard anchor missing')
    text = text.replace(direct_old,
        '            if(!gpuWrote(request,slot>=0?&directSlots[slot]:nullptr,&pendingE1)) {transferred=true;return;}\n'
        '            uint32_t planeIova=0;\n'
        '            if(slot>=0 && tb710fu_gop_plane_iova(directSlots[slot].iova,directSlots[slot].planeOffset,memory->getLength(),&planeIova)) {\n', 1)
    direct_flip_old = ('                flip(directSlots[slot].iova,uint32_t(sourceStride),&directSlots[slot]);directBoot=false;\n'
                       '                /* TB710FU iPadOS 27: direct scanout restores the panel after a blank. */\n'
                       '                native_legacy_panel_frame_observed();\n')
    require(text.count(direct_flip_old) == 1, 'display direct flip plane anchor missing')
    text = text.replace(direct_flip_old,
        '                flip(planeIova,uint32_t(sourceStride),&directSlots[slot]);directBoot=false;\n'
        '                /* TB710FU iPadOS 27: direct scanout restores the panel after a blank. */\n'
        '                native_legacy_panel_frame_observed();\n', 1)

    map_old = ('        IOMemoryMap *source=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);\n'
               '        if(!source || !source->getVirtualAddress() || source->getLength()<allocation) {\n'
               '            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNoMemory,request,0);return;\n'
               '        }\n'
               '        flush_dcache64((addr64_t)source->getVirtualAddress(),(unsigned)source->getLength(),false);\n')
    require(text.count(map_old) == 1, 'display source map anchor missing')
    text = text.replace(map_old,
        '        IOMemoryMap *source=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);\n'
        '        if(!source || !source->getVirtualAddress() || source->getLength()<allocation) {\n'
        '            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNoMemory,request,0);return;\n'
        '        }\n'
        '        uint64_t sourceOffset=0,sourceBytes=0;\n'
        '        const uintptr_t sourceAddress=(uintptr_t)source->getVirtualAddress();\n'
        '        if(!tb710fu_gop_plane_span(sourceBaseOffset,sourceStride,srcRect[1]+srcRect[3],source->getLength(),&sourceOffset,&sourceBytes) ||\n'
        '           sourceOffset>UINTPTR_MAX-sourceAddress) {\n'
        '            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;\n'
        '        }\n'
        '        const void *sourcePixels=(const void *)(sourceAddress+sourceOffset);\n'
        '        flush_dcache64((addr64_t)source->getVirtualAddress(),(unsigned)source->getLength(),false);\n', 1)

    scaled_old = ('                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,\n'
                  '                srcRect,dstRect,half?1:0,half?halfTable():nullptr,0xff000000U);\n')
    require(text.count(scaled_old) == 1, 'display scaled blit anchor missing')
    text = text.replace(scaled_old,
        '                sourcePixels,sourceBytes,sourceStride,\n'
        '                srcRect,dstRect,half?1:0,half?halfTable():nullptr,0xff000000U);\n', 1)

    half_old = ('            if(!convertHalfRows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,\n'
                '                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {\n')
    require(text.count(half_old) == 1, 'display half copy anchor missing')
    text = text.replace(half_old,
        '            if(!convertHalfRows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,\n'
        '                sourcePixels,sourceBytes,sourceStride,width,height)) {\n', 1)

    layout_old = ('        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n'
                  '            bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),\n'
                  '            source->getLength(),sourceStride,width,height)) {\n')
    require(text.count(layout_old) == 1, 'display copy layout anchor missing')
    text = text.replace(layout_old,
        '        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n'
        '            bootMapping->getLength(),video.v_rowBytes,sourcePixels,\n'
        '            sourceBytes,sourceStride,width,height)) {\n', 1)

    diff_old = ('                stored=native_legacy_copy_diff(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n'
                '                    bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),\n'
                '                    source->getLength(),sourceStride,width,height,shadow,shadowValid);\n')
    require(text.count(diff_old) == 1, 'display copy diff anchor missing')
    text = text.replace(diff_old,
        '                stored=native_legacy_copy_diff(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n'
        '                    bootMapping->getLength(),video.v_rowBytes,sourcePixels,\n'
        '                    sourceBytes,sourceStride,width,height,shadow,shadowValid);\n', 1)

    pixels_old = ('            if(!native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n'
                  '                bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),\n'
                  '                source->getLength(),sourceStride,width,height)) {\n')
    require(text.count(pixels_old) == 1, 'display copy pixels anchor missing')
    text = text.replace(pixels_old,
        '            if(!native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),\n'
        '                bootMapping->getLength(),video.v_rowBytes,sourcePixels,\n'
        '                sourceBytes,sourceStride,width,height)) {\n', 1)

    require(marker in text, 'display plane layout patch did not apply')
    source.write_text(text)

def patch_display_direct_pipes():
    """Flip every DPU pipe the boot loader drives, not only VIG0+VIG1.

    tb710fu's 3200x2000 dual-LM panel is scanned by more than two SSPP pipes (macOS
    reference build-tb710fu-gop-display.py: v36 flipped only the left half while the right
    half stayed on the UEFI splash). Probe the SSPPs whose source address sits inside the
    boot framebuffer and the active CTLs at startDirect(), then rewrite flip() to program
    each pipe with its recorded offset (delta) and flush every active CTL with the union
    mask. Also flip blank frames to the probed boot framebuffer/stride instead of the
    0xb8000000/0x2fa0 default, and make the latch wait test all active CTL flush registers.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: flip every active DPU pipe (4-pipe dual-LM scanout)'
    if marker in text:
        return
    fields_old = '    static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;\n'
    require(text.count(fields_old) == 1, 'display kVig anchor missing')
    fields_new = fields_old + '''    /* TB710FU iPadOS 27: flip every active DPU pipe (4-pipe dual-LM scanout). */
    struct TbDirectPipe { uint32_t addrOff; uint32_t strideOff; uint32_t delta; uint32_t flushBit; };
    TbDirectPipe tbDirectPipes[8]={};
    unsigned tbDirectPipeCount=0;
    uint32_t tbDirectFlushMask=0x3u;
    uint32_t tbDirectCtlFlush[4]={0x15018u,0,0,0};
    unsigned tbDirectCtlCount=1;
    uint32_t tbDirectBootIova=kBootIova;
    uint32_t tbDirectBootStride=kBootStride;
    void tbProbeDirectPipes() {
        PE_Video video={};
        uint32_t bootBase=kBootIova, bootEnd=kBootIova+0x2b00000u, bootStride=kBootStride;
        if(PE_current_console(&video)==0 && video.v_baseAddr && video.v_baseAddr<0x100000000ull) {
            bootBase=uint32_t(video.v_baseAddr);
            bootStride=uint32_t(video.v_rowBytes);
            uint64_t span=uint64_t(video.v_height)*uint64_t(video.v_rowBytes);
            if(span<0x2b00000ull) span=0x2b00000ull;
            bootEnd=bootBase+uint32_t(span);
        }
        tbDirectBootIova=bootBase; tbDirectBootStride=bootStride;
        struct SsppInfo { uint32_t off; uint32_t bit; const char *name; };
        static constexpr SsppInfo kSspps[]={
            {0x4000u,1u<<0,"VIG0"},{0x6000u,1u<<1,"VIG1"},
            {0x8000u,1u<<2,"VIG2"},{0xa000u,1u<<18,"VIG3"},
            {0x24000u,1u<<11,"DMA0"},{0x26000u,1u<<12,"DMA1"},
            {0x28000u,1u<<24,"DMA2"},{0x2a000u,1u<<25,"DMA3"},
            {0x2c000u,1u<<13,"DMA4"},{0x2e000u,1u<<14,"DMA5"},
        };
        tbDirectPipeCount=0; tbDirectFlushMask=0;
        for(const auto &s : kSspps) {
            const uint32_t a0=mdp[(s.off+0x14u)/4u], st0=mdp[(s.off+0x24u)/4u]&0xffffu;
            if(a0>=bootBase && a0<bootEnd && tbDirectPipeCount<8) {
                tbDirectPipes[tbDirectPipeCount++]={s.off+0x14u,s.off+0x24u,a0-bootBase,s.bit};
                tbDirectFlushMask|=s.bit;
                printf("TB710FU GopDisplay: direct pipe %s rec0 off=%x addr=%08x delta=%x stride=%u bit=%08x\\n",
                       s.name,s.off,a0,a0-bootBase,st0,s.bit);
            }
            const uint32_t a1=mdp[(s.off+0x1cu)/4u], st1=mdp[(s.off+0x28u)/4u]&0xffffu;
            const uint32_t mr=mdp[(s.off+0x170u)/4u];
            if(a1>=bootBase && a1<bootEnd && ((mr&1u) || (bootStride && st1==bootStride)) && tbDirectPipeCount<8) {
                tbDirectPipes[tbDirectPipeCount++]={s.off+0x1cu,s.off+0x28u,a1-bootBase,s.bit};
                tbDirectFlushMask|=s.bit;
                printf("TB710FU GopDisplay: direct pipe %s rec1 off=%x addr=%08x delta=%x stride=%u mr=%x bit=%08x\\n",
                       s.name,s.off,a1,a1-bootBase,st1,mr,s.bit);
            }
        }
        tbDirectCtlCount=0;
        for(unsigned c=0;c<4;++c) {
            const uint32_t base=0x15000u+c*0x1000u;
            const uint32_t intf=mdp[(base+0xf4u)/4u];
            if(intf && tbDirectCtlCount<4) {
                tbDirectCtlFlush[tbDirectCtlCount++]=base+0x18u;
                printf("TB710FU GopDisplay: direct ctl%u active intf=%08x flush_off=%x\\n",c,intf,base+0x18u);
            }
        }
        if(tbDirectCtlCount==0) { tbDirectCtlFlush[0]=kCtlFlush; tbDirectCtlCount=1; }
        if(tbDirectPipeCount==0) {
            tbDirectPipes[0]={0x4014u,0x4024u,0,1u<<0};
            tbDirectPipes[1]={0x6014u,0x6024u,0,1u<<1};
            tbDirectPipeCount=2; tbDirectFlushMask=0x3u;
            printf("TB710FU GopDisplay: direct pipe fallback VIG0+VIG1 boot=%08x..%08x\\n",bootBase,bootEnd);
        }
    }
'''
    text = text.replace(fields_old, fields_new, 1)

    start_old = ('        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());\n'
                 '        if(const NativeDpuBackendOps *ops=__atomic_load_n(&gDpuBackendOps,__ATOMIC_ACQUIRE)) {')
    require(text.count(start_old) == 1, 'display startDirect anchor missing')
    start_new = ('        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());\n'
                 '        tbProbeDirectPipes();\n'
                 '        printf("TB710FU GopDisplay: direct live pipes=%u mask=%08x ctls=%u boot=%08x/%u\\n",\n'
                 '               tbDirectPipeCount,tbDirectFlushMask,tbDirectCtlCount,tbDirectBootIova,tbDirectBootStride);\n'
                 '        if(const NativeDpuBackendOps *ops=__atomic_load_n(&gDpuBackendOps,__ATOMIC_ACQUIRE)) {')
    text = text.replace(start_old, start_new, 1)

    flip_old = '''        for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=effStride&0xffff;}
        __asm__ volatile("dsb sy" ::: "memory");
        mdp[kCtlFlush/4]=0x3;
        __asm__ volatile("dsb sy" ::: "memory");
        if(gopHwVblank && &sheng_dpu_vblank_arm)sheng_dpu_vblank_arm(true);'''
    require(text.count(flip_old) == 1, 'display flip anchor missing')
    flip_new = '''        if(tbDirectPipeCount) {
            for(unsigned i=0;i<tbDirectPipeCount;++i) {
                const TbDirectPipe &p=tbDirectPipes[i];
                mdp[p.addrOff/4u]=iova+p.delta;
                mdp[p.strideOff/4u]=(mdp[p.strideOff/4u]&0xffff0000u)|(effStride&0xffffu);
            }
        } else {
            for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=effStride&0xffff;}
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if(tbDirectCtlCount) {
            for(unsigned c=0;c<tbDirectCtlCount;++c) mdp[tbDirectCtlFlush[c]/4u]=tbDirectFlushMask;
        } else {
            mdp[kCtlFlush/4]=0x3;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if(gopHwVblank && &sheng_dpu_vblank_arm)sheng_dpu_vblank_arm(true);'''
    text = text.replace(flip_old, flip_new, 1)

    latch_old = ('        const uint32_t flush=mdp[kCtlFlush/4];\n'
                 '        bool pending=(flush&0x3)!=0;\n')
    require(text.count(latch_old) == 1, 'display latchTick anchor missing')
    latch_new = ('        uint32_t flush=0;\n'
                 '        for(unsigned c=0;c<tbDirectCtlCount;++c) flush|=mdp[tbDirectCtlFlush[c]/4u];\n'
                 '        bool pending=(flush&tbDirectFlushMask)!=0;\n')
    text = text.replace(latch_old, latch_new, 1)

    boot_old = '        flip(kBootIova,kBootStride);directBoot=true;shownSlot=-1;\n'
    require(text.count(boot_old) == 1, 'display directToBoot anchor missing')
    boot_new = '        flip(tbDirectBootIova,tbDirectBootStride);directBoot=true;shownSlot=-1;\n'
    text = text.replace(boot_old, boot_new, 1)

    require(marker in text, 'display direct pipes patch did not apply')
    source.write_text(text)

def patch_display_refresh_properties():
    """Publish IOMFBDisplayRefresh at the measured panel rate and report it as fixed cadence.

    NativeLegacyDisplay's registerService only calls the family's
    setDisplayRefreshProperties when vsync asks for more than 60 Hz, and
    getRefreshAttributes leaves the maximum interval at 1/24 s unless vsync-fixed=1 is on
    the command line. TB710FU boots at a native 120 Hz scanout, so always publish the
    primary display's refresh properties at the measured rate and report the maximum
    interval equal to the minimum (fixed 120 Hz) without needing another boot argument.
    The macOS reference (GopDisplaySupport 3a79d6c) calls setDisplayRefreshProperties
    unconditionally on startDisplay and runs with vsync=120 vsync-fixed=1.
    """
    source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
    text = source.read_text()
    marker = 'TB710FU iPadOS 27: publish IOMFBDisplayRefresh at the measured panel rate'
    if marker in text:
        return
    old = ('        unsigned hz=native_legacy_refresh_hz();\n'
           '        if(primary && hz>60 && hz<=240)native_legacy_set_refresh_properties(this);\n')
    require(text.count(old) == 1, 'display refresh property anchor missing')
    new = ('        /* TB710FU iPadOS 27: publish IOMFBDisplayRefresh at the measured panel rate. */\n'
           '        (void)native_legacy_refresh_hz();\n'
           '        if(primary)native_legacy_set_refresh_properties(this);\n')
    text = text.replace(old, new, 1)
    locked_old = '        unsigned locked=0;PE_parse_boot_argn("vsync-fixed",&locked,sizeof(locked));\n'
    require(text.count(locked_old) == 1, 'display refresh locked anchor missing')
    text = text.replace(locked_old,
        '        /* TB710FU iPadOS 27: fixed cadence at the measured panel rate by default. */\n'
        '        unsigned locked=1;PE_parse_boot_argn("vsync-fixed",&locked,sizeof(locked));\n', 1)
    require(marker in text, 'display refresh property patch did not apply')
    source.write_text(text)

if not MACOS:
    patch_display_optional_hooks()
    patch_display_copy_fence_wait()
    patch_display_scanout_pacing()
    patch_display_direct_panel_wake()
    patch_display_plane_layout()
    patch_display_direct_pipes()
    patch_display_refresh_properties()
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')



def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

# The board probe and the owned support code, compiled with the kernel's own C++ flags.
r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
source = ROOT / 'kits/tb710fu/LegacyDisplayProbe.cpp'


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    cmd = [f'--target={TRIPLE}' if v.startswith('--target=') else v for v in cmd]
    run(cmd, cwd=r['directory'])


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json'):
    """A C board core with the flags of one kernel C file (osfmk for the cores, bsd for the VFS readers)."""
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(ROOT / 'kits/tb710fu')]
    cmd = [f'--target={TRIPLE}' if v.startswith('--target=') else v for v in cmd]
    run(cmd, cwd=rc['directory'])


compile_cpp(source, OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py. The iPadOS 27 IOSurface has no allocation-size getter: bound the copy by the
// surface's memory descriptor instead. Board probes not yet built for iPadOS 27 start nothing.
#include <IOKit/IOMemoryDescriptor.h>
#include <mach/vm_types.h>
#include <vm/memory_types.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>
extern "C" void clean_dcache64(addr64_t,unsigned,int);
extern "C" vm_offset_t phystokv(uint64_t);
extern "C" boolean_t pmap_valid_address(uint64_t);
extern "C" unsigned int pmap_cache_attributes(ppnum_t);
extern "C" bool native_legacy_pages_uncached(const uint64_t *pages4k,unsigned count) {
    if(!pages4k || !count)return false;
    for(unsigned i=0;i<count;++i) {
        const uint64_t page=pages4k[i]&~0xfffull;
        if(!pmap_valid_address(page))continue;
        if(!(pmap_cache_attributes((ppnum_t)(page>>12))&VM_MEM_NOT_CACHEABLE))return false;
    }
    return true;
}
extern "C" void native_legacy_clean_direct_descriptor(IOMemoryDescriptor *memory,uint64_t offset,uint64_t bytes) {
    if(!memory || !bytes)return;
    const uint64_t total=memory->getLength();
    if(offset>=total)return;
    uint64_t end=offset+bytes;
    if(end<offset || end>total)end=total;
    __asm__ volatile("dsb sy" ::: "memory");
    for(uint64_t at=offset;at<end;) {
        IOByteCount segLen=0;
        const addr64_t pa=memory->getPhysicalSegment(at,&segLen,kIOMemoryMapperNone);
        if(!pa || !segLen)break;
        uint64_t take=segLen;
        if(take>end-at)take=end-at;
        if(pmap_valid_address(pa)) {
            uint64_t done=0;
            while(done<take) {
                const unsigned chunk=(take-done>0x100000u)?0x100000u:(unsigned)(take-done);
                const vm_offset_t kv=phystokv(pa+done);
                if(kv)clean_dcache64((addr64_t)kv,chunk,0);
                done+=chunk;
            }
        }
        at+=take;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
/* The original iPadOS family exposes width/height/stride/format/planes/descriptor (fields 0x58/0x60/0x68/
 * 0x80/0x98/0x30, verified from the reviewed 24A446 stubs), but no plane base offset. Read the IOSurface
 * plane table (count 0x98; table 0x180, allocation count 0x188, 56-byte entries, plane0 getPlaneBase at
 * +0x10, the same Darwin 27 layout GopDisplaySupport.cpp decodes from 26C5035r) and sanity-check the
 * offset against the surface's memory descriptor; an unexpected table yields 0 (no offset) instead of a
 * rejected swap. */
extern "C" uint64_t native_legacy_surface_base_offset(OSObject *surface) {
    if(!surface)return 0;
    uint32_t planeCount=0;
    memcpy(&planeCount,(const unsigned char *)surface+0x98u,sizeof(planeCount));
    if(!planeCount)return 0;
    uintptr_t planes=0;uint32_t allocCount=0;
    memcpy(&planes,(const unsigned char *)surface+0x180u,sizeof(planes));
    memcpy(&allocCount,(const unsigned char *)surface+0x188u,sizeof(allocCount));
    if(!planes || (planes>>48)!=0xffffull || !allocCount)return 0;
    uint64_t baseOffset=0;
    memcpy(&baseOffset,(const unsigned char *)planes+0x10u,sizeof(baseOffset));
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    if(!memory || baseOffset>=memory->getLength())return 0;
    return baseOffset;
}
// The board diagnostic page is not drawn on iPadOS 27: the keystore service's extension rows go nowhere.
extern "C" {char boot_progress_ext[8][48];}
// No boot progress animation runs on iPadOS 27: the scanout is always free and no pulse anchors to the framebuffer.
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
/* GopFramebuffer 53f49cd marks its optional board hooks weak_import; patch_display_optional_hooks()
 * drops the attribute and these strong fallbacks satisfy every hook this board has no driver for.
 * Hardware vblank reports unsupported, UBWC has no backend, and the per-surface fence falls back to
 * the exported global fence query. */
extern "C" int sheng_dpu_vblank_register(void (*)(void *),void *) {return -1;}
extern "C" void sheng_dpu_vblank_arm(bool) {}
extern "C" uint64_t sheng_dpu_vblank_last_abs(void) {return 0;}
extern "C" void sheng_gpu_note_display_wait(void) {}
extern "C" void sheng_display_standby_notify(bool) {}
extern "C" void sheng_display_standby_wait_awake(void) {}
extern "C" bool native_adreno_ring_done_lockfree(uint32_t *,uint32_t *) {return false;}
extern "C" bool native_adreno_both_rings_fences(uint32_t *,uint32_t *,uint32_t *,uint32_t *) {return false;}
extern "C" void native_adreno_scanout_released(void) {}
extern "C" bool native_dpu_ubwc_ready(void) {return false;}
extern "C" void native_dpu_set_scanout_slot(unsigned,uint64_t) {}
extern "C" bool native_dpu_retain_ubwc_companion(uint64_t,IOMemoryDescriptor **,uint32_t *,uint32_t *,uint32_t *,uint32_t *) {return false;}
extern "C" bool native_dpu_ubwc_companion_matches(uint64_t,const IOMemoryDescriptor *,bool) {return true;}
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
# The keystore state service (AppleKeyStoreState, with the software keybag) and its probe.
keystore_source = ROOT / 'kits/tb710fu/KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o', ('-Oz', '-I', str(ROOT / 'drivers/AppleKeyStoreState')))
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])
# SoftwareAES (IOAESAccelerator): AppleImage4 starts on /defaults and waits without a limit for an IOAESAccelerator
# service, holding IOKit busy so configd's InterfaceNamer, Settings (Preferences) and TimeSync stall for the 240 s quiet
# limit. The class ABI comes from the reviewed fixture of the same kernelcache: every NativeAES vtable entry carries the
# original slot's diversity, and referenced original IOAESAccelerator methods run at their fileset address plus the slide.
aes_objects = []
if not MACOS:
    AES_OUT = OUT / 'software-aes'
    AES_OUT.mkdir(parents=True, exist_ok=True)
    aes_abi_path = Path(__file__).resolve().with_name(f'software-aes-{BUILD}.json')
    require(aes_abi_path.is_file(), f'Missing SoftwareAES ABI fixture: {aes_abi_path}')
    aes_abi = json.loads(aes_abi_path.read_text())
    require(aes_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'AES fixture of the same collection')
    require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
    aes_dir = ROOT / 'kits/tb710fu/SoftwareAES'
    require((aes_dir / 'NativeAES.cpp').is_file(), 'Missing pinned SoftwareAES source in the device package')
    compile_cpp(aes_dir / 'NativeAES.cpp', AES_OUT / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1', '-I', str(aes_dir)))
    aes_raw = (AES_OUT / 'NativeAES.o').read_bytes()
    aes_found = object_symbols(aes_raw)
    aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
    aes_pure = int(aes_abi['pure_target'], 16)
    aes_base = aes_abi.get('base_slots', BASE)
    aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
    aes_vt = '__ZTV9NativeAES'
    aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
    aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
    require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)],
            f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
    aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
    for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
                f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
        if name.startswith(aes_own):
            continue
        if any(c in name for c in aes_family):
            require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
            require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                    f'{aes_vt} slot {i} ({name}) is the original entry')
        else:
            require(i < aes_base, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
    aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
    require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
    aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
    aes_text, aes_addresses = '.text\n.p2align 2\n', ''
    for name in sorted(aes_used):
        va = aes_bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            aes_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            aes_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            aes_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (AES_OUT / 'aes-bindings.S').write_text(aes_text)
    (AES_OUT / 'aes-addresses.S').write_text(aes_addresses)
    for stem in ('aes-bindings', 'aes-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', AES_OUT / (stem + '.S'), '-o', AES_OUT / (stem + '.o')])
    aes_late = AES_OUT / 'NativeAES.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp',
         AES_OUT / 'NativeAES.o', aes_late])
    aes_probe_source = ROOT / 'kits/tb710fu/SoftwareAesProbe.cpp'
    compile_cpp(aes_probe_source, AES_OUT / 'SoftwareAesProbe.o')
    netstack_source = ROOT / 'kits/tb710fu/NetworkStackProbe.cpp'
    compile_cpp(netstack_source, OUT / 'NetworkStackProbe.o')
    netstack_late = OUT / 'NetworkStackProbe.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NetworkStackProbe.cpp',
         OUT / 'NetworkStackProbe.o', netstack_late])
    aes_objects = [aes_late, AES_OUT / 'aes-bindings.o', AES_OUT / 'aes-addresses.o', AES_OUT / 'SoftwareAesProbe.o', netstack_late]
    print(f'SoftwareAES ({BUILD}): {len(aes_used)} original bindings, {aes_vt} matches all {len(aes_slots)} diversities')
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o', OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', keyevents_late, *aes_objects])
candidate_sources = [
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
    ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h',
    ROOT / 'drivers/GopFramebuffer/NativeLatchSchedule.h',
    ROOT / 'drivers/GopFramebuffer/NativeScanReturn.h',
    ROOT / 'drivers/GopFramebuffer/NativeSnapshotPin.h',
    ROOT / 'drivers/GopFramebuffer/NativeTimedPresent.h',
    ROOT / 'drivers/GopFramebuffer/NativeDpuBackend.h',
    ROOT / 'drivers/GopFramebuffer/NativeGpuTrace.h',
    ROOT / 'kits/tb710fu/GopDisplayLayout.h',
    source,
    ROOT / 'scripts' / ABI_PATH.name,
    keystore_source,
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreKeybagFile.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreIdentityFile.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreKeybag.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreCrypto.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreRefKey.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStorePasscodePolicy.h',
    ROOT / 'kits/tb710fu/NetworkStackProbe.cpp',
]
if not MACOS:
    candidate_sources += [
        ROOT / 'kits/tb710fu/SoftwareAES/NativeAES.cpp',
        ROOT / 'kits/tb710fu/SoftwareAES/OriginalAESABI.h',
        ROOT / 'kits/tb710fu/SoftwareAesProbe.cpp',
        Path(__file__).resolve().with_name(f'software-aes-{BUILD}.json'),
    ]
sources = [p for p in candidate_sources if p.is_file()]


def source_name(path):
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={source_name(p): sha(p) for p in sources}, generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'], compiled_object_sha256=sha(obj), archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()}, virtual_entries=len(slots), owned_entries=owned,
    inherited_native_entries=native, original_bindings='fixed-collection-addresses', original_instructions_modified=False), indent=2) + '\n')
print(f'Built the owned Legacy backend on the {BUILD} class: {len(owned)} owned, {len(native)} native, {len(bindings)} original bindings')
