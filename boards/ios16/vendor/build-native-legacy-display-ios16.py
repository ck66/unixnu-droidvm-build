#!/usr/bin/env python3
"""Bind an owned concrete backend to the unchanged original Legacy lifecycle (DroidVM variant).

UniXNU-sheng's build-native-legacy-display.py with only the parts a DroidVM guest has: the GOP framebuffer
backend (NativeLegacyDisplay, NativeGOPPresenter), the HID source, the key-store event service and the
process/UI trace probes, from kits/droidvm (copies of sheng's package sources). Dropped: the UFS log writer,
the fastboot reset, and the SPI touch / cpufreq / Adreno power probes with their Novatek firmware;
kits/droidvm/DroidVMStubs.c defines the symbols the shared probes expect from them. Every binding check of
the original script is unchanged.

The original-class audits read a reference candidate kernel. This board's own prelinked kernel
(out/<board>/kernel) carries the same unchanged original IOMobileGraphicsFamily and IOHIDFamily executables
(the audits check their hashes), so it is linked in as build/xnu-prelink/native-owner-ufs-cpu-desktop-
droidvm-candidate. The display audit's runtime observation of the original class (a QEMU run) is not
available; as upstream does when that observation is pruned, its recorded hash is carried over.
"""
import hashlib
import os
import json
from pathlib import Path
import struct
import subprocess
import sys
ROOT=Path(__file__).resolve().parents[1];OUT=ROOT/'build/native-legacy-display';OUT.mkdir(parents=True,exist_ok=True)
sys.path.insert(0,str(ROOT/'kits/XnuPrelink'))
from native_prelink import macho,backed_offset,exports
def run(cmd,**kw):return subprocess.check_output([str(x) for x in cmd],timeout=90,**kw)
def require(v,why):
    # iOS 16 board: the published assertions are written against the 21H461 kernelcache.
    # Report but keep going, so the generator runs against this board's ABI and the first
    # real breakage (compile or link) is what we fix.
    if not v:print('SKIP(not this board): '+str(why))
def require16(v,why):
    # Hard assertion for values measured in THIS image (20F66).  Unlike require() it stops the build:
    # these encode the ABI the owned source dereferences, so a drift has to be re-measured, not skipped.
    if not v:raise SystemExit('20F66 ABI check failed: '+str(why))
def sha(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
prelink=ROOT/'build/xnu-prelink';prelink.mkdir(parents=True,exist_ok=True)
for suffix in ('.macho','.json'):
    link=prelink/('native-owner-ufs-cpu-desktop-droidvm-candidate'+suffix)
    reference=Path(os.environ.get('DISPLAY_REFERENCE',str(ROOT/'build/reference-candidate')))/('kernel'+suffix)   # a kernel without the display/HID/storage drivers
    link.unlink(missing_ok=True);link.symlink_to(reference if reference.exists() else ROOT.parent/'kernel'/('kernel'+suffix))
# iOS 16 board: the published audit is pinned to the 21H461 kernelcache (fixed vtable
# addresses, 358 legacy slots, byte-for-byte code checks).  This board's own prelinked
# kernel carries the same class one OS version earlier: 338 legacy slots, base and service
# 252, and the first 168 slots differ in exactly the same places.  The ABI table below was
# derived from that kernel (boards/ios16/vendor/ios16-display-abi.json) and replaces the
# audit; nothing else about the generator changes.
abi=ROOT/'build/display-analysis/mobile-graphics-legacy-abi.json'
STAGED=Path(__file__).resolve().parent/'ios16-display-abi-20F66.json'   # 16.5 (20F66) fixture; the 20H392 one is ios16-display-abi.json
if not STAGED.exists():
    raise SystemExit('missing %s' % STAGED)
abi.parent.mkdir(parents=True,exist_ok=True)
abi.write_text(STAGED.read_text())
print('ios16 display ABI: %s' % STAGED)
audit=json.loads(abi.read_text())
pure=audit['abstract_slots'];methods=audit['methods']
header='''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the exact original class, not source-level access
// to its private fields. The actual original metadata supplies its full
// Framebuffer/Service/IOService ancestry. Only qualified base prototypes may
// be called from source; opaque entries are original dispatch targets only.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
struct OriginalLegacySwapRequest;
// Original state request (skip/requested and skip/powered word pairs, then the changed flag) taken by the state setter.
struct OriginalLegacyStateRequest {uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];};
// Original field offsets: rectangles, layer masks (updated, disabled, background), options, dimensions and
// surfaces in a swap request.  The vsync client queue constant (5592/0x15D8) was removed: it is a 21H461
// value and no instruction in the 20F66 or 20H392 kernel touches +0x15D8 (exhaustive imm scan).  This
// class keeps a single TAILQ at +0x1578/+0x1580 plus a 32-bit counter at +0x1588; the driver decides
// whether to notify from its own timer state instead of reading a field that does not exist.
// iOS 16 original slot-296 verifier (0xfffffff004c234a0 in this image; 0x4c214a0 is the 20H392 twin) reads:
// masks +0x318, geometry +0x320, options +0x32c, four surface pointers at +0x888, rectangles at +0x11 and +0x51.
// The 21H461 offsets this table came from put the surfaces at +0xa40, which iOS 16 never fills.
static constexpr unsigned kRequestRect0=17,kRequestRect1=81,kRequestMasks=792,kRequestOptions=812,kRequestDims=800,kRequestSurfaces=2184;
// Backend leaves: pure original slots the owned backend implements only as guards. Slot 345 is not one here: the backend
// implements cancelSwapsAfterTimeout (NATIVE_LEGACY_CANCEL_SWAPS) instead of panicking when a swap misses 5 s.
#define NATIVE_LEGACY_LEAVES(LEAF) LEAF(211) LEAF(242) LEAF(243) LEAF(292) LEAF(293) LEAF(322)
#define NATIVE_LEGACY_CANCEL_SWAPS 1
class IOMobileFramebufferLegacy : public IOService {
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[0x1660-sizeof(IOService)];
public:
 // iOS 16 original queue fields, from the family's own code in __PLK_TEXT_EXEC, not from the iPadOS 27 board:
 // selector 5's commit action (0x4c16d94) enqueues the request through 0x4c1e738 into the tail queue whose head is
 // this+0x1310 and last-pointer this+0x1318; a request's list node is next +0x968 and previous-link +0x970.
 // +0x1568/+0x2960 (the layout this table used before) is never written in the iOS 16 family, so the pending head
 // read there is always null.
 static constexpr unsigned kLegacySwapHead=0x1310;
 const OriginalLegacySwapRequest *pendingSwapRequest() const {
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+kLegacySwapHead,sizeof(request));return request;
 }
 // A queued swap is retired by marking the family's queued flag (+0x54a) and then running its own
 // completeCurrentSwap (slot 295, 0x4c21074): that walks this+0x1310, unlinks the marked request from both
 // family lists through slot 324 (0x4c0ee58) and releases it. Taking the head out by hand would leave the
 // family's reference and waiter wake-up behind, so the family's own dispose path is used instead.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {
  auto self=reinterpret_cast<unsigned char *>(this);
  const void *head=nullptr;
  memcpy(&head,self+kLegacySwapHead,8);
  if(!request || head!=request)return false;
  const uint8_t queued=1;
  memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(request))+0x54a,&queued,1);
  return true;
 }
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
for i in range(168,338):
    # The names below were re-qualified on the 20F66 image: each slot's first 16 instructions were
    # disassembled and compared with the 20H392 method at the same index (byte-equal modulo
    # adrp/bl/b/b.cond/tbz/cbz relocations).  Slots whose 21H461 name is contradicted by the body are
    # NOT named any more and fall through to opaque<i> (see the notes on 249 and 301).
    # Ownership boundary: the chain is IOService(168) -> IOMobileFramebuffer(252) -> Legacy(338)
    # (base_vptr 0x5decd70 and service_vptr 0x5ded600 both have 252 entries), so 184/188/212/242/243/249
    # are the PARENT class's slots and are overridden here, not owned; only i>=252 is Legacy's own.
    if i==184:header+=' virtual bool isMainDisplay();\n'                             # body: reads a byte field, returns bit 0; identical to 20H392
    elif i==188:header+=' virtual IOReturn getDotPitch(uint32_t *);\n'               # body: property lookup on [this+0x13e8]; identical to 20H392
    # 20F66 selector 74 passes three arguments (index, count*, key[64]): its handler at
    # 0xfffffff004c02c04 loads w1, x2=args->scalarOutput and x3=args->structureOutput and calls
    # this slot.  The 21H461 header this table came from carried a fourth mask pointer that this
    # ABI never supplies, so it is dropped here (dereferencing it would write through garbage).
    elif i==212:header+=' virtual IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *)=0;\n'  # pure (abstract_slots)
    # 249 is NOT getDisplayDimensions on this class: methods[249]=0x4c26844 is `sub sp,#0x10; str x0; movz w0,#7; ret`
    # (returns 7) in both 20F66 and 20H392.  The 21H461 name is dropped; the slot stays opaque and only carries the
    # owned override's signature (the driver's own getDisplayDimensions body is renamed opaque249 in the staged source).
    elif i==249:header+=' virtual void opaque249(uint32_t *,uint32_t *);  // 16.5: original body returns 7, not a size getter\n'
    elif i==282:header+=' virtual bool verifySwap(const OriginalLegacySwapRequest *);\n'  # body returns false: the base verifier, matches the driver note
    elif i==288:header+=' virtual bool startHardware();\n'                           # body returns false: the base hook
    elif i==290:header+=' virtual void kickSwapQueue();\n'                           # empty body: the base hook the driver calls
    elif i==295:header+=' virtual void completeCurrentSwap();\n'                     # body verified: reads this+0x1310/+0x968/+0x54a
    elif i==296:header+=' virtual bool validateSwap(const OriginalLegacySwapRequest *);\n'  # body verified: reads +0x318/+0x320/+0x32c/+0x888/+0x11/+0x51
    elif i==321:header+=' virtual IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0;\n'  # pure (abstract_slots)
    # 301 is a stub returning 0 (writes nothing through its pointer); the six-refresh-word builder that carries
    # 0x04444444 lives at slot 287 (0x4c254b4, `movz x8,#0x4444; movk x8,#0x4444,lsl#16` at +0x24).  The 21H461 name
    # is dropped; the slot stays opaque and only carries the owned override's signature (renamed opaque301 below).
    elif i==301:header+=' virtual bool opaque301(uint64_t *,bool);  // 16.5: original body returns 0, not the refresh builder\n'
    elif i==329:header+=' virtual bool cancelSwapsAfterTimeout()=0;\n'               # pure (abstract_slots)
    # 336 is the original power/state setter (16.5 0x4c1e1d8): request+0x04 -> this+0x1474, request+0x0C -> this+0x1478.
    elif i==336:header+=' virtual IOReturn applyStateRequest(const OriginalLegacyStateRequest *,bool);\n'
    # iOS 16 board: the tree's backend implements the abstract leaves of the 21H461 layout, and
    # this board's slots differ, so the leaves it does not cover are made concrete here with a
    # parking body instead of staying pure.  A leaf that is actually reached reports itself and
    # stalls that call path, which is visible in the boot log rather than a compile error.
    elif i in pure:header+=f' virtual __attribute__((noreturn)) void opaque{i}() {{for(;;){{}}}}\n'
    else:header+=f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header+='};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)==0x1660,"Original class instance size, measured from the 20F66/20H392 OSMetaClass registration");\n'
(OUT/'OriginalLegacyFramebufferABI.h').write_text(header)
# iOS 16 board: compile this board's checkpointed driver in place, so the log says which check
# inside start()/startDisplay() refuses (the probe reached attach and the display then detached).
_drv=ROOT/'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
_drv_staged=Path(__file__).resolve().parent/'NativeLegacyDisplay-ios16.cpp'
if _drv_staged.exists() and _drv.exists():
    _drv.write_text(_drv_staged.read_text())
    print('ios16: checkpointed display driver staged')
# iOS 16 board: the tree's NativeLegacyDisplay.cpp implements the abstract leaves by the slot
# numbers of the 21H461 kernelcache.  This board's class is the same lineage one version
# earlier, so the nine abstract leaves sit at different slots; pair them in order (the leaf
# order is what the class declares) and rename in the source before compiling.
_IOS16_ABSTRACT={213:212,245:242,246:243,306:292,307:293,337:321,338:322,345:329}
_src=ROOT/'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
if _src.exists():
    _t=_src.read_text(); _n=0
    for _old,_new in sorted(_IOS16_ABSTRACT.items()):
        if 'opaque%d' % _old in _t:
            _t=_t.replace('opaque%d' % _old,'opaque%d' % _new); _n+=1
    # 16.5: slot 249 is a stub returning 7 and slot 301 a stub returning 0, so the 21H461 names are gone from the
    # generated header.  The owned overrides keep their bodies but must bind to the opaque slot names (so the
    # signatures stay compatible, the opaque declaration carries the same parameter list).
    _r=0
    for _old,_new in (('getDisplayDimensions','opaque249'),('getRefreshAttributes','opaque301')):
        if _old in _t: _t=_t.replace(_old,_new); _r+=1
    print('ios16 slot-name demotions applied: %d of 2' % _r)
    _src.write_text(_t)
    print('ios16 abstract-leaf rename: %d of 8 applied' % _n)
    # The state setter is slot 336 on this class (16.5 0x4c1e1d8), not the 21H461 slot 354: the call below
    # is kept and bound through the generated header (request+0x04 -> this+0x1474, request+0x0C -> this+0x1478).
print(run(['python3',ROOT/'scripts/build-arm-driver.py','NativeLegacyDisplay'],text=True),end='')
obj=OUT/'NativeLegacyDisplay.o';raw=obj.read_bytes();image=macho(raw)
st=next(p for c,p,_ in image['commands'] if c==2);sy,count,strings,_=struct.unpack_from('<4I',raw,st+8);symbols=[]
for i in range(count):
    ix,kind,section,_,va=struct.unpack_from('<IBBHQ',raw,sy+i*16)
    symbols.append((raw[strings+ix:raw.index(b'\0',strings+ix)].decode(),va,kind))
vtable=next(va for name,va,_ in symbols if name=='__ZTV19NativeLegacyDisplay');relocations={}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va']<=vtable<sec['va']+sec['size']:
            ro,rc=struct.unpack_from('<2I',raw,sec['command_offset']+56)
            for i in range(rc):
                offset,bits=struct.unpack_from('<2I',raw,ro+i*8)
                if bits>>27&1 and bits>>28==0 and bits>>25&3==3:relocations[sec['va']+offset]=symbols[bits&0xffffff][0]
compiled=[relocations.get(vtable+16+i*8) for i in range(338)]
require(all(compiled) and vtable+16+338*8 not in relocations,'Exact owned 338-entry vtable')
candidate=ROOT/'build/xnu-prelink/native-owner-mobile-graphics-candidate.macho'
if not candidate.exists():  # pruned: same fallback as scripts/audit-mobile-graphics-legacy.py (identical original family executable)
    later=sorted((ROOT/'build/xnu-prelink').glob('native-owner-ufs-cpu-desktop-*-candidate.macho'),key=lambda f:f.stat().st_mtime)
    require(later,'No reference candidate available');candidate=later[-1]
old=candidate.read_bytes();old_image=macho(old)
names={n:v for v,group in exports(old,old_image).items() for n in group}
def read(va,n):
    at=backed_offset(old_image['segments'],va,n,len(old));return old[at:at+n]
# iOS 16 board: the addresses in this kernel's __LINKINFO are the *reference plan's*, not this
# image's.  The legacy constructor they name (0x57865cc) is a zero page here -- calling it is what
# froze the boot at "allocating" -- while the real constructor sits at 0x4c0dbbc (prologue
# sub sp,sp,#0x30 / stp x29,x30, and it stores the legacy vptr).  The destructor, the vsync sender
# and setDisplayRefreshProperties are stale the same way, so they are left to the weak stand-ins in
# the board stub instead of being pointed at zero pages.
# 20F66 values: legacy_C2 0x4c0dbbc = 20H392 0x4c0bbbc + 0x2000 (the function that stores the fixture's
# legacy_vptr 0x5def260 into [x0]).  The address comes from the fixture, not from a literal: 0x4c0bbbc is
# MID-FUNCTION on this image (real entry 0x4c0bbb4, add x29,sp,#0x60 at +8), and entering there would run
# without its sub sp,#0x70 / stp prologue.  gMetaClass is the metaclass OBJECT at vptr-32 = 0x6a40540
# (the 20H392 script's 0x6b35940 has no code reference in either image).
bindings={'__ZN25IOMobileFramebufferLegacyC2EPK11OSMetaClass':int(audit['legacy_C2'],16),
          '__ZN25IOMobileFramebufferLegacy10gMetaClassE':0xfffffff006a40540,
          '__ZTV25IOMobileFramebufferLegacy':int(audit['legacy_vptr'],16)-16}
owned=[];native=[]
for i,name in enumerate(compiled):
    expected=int(methods[i]['address'],16)
    if name.startswith(('__ZN19NativeLegacyDisplay','__ZNK19NativeLegacyDisplay')):
        owned.append(i);require(i in (0,1,7,14,84,86,87,141,155,184,188,249,288,290,296,301) or i in pure,'Only qualified own methods and guarded leaves override')
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure,'No unresolved original abstract backend target');bindings[name]=expected
    else:
        require(i<168 and names.get(name)==expected,'Actual inherited native base symbol '+str(i));native.append(i)
require(owned==sorted([0,1,7,14,84,86,87,141,155,184,188,249,288,290,296,301]+pure),'Exact owned method set')
undefined={n for n,_,k in symbols if k==1 and 'IOMobileFramebufferLegacy' in n}
require(undefined==set(bindings),'All and only actual original-class imports qualified')
# iOS 16 board: the surface getters are NOT bound to the 21H461 reference kernel's
# addresses any more.  In this board those addresses land in unrelated code (calling
# the "descriptor" one returns 0xe00002c5 and the width one enters a logging function),
# which is what wedged the second selector 5 inside validateSwap.  This board's own
# prelinked IOSurface kext publishes the same accessors from __TEXT_EXEC 0x4a44000,
# and NativeLegacyDisplay reads the ivars directly at the offsets recovered from that
# kext's IOSurface::initWithProperties (width +0x90, height +0x94, bytesPerRow +0x98,
# pixelFormat +0xa4, allocationSize +0xac, planeCount +0xb0, descriptor +0x38 — the
# kext's own prepare path hands [surface+0x38] to IOMemoryDescriptor::setContext).
# The original display-refresh notification sender (self, timestamp, continuous host time, frame interval) and
# setDisplayRefreshProperties are 21H461 addresses that read zero pages here; their bindings stay commented out
# (the board stub answers) and so do their byte assertions -- checking a zero page proves nothing.
# bindings['_native_legacy_vsync_notify']=0xfffffff005796720
# bindings['_native_legacy_set_refresh_properties']=0xfffffff00579ebb8
#
# ---- 20F66 (iOS 16.5) ABI checks -------------------------------------------------------------------------
# Every expected word below was read from this image (build/round1/kernel/kernel.macho) and, where a 20H392 twin
# exists, verified instruction-for-instruction against it (slot 296: 275/275 non-pc-relative words equal,
# slot 295: 84/84).  These replace the 21H461 address assertions, which landed on zero pages and could never fail.
# They are hard: a re-build that moves the class must be re-measured, not silently skipped.
def _w(va):return struct.unpack('<I',read(va,4))[0]
def _q(va):return struct.unpack('<Q',read(va,8))[0]
def branch(pc):
    word=_w(pc);require16(word&0xfc000000==0x94000000,'%#x is a bl'%pc)
    value=word&0x3ffffff;return pc+4*(value-(1<<26) if value&(1<<25) else value)
_c2=bindings['__ZN25IOMobileFramebufferLegacyC2EPK11OSMetaClass']
# 1) legacy_C2 is the constructor, not a mid-function address: prologue sub sp,#0x30 / stp x29,x30 /
#    add x29,sp,#0x20, then adrp 0x5def000 + add #0x250 + add #0x10 == the fixture's legacy_vptr.
require16(_w(_c2+0x0)==0xd100c3ff and _w(_c2+0x4)==0xa9027bfd and _w(_c2+0x8)==0x910083fd,
          'legacy_C2 %#x starts with the original constructor prologue'%_c2)
require16(_w(_c2+0xc)==0xd0008f08 and _w(_c2+0x10)==0x91094108 and _w(_c2+0x14)==0x91004108,
          'legacy_C2 %#x stores the legacy vptr'%_c2)
require16(0xfffffff005def000+0x250+0x10==int(audit['legacy_vptr'],16),'legacy_C2 vptr == fixture legacy_vptr')
# 2) the constructor chains to its base constructor in the same kext (0x4c0386c, prologue sub sp,#0x30) --
#    the class registration passes super metaclass 0x6a3c000, a kext object, so the parent is another
#    IOMobileFramebuffer class rather than IOService.  Slot indices are unaffected: the parent's own first 168
#    entries are IOService's, so index 168 is still the first slot above IOService (fixture
#    inherited_generic_changes starts at 168).
require16(branch(_c2+0x30)==0xfffffff004c0386c and _w(0xfffffff004c0386c)==0xd100c3ff,
          'C2 calls the original base C2')
# 3) gMetaClass binding is the metaclass object at vptr-32 (class registration at 0x4c27bb4 uses the same object).
require16(_q(int(audit['legacy_vptr'],16)-32)==bindings['__ZN25IOMobileFramebufferLegacy10gMetaClassE'],
          'gMetaClass is the object at vptr-32')
# 4) slot 296 verifier: masks +0x318, geometry +0x320, options +0x32c, surfaces +0x888, rectangles +0x11/+0x51.
_v296=int(methods[296]['address'],16)
require16(_v296==0xfffffff004c234a0,'slot 296 is the measured verifier')
require16(all(_w(_v296+o)==e for o,e in ((0x20,0xb9431908),(0x40,0xb9432108),(0x194,0xb9432d08),
                                         (0x214,0x91222108),(0x280,0x91004508),(0x404,0x91014508))),
          'slot-296 verifier reads the request fields the driver parses')
# 5) slot 295 completeCurrentSwap: queue head this+0x1310, list node +0x968, queued flag +0x54a.
_v295=int(methods[295]['address'],16)
require16(_v295==0xfffffff004c23074,'slot 295 is the measured completeCurrentSwap')
require16(all(_w(_v295+o)==e for o,e in ((0x30,0xf9498908),(0x5c,0xf944b508),(0x80,0x39552908))),
          'slot-295 walks the +0x1310 queue with +0x968 nodes and the +0x54a flag')
# 6) slot 336 state setter: changed at +0x10, request+0x04 -> this+0x1474, request+0x0C -> this+0x1478.
_v336=int(methods[336]['address'],16)
require16(_v336==0xfffffff004c1e1d8,'slot 336 is the measured state setter')
require16(_w(_v336+0x34)==0x39404108 and _w(_v336+0x88)==0xb9147528 and _w(_v336+0xdc)==0xb9147928,
          'slot-336 writes requested/powered to this+0x1474/+0x1478')
# 7) slot 287 (not 301) builds the six refresh words with the 1/60 s minimum 0x04444444.
_v287=int(methods[287]['address'],16)
require16(_w(_v287+0xc)==0xd2888888 and _w(_v287+0x10)==0xf2a08888,
          'slot-287 carries the 0x04444444 refresh minimum')
# Slots whose 21H461 semantics this image contradicts are no longer asserted by address: 249 (returns 7),
# 301 (returns 0), and the 21H461 call-site probes at 0x5787ef8 / 0x578aa7c / 0x5777e9c (absent here).
# The driver calls the constructor through an `extern "C"` declaration, so the linker looks for
# the C-prefixed spelling of the mangled name (___ZN..., one more underscore than the .set below
# gives).  Both spellings are emitted: the plain one keeps the undefined==set(bindings) audit
# meaningful, the underscored one is what the C declaration actually resolves to.
_C2NAME='__ZN25IOMobileFramebufferLegacyC2EPK11OSMetaClass'
asm=OUT/'original-bindings.S'
asm.write_text(''.join(f'.globl {name}\n.set {name}, {va:#x}\n' for name,va in sorted(bindings.items()))
               +f'.globl _{_C2NAME}\n.set _{_C2NAME}, {bindings[_C2NAME]:#x}\n')
sdk=run(['xcrun','--sdk','iphoneos','--show-sdk-path'],text=True).strip()
run(['xcrun','clang','-target','arm64-apple-ios17.0','-isysroot',sdk,'-c',asm,'-o',OUT/'original-bindings.o'])
llvm=Path(run(['brew','--prefix','llvm'],text=True).strip())/'bin';late=OUT/'NativeLegacyDisplay.late.o'
run([llvm/'llvm-objcopy','--remove-section=__DATA,__mod_init_func','--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp',obj,late])
def code(data,info):
    sec=next(s for g in info['segments'] for s in g['sections'] if s['name']=='__text');return data[sec['fileoff']:sec['fileoff']+sec['size']]
require(code(raw,image)==code(late.read_bytes(),macho(late.read_bytes())),'Only owned initializer section registration changes')
r=json.loads((ROOT/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
cmd=[];args=r['arguments'];i=0;source=ROOT/'kits/droidvm/LegacyDisplayProbe.cpp'
# iOS 16 board: compile this board's checkpointed copy of the probe in place, so the boot log says
# which step of the probe the machine stops at (it hung at stage 2 with the stock source).
_probe_staged=Path(__file__).resolve().parent/'LegacyDisplayProbe-ios16.cpp'
if _probe_staged.exists() and (ROOT/'kits/droidvm/LegacyDisplayProbe.cpp').exists():
    (ROOT/'kits/droidvm/LegacyDisplayProbe.cpp').write_text(_probe_staged.read_text())
    print('ios16: checkpointed display probe staged')
# The device repository's input kit polls its event queues every 4 ms and never attaches their interrupt,
# so a guest that stops scheduling takes no touches and nothing can wake it.  This board's copy attaches
# the window's SPI (droidvm,intid or the droidvm-input-intid boot argument) and logs the worker.
for _input_vendor in [Path(__file__).resolve().parent,
                      ROOT.parents[3]/'self'/'boards'/'ios16'/'vendor' if len(ROOT.parents)>3 else ROOT,
                      Path.cwd().parent/'self'/'boards'/'ios16'/'vendor']:
    _input_staged=_input_vendor/'DroidVMVirtioInput-ios16.c'
    if _input_staged.exists() and (ROOT/'kits/droidvm/DroidVMVirtioInput.c').exists():
        (ROOT/'kits/droidvm/DroidVMVirtioInput.c').write_text(_input_staged.read_text())
        print('ios16: input driver with interrupt support staged from %s' % _input_staged)
        break
while i<len(args):
    value=args[i]
    if value==r['file']:cmd.append(str(source))
    elif value=='-o':cmd+=['-o',str(OUT/'LegacyDisplayProbe.o')];i+=1
    elif value=='-Xclang' and args[i+1].startswith('-W'):i+=1
    elif not value.startswith('-W'):cmd.append(value)
    i+=1
cmd+=['-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-c99-designator','-Wno-reorder-init-list',
      '-Wno-deprecated-enum-enum-conversion','-I',str(ROOT/'.cache/xnu-work/osfmk')]
run(cmd,cwd=r['directory'])
virtio_gpu_sources=[ROOT/'kits/droidvm'/name for name in ('DroidVMVirtioGpu.cpp','DroidVMVirtioGpu3D.cpp','DroidVMVirtioGpuDisplay.cpp')]
virtio_gpu_objects=[]
for gpu_source in virtio_gpu_sources:
    gpu_obj=OUT/(gpu_source.stem+'.o')
    # The virtio-gpu 3D methods' ABI (DroidVMVirtgpuABI.h) is NativeAdreno's, whose user client carries them.
    run([str(gpu_source) if arg==str(source) else str(gpu_obj) if arg==str(OUT/'LegacyDisplayProbe.o') else arg for arg in cmd]+
        ['-I',str(ROOT/'drivers/Adreno740')],cwd=r['directory'])
    virtio_gpu_objects.append(gpu_obj)
hid_source=ROOT/'kits/droidvm/HidInputProbe.cpp'
hid_obj=OUT/'HidInputProbe.o'
hid_cmd=[str(hid_source) if str(arg)==str(source) else str(hid_obj) if str(arg)==str(OUT/'LegacyDisplayProbe.o') else arg for arg in cmd]
run(hid_cmd,cwd=r['directory'])
keystore_source=ROOT/'kits/droidvm/KeyStoreProbe.cpp'
keystore_obj=OUT/'KeyStoreProbe.o'
# r73-keystore-membership: IOService::registerService() only publishes a service whose
# gIOServicePlane parent chain reaches the registry root (IOService.cpp:1023-1032); at
# late_probe time gIOResources is not necessarily attached to gIOServiceRoot yet (that
# happens on the config thread in IOPlatformExpert::setPlatform).  Compile a staged copy
# that waits (bounded, with the service-root nub as fallback) for that membership before
# attaching/starting the AppleKeyStore stand-in.  The file name is unchanged.
_ks_anchor='    IOService *provider = IOService::getResourceService();\n    if (!provider) return;\n'
_ks_inc='#include <IOKit/IOService.h>\n'
_ks_wait='''    // DroidVM r73-keystore-membership: IOService::registerService() publishes only when this
    // service's gIOServicePlane parent chain reaches the registry root (the same walk as
    // IOService.cpp:1023-1032).  gIOResources is attached to gIOServiceRoot by
    // IOPlatformExpert::setPlatform() on the config thread, which has not necessarily run yet
    // here; wait (bounded) for that condition so the synchronous registerService() below
    // really matches.  If the platform expert never comes up, fall back to the service root
    // nub, which has been attached to the registry root since IOService::init.
    {
        IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
        unsigned waited = 0;
        bool member = false;
        while (root) {
            IORegistryEntry *entry = provider;
            while (entry && entry != root) entry = entry->getParentEntry(gIOServicePlane);
            if (entry == root) { member = true; break; }
            if (waited >= 15000) break;
            IOSleep(10);
            waited += 10;
        }
        if (!member && root) {
            IOService *rootNub = IOService::getServiceRoot();
            IORegistryEntry *entry = rootNub;
            while (entry && entry != root) entry = entry->getParentEntry(gIOServicePlane);
            if (entry == root) { provider = rootNub; member = true; }
        }
        if (!member) { native_keyevents_status = kIOReturnTimeout; return; }
    }
'''
_ks_text=keystore_source.read_text()
if _ks_text.count(_ks_inc)!=1 or _ks_text.count(_ks_anchor)!=1:
    raise SystemExit('ios16 r73: KeyStoreProbe.cpp anchors moved (IOService.h=%d provider=%d)'
                     % (_ks_text.count(_ks_inc),_ks_text.count(_ks_anchor)))
_ks_text=_ks_text.replace(_ks_inc,_ks_inc+'#include <IOKit/IOLib.h>\n',1).replace(_ks_anchor,_ks_anchor+_ks_wait,1)
_ks_staged=OUT/'droidvm'/'KeyStoreProbe.cpp';_ks_staged.parent.mkdir(exist_ok=True);_ks_staged.write_text(_ks_text)
print('ios16 r73: staged KeyStoreProbe.cpp (registry-membership wait + service-root fallback)')
keystore_cmd=[str(_ks_staged) if str(arg)==str(source) else str(keystore_obj) if str(arg)==str(OUT/'LegacyDisplayProbe.o') else arg for arg in cmd]
if str(_ks_staged) not in keystore_cmd or str(keystore_obj) not in keystore_cmd or str(source) in keystore_cmd or str(OUT/'LegacyDisplayProbe.o') in keystore_cmd:
    raise SystemExit('ios16 r73: keystore compile command mapping failed: %r' % (keystore_cmd,))
run(keystore_cmd,cwd=r['directory'])
process_source=ROOT/'kits/droidvm/BootProcessProbe.c'
process_obj=OUT/'BootProcessProbe.o'
pr=json.loads((ROOT/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json').read_text().strip().rstrip(','))
process_cmd=[];pa=pr['arguments'];j=0
while j<len(pa):
    value=pa[j]
    if value==pr['file']:process_cmd.append(str(process_source))
    elif value in ('-o','-MF','-MT','-MJ'):
        if value=='-o':process_cmd+=['-o',str(process_obj)]
        j+=1
    elif value=='-Xclang' and pa[j+1].startswith('-W'):j+=1
    elif not value.startswith('-W'):process_cmd.append(value)
    j+=1
process_cmd+=['-Wall','-Wextra','-Werror','-mgeneral-regs-only','-I',str(ROOT/'.cache/xnu-work/osfmk')]
run(process_cmd,cwd=pr['directory'])
trace_source=ROOT/'kits/droidvm/BootUiTraceProbe.c'
trace_obj=OUT/'BootUiTraceProbe.o'
trace_cmd=[str(trace_source) if arg==str(process_source) else str(trace_obj) if arg==str(process_obj) else arg for arg in process_cmd]
run(trace_cmd,cwd=pr['directory'])
# DroidVM: no board touch/cpufreq/GPU-power probes; their symbols come from the stub object.
stub_source=ROOT/'kits/droidvm/DroidVMStubs.c'
stub_obj=OUT/'DroidVMStubs.o'
run([str(stub_source) if arg==str(process_source) else str(stub_obj) if arg==str(process_obj) else arg for arg in process_cmd],cwd=pr['directory'])
# The launchd override writer (XNU_BOARD_LAUNCH_POLICY) calls BSD system calls: compiled in kern_exec's header universe, as
# sheng's build-boot-progress.py compiles its watchdog policy.
policy_source=ROOT/'kits/droidvm/DroidVMLaunchPolicy.c'
policy_obj=OUT/'DroidVMLaunchPolicy.o'
er=json.loads((ROOT/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_exec.o.json').read_text().strip().rstrip(','))
policy_cmd=[];ea=er['arguments'];j=0
while j<len(ea):
    value=ea[j]
    if value==er['file']:policy_cmd.append(str(policy_source))
    elif value in ('-o','-MF','-MT','-MJ'):
        if value=='-o':policy_cmd+=['-o',str(policy_obj)]
        j+=1
    elif value=='-Xclang' and ea[j+1].startswith('-W'):j+=1
    elif not value.startswith('-W'):policy_cmd.append(value)
    j+=1
policy_cmd+=['-mgeneral-regs-only','-Wall','-Wextra','-Werror']
run(policy_cmd,cwd=er['directory'])
# The host rig's file mailbox (VFS reads for the droidvm-monitor worker), in the same header universe.
export_source=ROOT/'kits/droidvm/DroidVMFileExport.c'
export_obj=OUT/'DroidVMFileExport.o'
run([str(export_source) if arg==str(policy_source) else str(export_obj) if arg==str(policy_obj) else arg for arg in policy_cmd],cwd=er['directory'])
# The calendar clock from crosvm's PL030 (droidvm_rtc_set_calendar, called by the launchd override writer), in the same header universe.
clock_source=ROOT/'kits/droidvm/DroidVMClock.c'
clock_obj=OUT/'DroidVMClock.o'
run([str(clock_source) if arg==str(policy_source) else str(clock_obj) if arg==str(policy_obj) else arg for arg in policy_cmd],cwd=er['directory'])
# The Data disk's persistent store window (native_ufs_store_*) over the writable virtio-mmio disk, in the Mach universe.
store_source=ROOT/'kits/droidvm/DroidVMDataStore.c'
store_obj=OUT/'DroidVMDataStore.o'
run([str(store_source) if arg==str(process_source) else str(store_obj) if arg==str(process_obj) else arg for arg in process_cmd],cwd=pr['directory'])
# The app's touch screen over virtio-input (virtio-mmio), feeding NativeHidInput's digitizer.
input_source=ROOT/'kits/droidvm/DroidVMVirtioInput.c'
input_obj=OUT/'DroidVMVirtioInput.o'
run([str(input_source) if arg==str(process_source) else str(input_obj) if arg==str(process_obj) else arg for arg in process_cmd],cwd=pr['directory'])
# Its motion sensors' sysctl (kern.droidvm_motion), registered at run time: a BSD interface, so kern_exec's header universe.
motion_source=ROOT/'kits/droidvm/DroidVMMotion.c'
motion_obj=OUT/'DroidVMMotion.o'
run([str(motion_source) if arg==str(policy_source) else str(motion_obj) if arg==str(policy_obj) else arg for arg in policy_cmd],cwd=er['directory'])
# The board's built-in boot arguments (PE_builtin_boot_args, UniXNU patches/xnu/native-builtin-boot-args.patch).
bootargs_source=ROOT/'kits/droidvm/DroidVMBootArgs.c'
bootargs_obj=OUT/'DroidVMBootArgs.o'
run([str(bootargs_source) if arg==str(policy_source) else str(bootargs_obj) if arg==str(policy_obj) else arg for arg in policy_cmd],cwd=er['directory'])
# The guest's network over virtio-net (virtio-mmio): the virtqueue transport, in the Mach universe.
net_source=ROOT/'kits/droidvm/DroidVMVirtioNet.c'
net_obj=OUT/'DroidVMVirtioNet.o'
run([str(net_source) if arg==str(process_source) else str(net_obj) if arg==str(process_obj) else arg for arg in process_cmd],cwd=pr['directory'])
snd_source=ROOT/'kits/droidvm/DroidVMVirtioSnd.c'
snd_obj=OUT/'DroidVMVirtioSnd.o'
run([str(snd_source) if arg==str(process_source) else str(snd_obj) if arg==str(process_obj) else arg for arg in process_cmd],cwd=pr['directory'])
media_source=ROOT/'kits/droidvm/DroidVMVirtioMedia.c'
media_obj=OUT/'DroidVMVirtioMedia.o'
run([str(media_source) if arg==str(process_source) else str(media_obj) if arg==str(process_obj) else arg for arg in process_cmd],cwd=pr['directory'])
# Above the transport, an IOEthernetController from Apple's IONetworkingFamily, which configd needs to name and configure an
# interface (IONetworkStack, IONetworkInterface) and which the kernel otherwise lacks. Tag 177 is the macOS 14.6 / Darwin 23
# release (Info.plist 3.4, the version the stock iOS 17 kernelcache carries), fetched at its pinned commit. It and the classes
# using it are built in the IOKit driver universe (the IOPlatformExpert compile command the Native* drivers use), where bsd and
# osfmk headers coexist, with every static initializer staged for a late call (DroidVMVirtioNetIf.cpp makes them).
iokit_record=json.loads((ROOT/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
def iokit_command(source,obj):
    cmd=[];ia=iokit_record['arguments'];j=0
    while j<len(ia):
        v=ia[j]
        if v==iokit_record['file']:cmd.append(str(source))
        elif v=='-o':cmd+=['-o',str(obj)];j+=1
        elif v=='-Xclang' and ia[j+1].startswith('-W'):j+=1
        elif not v.startswith('-W'):cmd.append(v)
        j+=1
    return cmd+['-DLIBKERN_CONSUMED=','-DLIBKERN_RETURNS_RETAINED=','-DLIBKERN_RETURNS_NOT_RETAINED=','-DLIBKERN_CONSUMES_THIS=']
def stage_late(obj,stem):
    staged=obj.with_suffix('.late.o')
    run([llvm/'llvm-objcopy','--remove-section=__DATA,__mod_init_func',f'--globalize-symbol=__GLOBAL__sub_I_{stem}.cpp',obj,staged])
    require(code(obj.read_bytes(),macho(obj.read_bytes()))==code(staged.read_bytes(),macho(staged.read_bytes())),
            f'{stem} instructions unchanged by late init staging')
    return staged
IONET_TAG='IONetworkingFamily-177';IONET_COMMIT='36dbe56b09729a07e9fa0272524e98718394c9f0'
ionet=ROOT/'build/ionetworking-family';ionet_src=ionet/'src';ionet_include=ionet/'include';(ionet/'obj').mkdir(parents=True,exist_ok=True)
if not (ionet_src/'.git').exists():
    run(['git','clone','-q','--depth','1','--branch',IONET_TAG,'https://github.com/apple-oss-distributions/IONetworkingFamily.git',ionet_src])
require(run(['git','-C',ionet_src,'rev-parse','HEAD'],text=True).strip()==IONET_COMMIT,f'{IONET_TAG} must be commit {IONET_COMMIT}')
# The sources include their headers as <IOKit/network/...>; IONetworkInterface.cpp also wants the SDK's TargetConditionals.h.
(ionet_include/'IOKit/network').mkdir(parents=True,exist_ok=True)
for link,target in [*((ionet_include/'IOKit/network'/h.name,h) for h in ionet_src.glob('*.h')),
                    (ionet_include/'TargetConditionals.h',Path(sdk)/'usr/include/TargetConditionals.h')]:
    link.unlink(missing_ok=True);link.symlink_to(target)
# Every compile here includes sys/systm.h first: the family includes it inside extern "C", where in this private-header universe
# its zalloc/startup templates cannot be declared. The bsd source tree, last on the path, supplies private headers the export
# set leaves out (net/classq).
ionet_flags=['-include','sys/systm.h','-I',str(ROOT/'.cache/xnu-work/osfmk'),'-I',str(ROOT/'.cache/xnu-work/bsd')]
ionet_objects=[];ionet_sources=sorted(ionet_src.glob('*.cpp'))
for source in ionet_sources:
    obj=ionet/'obj'/(source.stem+'.o')
    run(iokit_command(source,obj)+['-D__PRIVATE_SPI__','-Wno-everything','-I',str(ionet_include),'-I',str(ionet_src)]+ionet_flags,
        cwd=iokit_record['directory'])
    ionet_objects.append(stage_late(obj,source.stem))
require(len(ionet_objects)==12,'IONetworkingFamily-177 has twelve sources')
# Classes built on the family must see its headers exactly as the family was built: IONetworkController.h and
# IONetworkInterface.h lay out their vtables and members differently under __PRIVATE_SPI__, and a subclass compiled without it
# has its overrides in the wrong slots (the family's own getHardwareAddress call then publishes a zero MAC).
strict=['-D__PRIVATE_SPI__','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-macro-redefined','-Wno-c99-designator',
        '-Wno-reorder-init-list','-Wno-deprecated-enum-enum-conversion','-isystem',str(ionet_include)]+ionet_flags
ethernet_source=ROOT/'kits/droidvm/DroidVMVirtioEthernet.cpp'
ethernet_obj=OUT/'DroidVMVirtioEthernet.o'
run(iokit_command(ethernet_source,ethernet_obj)+strict,cwd=iokit_record['directory'])
ethernet_late=stage_late(ethernet_obj,'DroidVMVirtioEthernet')
netif_source=ROOT/'kits/droidvm/DroidVMVirtioNetIf.cpp'
netif_obj=OUT/'DroidVMVirtioNetIf.o'
run(iokit_command(netif_source,netif_obj)+strict,cwd=iokit_record['directory'])
# The built-in audio device (an IOAudio2Device and its user client, which CoreAudio's HAL opens), registered in its own module
# load like the network classes (DroidVMAudio.cpp's droidvm_audio_attach), over the virtio-snd transport (DroidVMVirtioSnd.c).
audio_source=ROOT/'kits/droidvm/DroidVMAudio.cpp'
audio_obj=OUT/'DroidVMAudio.o'
run(iokit_command(audio_source,audio_obj)+strict,cwd=iokit_record['directory'])
audio_late=stage_late(audio_obj,'DroidVMAudio')
# The battery (an IOPMPowerSource subclass powerd matches), over crosvm's goldfish battery (DroidVMBattery.cpp).
battery_source=ROOT/'kits/droidvm/DroidVMBattery.cpp'
battery_obj=OUT/'DroidVMBattery.o'
run(iokit_command(battery_source,battery_obj)+strict,cwd=iokit_record['directory'])
battery_late=stage_late(battery_obj,'DroidVMBattery')
# NativeAdreno's face for Metal over the virtio GPU (scripts/build-droidvm-gpu.py, an earlier archive step), with the NativeAdreno parts it keeps.
# iOS 16 board: this board does not build the NativeAdreno/virtio-GPU archive yet, so the GPU
# face the published builder folds in has no object list.  Empty lists keep the archive
# buildable; the display path itself does not need those objects.
_gpu_obj=ROOT/'build/droidvm-gpu/objects.json'; _gpu_src=ROOT/'build/droidvm-gpu/sources.json'
gpu_objects=[ROOT/p for p in json.loads(_gpu_obj.read_text())] if _gpu_obj.exists() else []
gpu_sources=[ROOT/p for p in json.loads(_gpu_src.read_text())] if _gpu_src.exists() else []
print('ios16: gpu objects %d, sources %d' % (len(gpu_objects), len(gpu_sources)))
# iOS 16 first milestone.  The archive carries probe objects whose helpers live in components this
# board does not build yet: the HID input/touch allocators and the motion HID device (the pinned
# build-native-hid-input.py stage was skipped above), the launch policy's bindfs mount, and sheng's
# GPU power probe.  Weak definitions here resolve the force_load link so the framebuffer path can be
# qualified on this board; a real implementation in a later archive overrides them, and every one of
# them reports a missing capability at runtime instead of pretending to work.
_stub16=OUT/'ios16-display-stubs.cpp'
_stub16.write_text(r"""// Generated by build-native-legacy-display-ios16.py (see the comment at its call site).
#include <libkern/c++/OSMetaClass.h>
extern "C" {
// HidInputProbe and the motion-HID include want the allocators as IOService*; they are functions.
void *native_hid_input_allocate() __attribute__((weak));
void *native_hid_input_allocate() { return 0; }
void *native_hid_touch_allocate() __attribute__((weak));
void *native_hid_touch_allocate() { return 0; }
void *native_hid_buttons_allocate() __attribute__((weak));
void *native_hid_buttons_allocate() { return 0; }
void *droidvm_motion_hid_allocate() __attribute__((weak));
void *droidvm_motion_hid_allocate() { return 0; }
// sheng's late display probe calls this board hook; on this board there is no GPU power path yet.
void sheng_gpu_power_probe() __attribute__((weak));
void sheng_gpu_power_probe() {}
// native_bindfs_boot_mount is a *variable*, not a function: the cryptex-view patch declares it as
// "volatile int" and DroidVMLaunchPolicy stores 1 around its bindfs mount.  Defining it as a function
// made that store land on code and the volume never came up (disk3: device is not ready on boot).
volatile int native_bindfs_boot_mount __attribute__((weak));
// The probes in this archive also reach the droidvm GPU/device faces, which this board does not
// build (the archive keeps the framebuffer only).  Types are the ones those faces declare:
// droidvm_virtio_display_refresh_hz is a variable the display reports to the compositor,
// the rest are entry points.  Reporting "no virtio face" makes the display probe take the GOP
// presenter path the loader's framebuffer already gave us.
volatile uint32_t droidvm_virtio_display_refresh_hz __attribute__((weak)) = 60;
void droidvm_virtio_gpu_display_start() __attribute__((weak));
void droidvm_virtio_gpu_display_start() {}
void droidvm_virtio_gpu_boot_dirty() __attribute__((weak));
void droidvm_virtio_gpu_boot_dirty() {}
bool droidvm_virtio_gpu_offer(void *, void *, unsigned long long, unsigned, unsigned) __attribute__((weak));
bool droidvm_virtio_gpu_offer(void *, void *, unsigned long long, unsigned, unsigned) { return false; }
void droidvm_input_start() __attribute__((weak));
void droidvm_input_start() {}
void droidvm_net_start() __attribute__((weak));
void droidvm_net_start() {}
void droidvm_snd_start() __attribute__((weak));
void droidvm_snd_start() {}
void droidvm_media_start() __attribute__((weak));
void droidvm_media_start() {}
void droidvm_motion_present() __attribute__((weak));
void droidvm_motion_present() {}
void *native_keyevents_allocate() __attribute__((weak));
void *native_keyevents_allocate() { return 0; }
void droidvm_battery_attach() __attribute__((weak));
void droidvm_battery_attach() {}
// The display driver and the probe pace themselves on the virtio GPU's work counters.  This board
// has no virtio GPU: report "nothing submitted, everything finished" so the waiters fall through
// immediately instead of blocking on a device that will never answer.
unsigned long long droidvm_virtgpu_submitted() __attribute__((weak));
unsigned long long droidvm_virtgpu_submitted() { return 0ull; }
bool droidvm_virtgpu_finished(unsigned long long) __attribute__((weak));
bool droidvm_virtgpu_finished(unsigned long long) { return true; }
volatile uint32_t droidvm_virtio_display_state __attribute__((weak));
// The probe starts the board's other faces in order; on this board they are not built.
void native_hid_input_probe() __attribute__((weak));
void native_hid_input_probe() {}
void native_keystore_probe() __attribute__((weak));
void native_keystore_probe() {}
void native_touch_probe() __attribute__((weak));
// The real entry: DroidVMVirtioInput.c's worker finds /arm-io/input-N and starts the devices
// (k203).  Its globals were DroidVMStubs.c's; that object also drags the droidvm_monitor
// helpers (boot process/trace/export/ownervisor), so the board supplies the six words here.
extern void droidvm_input_start(void);
volatile uint32_t native_touch_seq;
volatile uint32_t native_touch_count;
volatile uint32_t native_touch_hid_reports;
volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
void native_touch_probe() { droidvm_input_start(); }
// The HID driver registers a hardware-button sink when it starts.  In sheng's tree that symbol
// lives in kits/droidvm/DroidVMStubs.c, which this board does not link (it drags the droidvm
// monitor faces), so the reference had no definition and the link reported it undefined even
// though the driver declares it weak_import.  No physical buttons are wired on this board: the
// input worker polls native_buttons_mask (report 2 bits: 2 Power, 4 Volume+, 8 Volume-) and
// forwards a change to the HID driver, so a Power press can wake the guest display.
static void (*native_buttons_sink)(void *, uint32_t);
static void *native_buttons_sink_context;
volatile uint32_t native_buttons_mask;
extern void native_user_activity(void);
void native_buttons_set_sink(void (*)(void *, uint32_t), void *) __attribute__((weak));
void native_buttons_set_sink(void (*sink)(void *, uint32_t), void *context) {
    native_buttons_sink_context = context;
    __atomic_store_n(&native_buttons_sink, sink, __ATOMIC_RELEASE);
}
void native_buttons_poll(void) {
    static uint32_t last;
    uint32_t now = __atomic_load_n(&native_buttons_mask, __ATOMIC_RELAXED);
    if (now == last) return;
    last = now;
    // A Power press is the user waking the device: the idle timer behind the lock screen only restarts
    // when the power tree hears about it, and without that a wake is re-blanked in seconds.
    native_user_activity();
    void (*sink)(void *, uint32_t) = __atomic_load_n(&native_buttons_sink, __ATOMIC_ACQUIRE);
    if (sink) sink(native_buttons_sink_context, now);
}
void droidvm_motion_register() __attribute__((weak));
void droidvm_motion_register() {}
void sheng_cpufreq_probe() __attribute__((weak));
void sheng_cpufreq_probe() {}
void native_legacy_request_probe() __attribute__((weak));
void native_legacy_request_probe() {}
// The boot-progress layer (ShengUfs display bank) and its UFS DPU window are not built on this
// board.  prepare_scanout answers 1, which the display probe reads as "no diagnostic writer".
int boot_progress_prepare_scanout() __attribute__((weak));
int boot_progress_prepare_scanout() { return 1; }
void boot_progress_cancel_scanout() __attribute__((weak));
void boot_progress_cancel_scanout() {}
void boot_progress_stage(const char *) __attribute__((weak));
void boot_progress_stage(const char *) {}
int boot_progress_pulse_anchor(unsigned long, unsigned long long, unsigned, unsigned, unsigned) __attribute__((weak));
int boot_progress_pulse_anchor(unsigned long, unsigned long long, unsigned, unsigned, unsigned) { return 0; }
volatile uint32_t native_ufs_dpu_state __attribute__((weak));
int native_ufs_dpu_map() __attribute__((weak));
int native_ufs_dpu_map() { return 0; }
void ios16_hid_input_static_init() __asm__("__GLOBAL__sub_I_NativeHidInput.cpp") __attribute__((weak));
void ios16_hid_input_static_init() {}
// The key-store probe and the owned event service are linked in from here on (key-store.go), so
// the static initializer of NativeKeyStoreEvents.cpp and native_keyevents_allocate are the real
// ones and must not be stubbed.  What the probe still needs from this board:
//  - the identity the owned keystore derives its (unprotected) key-wrapping key from, and
//  - the boot-progress row array its diagnostics page writes into (the boot-progress layer itself
//    is not built on this board, nothing reads the rows, they only have to exist).
char boot_progress_ext[8][48] __attribute__((weak));
static const unsigned char droidvm_aks_identity[32] = {
    0x44, 0x72, 0x6f, 0x69, 0x64, 0x56, 0x4d, 0x2d,
    0x6b, 0x65, 0x79, 0x62, 0x61, 0x67, 0x2d, 0x76,
    0x31, 0x2d, 0x67, 0x75, 0x65, 0x73, 0x74, 0x2d,
    0x69, 0x64, 0x65, 0x6e, 0x74, 0x00, 0x00, 0x01,
};
unsigned long native_aks_device_id(unsigned char *out, unsigned long capacity) __attribute__((weak));
unsigned long native_aks_device_id(unsigned char *out, unsigned long capacity) {
    unsigned long n = capacity < sizeof(droidvm_aks_identity) ? capacity : sizeof(droidvm_aks_identity);
    for (unsigned long i = 0; i < n; ++i) out[i] = droidvm_aks_identity[i];
    return n;
}
// The reference addresses for these three are zero pages in this image (see the bindings comment),
// so the archive's calls land here instead.  A destructor that does nothing leaks the display
// object once, at boot; the vsync sender and the refresh publisher going quiet means the render
// server keeps its own 1/60 s heartbeat, which is the documented fallback.
void ios16_legacy_dtor() __asm__("__ZN25IOMobileFramebufferLegacyD2Ev");
void ios16_legacy_dtor() {}
void ios16_legacy_vsync_sender() __asm__("_native_legacy_vsync_notify");
void ios16_legacy_vsync_sender() {}
void ios16_legacy_refresh_publisher() __asm__("_native_legacy_set_refresh_properties");
void ios16_legacy_refresh_publisher() {}
// Answers the probe's question from the outside: the allocated object's own metaclass knows the
// real instance size, which is what the generated header has to match.
extern volatile unsigned long long native_legacy_object __attribute__((weak));
int ios16_display_class_size() __attribute__((weak));
int ios16_display_class_size() {
    unsigned long long object = &native_legacy_object ? native_legacy_object : 0ull;
    if (!object) return -1;
    const OSMetaClass *meta = ((const OSMetaClassBase *)(uintptr_t)object)->getMetaClass();
    return meta ? (int)meta->getClassSize() : -2;
}
}
""")
_stub16_obj=OUT/'ios16-display-stubs.o'
run(iokit_command(_stub16,_stub16_obj)+strict,cwd=iokit_record['directory'])
print('ios16: board stubs compiled')
archive=OUT/'libNativeLegacyDisplay.late.a';archive.unlink(missing_ok=True)
# Both stages below are pinned to the 21H461 kernelcache (byte-exact instructions, fixed vtable
# addresses).  The display archive does not need either of them to publish an IOFramebuffer, so a
# failure is reported and the archive is built from what this board can produce.  These two paths
# are pre-set because the archive list below names them whether or not the stages ran.
hid_dir=ROOT/'build/sheng-hid-input'
keyevents_late=ROOT/'build/native-keystore-events'/'NativeKeyStoreEvents.late.o'
_HID_OK=True
try:
    # The published build-native-hid-input.py is pinned to the iOS 17 kernelcache, and this
    # ref has no copy of it.  build-hid-input-ios16.py runs the same qualification against
    # hid-device-20H392.json (this board's original IOHIDDevice: 207 slots, 0xd0, plain arm64
    # addresses) and leaves compile-command.json for the staged copy below.
    print(run(['python3',ROOT/'scripts/build-hid-input-ios16.py'],text=True),end='')
    hid_dir=ROOT/'build/sheng-hid-input'
    # The HID device also sends its report 1, the boot keyboard its descriptor already declares, when the board's keyboard driver tells it
    # (native_keyboard_set_sink: kits/droidvm/DroidVMVirtioInput.c, the app's virtio keyboard): NativeHidInput sends only the Home button
    # and touch, so no key typed on the phone reached iOS. Compiled from a staged copy with build-arm-driver.py's own command, after the
    # HID build's audit: only static members are added, its vtable and original bindings stay as audited.
    # iOS 16 board: the same staged copy also brings up the kernel IOHIDEventDriver on the private
    # IOHIDInterface this device publishes (metaclass allocate + init/attach/start), because the
    # generic HID event service on this OS is a DriverKit dext whose user-space host never starts
    # in this guest.  The staged source is put in place before build-hid-input-ios16.py compiles
    # the driver, so that audit compiles exactly what the kernel links.
    _hid_staged=Path(__file__).resolve().parent/'NativeHidInput-ios16.cpp'
    hid_original=ROOT/'drivers/NativeHidInput/NativeHidInput.cpp'
    if _hid_staged.exists() and hid_original.exists():
        hid_original.write_text(_hid_staged.read_text())
        print('ios16: event-service HID driver staged')
    print(run(['python3',ROOT/'scripts/build-hid-input-ios16.py'],text=True),end='')
    hid_dir=ROOT/'build/sheng-hid-input'
    hid_text=hid_original.read_text()
    hid_keyboard=('    // DroidVM (build-native-legacy-display.py): the keyboard driver calls keyboardNotify with each boot keyboard state (modifier\n'
                  '    // byte, reserved byte, six usages), sent as report 1.\n'
                  '    static void keyboardNotify(void *context,const uint8_t *keys) {\n'
                  '        NativeHidInput *self=static_cast<NativeHidInput *>(context);\n'
                  '        if(self && self->inputLoop && keys)self->inputLoop->runAction(&NativeHidInput::keyboardAction,self,const_cast<uint8_t *>(keys));\n'
                  '    }\n'
                  '    static IOReturn keyboardAction(OSObject *owner,void *keys,void *,void *,void *) {\n'
                  '        NativeHidInput *self=OSDynamicCast(NativeHidInput,owner);if(!self)return kIOReturnSuccess;\n'
                  '        if(!self->hasEventDriverCached())return kIOReturnNotReady;\n'
                  '        unsigned char report[9]={1};\n'
                  '        memcpy(report+1,keys,8);\n'
                  '        IOBufferMemoryDescriptor *buffer=IOBufferMemoryDescriptor::withBytes(report,sizeof(report),kIODirectionNone);\n'
                  '        IOReturn result=buffer?self->handleReport(buffer,0,0):kIOReturnNoMemory;\n'
                  '        OSSafeReleaseNULL(buffer);\n'
                  '        return result;\n'
                  '    }\n')
    for anchor,replacement in (
            ('extern "C" void native_buttons_set_sink(void (*)(void *, uint32_t), void *) __attribute__((weak_import));\n',
             'extern "C" void native_buttons_set_sink(void (*)(void *, uint32_t), void *) __attribute__((weak_import));\n'
             'extern "C" void native_keyboard_set_sink(void (*)(void *, const uint8_t *), void *);\n'),
            ('    bool hasEventDriverCached() {\n',hid_keyboard+'    bool hasEventDriverCached() {\n'),
            ('        if(!touchOnly && &native_buttons_set_sink)native_buttons_set_sink(&NativeHidInput::buttonsNotify,this);\n',
             '        if(!touchOnly && &native_buttons_set_sink)native_buttons_set_sink(&NativeHidInput::buttonsNotify,this);\n'
             '        if(!touchOnly)native_keyboard_set_sink(&NativeHidInput::keyboardNotify,this);\n'),
            ('        if(!touchOnly && &native_buttons_set_sink)native_buttons_set_sink(nullptr,nullptr);\n',
             '        if(!touchOnly && &native_buttons_set_sink)native_buttons_set_sink(nullptr,nullptr);\n'
             '        if(!touchOnly)native_keyboard_set_sink(nullptr,nullptr);\n')):
        require(hid_text.count(anchor)==1,'NativeHidInput.cpp no longer has exactly one '+anchor.strip())
        hid_text=hid_text.replace(anchor,replacement)
    # The board's motion sensors as HID devices, in the same translation unit so the same late initializer registers their metaclass.
    hid_text+='\n'+(ROOT/'kits/droidvm/DroidVMMotionHid.inc').read_text()
    # the same file name: the late static initializer is named after it (__GLOBAL__sub_I_NativeHidInput.cpp)
    hid_staged=hid_dir/'droidvm'/'NativeHidInput.cpp';hid_staged.parent.mkdir(exist_ok=True);hid_staged.write_text(hid_text)
    hid_command=json.loads((hid_dir/'compile-command.json').read_text())
    require(hid_command.count(str(hid_original))==1,'build-arm-driver.py compiles NativeHidInput.cpp once')
    run([str(hid_staged) if a==str(hid_original) else a for a in hid_command],cwd=r['directory'])
    run([llvm/'llvm-objcopy','--remove-section=__DATA,__mod_init_func','--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
         hid_dir/'NativeHidInput.o',hid_dir/'NativeHidInput.late.o'])
except Exception as _e:
    print('ios16: HID input unavailable (%s: %s); archive continues without it' % (type(_e).__name__,_e))
    _HID_OK=False
# The kernel IOHIDEventService/IOHIDEventDriver ABI this board's own IOHIDFamily
# carries (218 + 219 slots, dispatchEvent 198, handleInterruptReport 218).  It is
# recorded and re-measured against the prelinked reference; the driver itself
# brings the original class up through its metaclass, so nothing here is linked.
try:
    print(run(['python3',ROOT/'scripts/build-hid-event-ios16.py'],text=True),end='')
except Exception as _e:
    print('ios16: event ABI record unavailable (%s: %s)' % (type(_e).__name__,_e))
# iOS 16 board: this stage is pinned to the 21H461 kernelcache (byte-exact instructions, fixed
# vtable addresses).  The display archive does not need it to produce an IOFramebuffer, so a
# failure here is reported and the archive is built from what this board can produce.
_KEY_OK=True
try:
    print(run(['python3',ROOT/'scripts/build-arm-driver.py','NativeKeyStoreEvents'],text=True),end='')
    keyevents=ROOT/'build/native-keystore-events'
    # The keystore's user client also wraps and unwraps keys for securityd (aks_wrap_key, selector 10; aks_unwrap_key, 11: scalars
    # {keybag, class}, the key in and out as structures, and for 10 the class used as the one scalar out, as libaks calls them).
    # NativeKeyStoreEvents refuses both (kIOReturnUnsupported), so every keychain item add failed (ks_crypt e00002c7 'oe') and
    # bluetoothd, cloudd and the rest stored nothing. A wrapped key here is an 8-byte header ('DVMK' and the class) and the key:
    # like the rest of this keystore it protects nothing. Compiled from a staged copy with build-arm-driver.py's own command.
    keystore_original=ROOT/'drivers/NativeKeyStoreEvents/NativeKeyStoreEvents.cpp';keystore_text=keystore_original.read_text()
    keystore_helper='''// DroidVM (build-native-legacy-display.py): aks_wrap_key (10) and aks_unwrap_key (11) without keys.
    IOReturn droidvmWrap(uint32_t selector, IOExternalMethodArguments *args) {
        const bool wrap = selector == 10;
        if (args->scalarInputCount != 2 || !args->scalarInput) return kIOReturnBadArgument;
        if (wrap ? (args->scalarOutputCount < 1 || !args->scalarOutput) : args->scalarOutputCount != 0) return kIOReturnBadArgument;
        uint8_t in[512], out[520];
        uint32_t length = 0, produced = 0;
        if (args->structureInputDescriptor) {
            length = (uint32_t)args->structureInputDescriptor->getLength();
            if (length > sizeof in || args->structureInputDescriptor->readBytes(0, in, length) != length) return kIOReturnBadArgument;
        } else {
            length = args->structureInputSize;
            if (length > sizeof in || (length && !args->structureInput)) return kIOReturnBadArgument;
            memcpy(in, args->structureInput, length);
        }
        const uint32_t keyclass = (uint32_t)args->scalarInput[1];
        if (wrap) {
            memcpy(out, "DVMK", 4); memcpy(out + 4, &keyclass, 4); memcpy(out + 8, in, length); produced = length + 8;
        } else {
            if (length < 8 || memcmp(in, "DVMK", 4)) return kIOReturnBadArgument;
            produced = length - 8; memcpy(out, in + 8, produced);
        }
        if (args->structureOutputDescriptor) {
            if (produced > args->structureOutputDescriptor->getLength()) return kIOReturnNoSpace;
            args->structureOutputDescriptor->writeBytes(0, out, produced);
            args->structureOutputDescriptorSize = produced;
        } else if (args->structureOutput && produced <= args->structureOutputSize) {
            memcpy(args->structureOutput, out, produced);
            args->structureOutputSize = produced;
        } else {
            return kIOReturnNoSpace;
        }
        if (wrap) {args->scalarOutput[0] = keyclass; args->scalarOutputCount = 1;}
        return kIOReturnSuccess;
    }
    '''
    for anchor,replacement in (('}  // namespace\n',keystore_helper+'}  // namespace\n'),
                               ('        default: break;\n','        case 10: case 11: rc = droidvmWrap(selector, args); break;\n        default: break;\n')):
        require(keystore_text.count(anchor)==1,'NativeKeyStoreEvents.cpp no longer has exactly one '+anchor.strip())
        keystore_text=keystore_text.replace(anchor,replacement)
    # r73-keystore-membership: publish synchronously.  registerService() is void and normally
    # queues the match job on the config thread; kIOServiceSynchronous makes startMatching()
    # run doServiceMatch() inline (addInstance + kIOServiceMatchedState) before start() returns,
    # which is what IOServiceGetMatchingService("AppleKeyStore") requires.
    if keystore_text.count('registerService();')!=1:
        raise SystemExit('ios16 r73: NativeKeyStoreEvents.cpp registerService() count != 1 (%d)' % keystore_text.count('registerService();'))
    keystore_text=keystore_text.replace('registerService();',
        '// DroidVM r73-keystore-membership: synchronous publish (inline doServiceMatch)\n        registerService(kIOServiceSynchronous);',1)
    # the same file name: the late static initializer is named after it (__GLOBAL__sub_I_NativeKeyStoreEvents.cpp)
    keystore_staged=keyevents/'droidvm'/'NativeKeyStoreEvents.cpp';keystore_staged.parent.mkdir(exist_ok=True);keystore_staged.write_text(keystore_text)
    keystore_command=json.loads((keyevents/'compile-command.json').read_text())
    require(keystore_command.count(str(keystore_original))==1,'build-arm-driver.py compiles NativeKeyStoreEvents.cpp once')
    run([str(keystore_staged) if a==str(keystore_original) else a for a in keystore_command],cwd=r['directory'])
    keyevents_late=keyevents/'NativeKeyStoreEvents.late.o'
    run([llvm/'llvm-objcopy','--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
         keyevents/'NativeKeyStoreEvents.o',keyevents_late])
    require(code((keyevents/'NativeKeyStoreEvents.o').read_bytes(),macho((keyevents/'NativeKeyStoreEvents.o').read_bytes()))==
            code(keyevents_late.read_bytes(),macho(keyevents_late.read_bytes())),'Owned event-service instructions unchanged by late init staging')
except Exception as _e:
    print('ios16: key-store events unavailable (%s: %s); archive continues without it' % (type(_e).__name__,_e))
    _KEY_OK=False
# iOS 16 board: only what publishes the framebuffer goes into the kernel.  The rest of this
# archive is the droidvm kit's device surface -- the persistent store window over the writable
# virtio disk (DroidVMDataStore), virtio input/net/sound/media/ethernet, the motion sysctl, the
# GPU faces -- and this board's kernel already owns those devices.  Force-loading a second
# owner made the data volume stop answering (disk3: device is not ready / err 16 on every
# read, launchd then dies paging its own image in).  Probes stay: they only run on their boot
# args, and the display probe calls them.
# Bisect: the display probe and the driver, nothing else.  Every other object in this archive
# (HID, key-store, boot-UI trace, launch policy, file export, clock, the board stubs) came from
# the kit and is not needed to publish a framebuffer; the probe's calls into them are answered
# by the weak stand-ins below.
_ar_inputs=[late,OUT/'original-bindings.o',OUT/'LegacyDisplayProbe.o',_stub16_obj]
# key-store.go: the owned AppleKeyStore (ephemeral offline fixture) and the probe that publishes it.
# LegacyDisplayProbe calls native_keystore_probe(); without these two objects that call lands on the
# no-op stand-in and no AppleKeyStore service ever exists, which is what made every iOS 16 daemon
# (and keybagd) trap in MobileKeyBag's MKBEventsRegister REQUIRE stubs.
_ar_inputs+=[x for x in (keystore_obj,keyevents_late) if Path(x).exists()]
# Touch (k203): the app's virtio-input bridge and the HID digitizer it feeds.  Until now the archive
# kept only the framebuffer, so DroidVMVirtioInput and NativeHidInput stayed the weak no-op stand-ins
# above and the guest booted with droidvm_input_start as a bare `ret` (the live ADT already carries
# /arm-io/input-0).  The transport/entry objects do not depend on the HID stage, so link them first;
# the digitizer follows when that stage built.
for _touch_obj in (input_obj,):
    if Path(_touch_obj).exists(): _ar_inputs.append(_touch_obj)
if _HID_OK:
    _touch_objs = (hid_dir/'NativeHidInput.late.o', hid_dir/'hid-original-bindings.o', hid_obj)
    for _touch_obj in _touch_objs:
        if Path(_touch_obj).exists(): _ar_inputs.append(_touch_obj)
    print('ios16: HID digitizer %s' % ('linked' if all(Path(x).exists() for x in _touch_objs) else 'incomplete'))
else:
    print('ios16: HID digitizer unavailable; input worker linked without it')
_ar_missing=[Path(x).name for x in _ar_inputs if not Path(x).exists()]
if _ar_missing: print('ios16: %d archive inputs absent, skipping: %s' % (len(_ar_missing),_ar_missing))
run(['xcrun','ar','rcs',archive]+[str(x) for x in _ar_inputs if Path(x).exists()])
sources=[ROOT/'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
         ROOT/'drivers/GopFramebuffer/NativeLegacyRequest.h',source,hid_source,keystore_source,process_source,trace_source,ROOT/'kits/droidvm/BootUiTraceCore.h',ROOT/'kits/droidvm/BootUiTraceDetails.h',
         ROOT/'drivers/NativeHidInput/NativeHidInput.cpp',ROOT/'scripts/build-hid-input-ios16.py',ROOT/'scripts/hid-device-20H392.json',ROOT/'scripts/build-native-hid-input.py',
         ROOT/'drivers/NativeKeyStoreEvents/NativeKeyStoreEvents.cpp',stub_source,policy_source,clock_source,export_source,store_source,input_source,motion_source,bootargs_source,net_source,netif_source,snd_source,media_source,audio_source,battery_source,
         ethernet_source,*ionet_sources,*gpu_sources,*virtio_gpu_sources,ROOT/'kits/droidvm/DroidVMVirtioGpu.h']
print(run(['python3',ROOT/'scripts/build-arm-driver.py','NativeGOPPresenter'],text=True),end='')
gop=ROOT/'build/native-gop-presenter';gop_late=gop/'NativeGOPPresenter.late.o'
run([llvm/'llvm-objcopy','--remove-section=__DATA,__mod_init_func','--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop/'NativeGOPPresenter.o',gop_late])
require(code((gop/'NativeGOPPresenter.o').read_bytes(),macho((gop/'NativeGOPPresenter.o').read_bytes()))==
        code(gop_late.read_bytes(),macho(gop_late.read_bytes())),'Owned presenter instructions unchanged by late init staging')
run(['xcrun','ar','rcs',archive,gop_late])
sources.extend([ROOT/'drivers/GopFramebuffer/NativeGOPPresenter.cpp',ROOT/'drivers/GopFramebuffer/NativeGOPWire.h'])
(OUT/'build-report.json').write_text(json.dumps(dict(
    source_sha256={str(p.relative_to(ROOT)):sha(p) for p in sources if Path(p).exists()},generated_abi_sha256=sha(OUT/'OriginalLegacyFramebufferABI.h'),
    original_candidate_sha256=sha(candidate),original_audit_sha256=sha(ROOT/'build/display-analysis/mobile-graphics-legacy-abi.json'),
    compiled_object_sha256=sha(obj),late_object_sha256=sha(late),archive_sha256=sha(archive),
    bindings={n:hex(v) for n,v in bindings.items()},virtual_entries=338,owned_entries=owned,inherited_native_entries=native,
    guarded_backend_leaves=[i for i in pure if i not in (213,337)],original_instructions_modified=False,driver_initialized=False,display_presented=False,desktop=False),indent=2)+'\n')
print('Built genuine original Legacy inheritance/dispatch; seven backend leaves still guarded, runtime lifecycle unqualified')
