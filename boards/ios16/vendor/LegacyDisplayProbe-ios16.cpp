// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded offline original lifecycle instrument; no desktop claim.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSData.h>
#include <kern/task.h>
#include <kern/clock.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include "DroidVMVirtioGpu.h"
// As a kext of the collection (ipados27/kexts/DroidVMGraphics.json, compiled with DROIDVM_NATIVE_KEXT=1), with the GPU: the
// display's classes register as the kext loads, after IOMobileGraphicsFamily; the kext's starter runs both probes below once IOBSD
// is published, and the kernel keeps the rest of the late probe (DroidVMLateProbe.cpp).
#if !DROIDVM_NATIVE_KEXT
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
#endif
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" IOService *native_legacy_display_allocate_late(void);
extern "C" IOService *native_gop_presenter_create(void);
static IOService *pendingLegacyDisplay;
static IOService *activeGOPPresenter,*activeGOPNub;
// GPU hand-off presenter (sheng-fb-gpu=1, phase 4): lives beside the display driver, which offers it frames instead of copying them.
static IOService *gpuHandoffPresenter;
extern "C" bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
extern "C" void native_gop_presenter_set_source(IOService *presenter,IOService *nub);
volatile uint32_t native_legacy_gpu_fallbacks,native_legacy_gpu_last_status;
static IOService *activeLegacyDisplay;
// Keep one diagnostic mapping alive until reboot, even after backend stop.
// The pulse is permanently closed before any system-frame copy.
static IOMemoryMap *diagnosticAnchorMapping;
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) __attribute__((weak_import));
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded,unitRotationAdded;
static void finishUnitScalePolicy(bool keep) {
    if(unitScaleChosen && !keep) {
        if(unitScaleAdded)unitScaleChosen->removeProperty("display-scale");
        if(unitRotationAdded)unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);unitScaleAdded=false;unitRotationAdded=false;
}
static bool publishOrMatchWord(IORegistryEntry *entry,const char *key,uint32_t value,bool &added) {
    OSObject *previous=entry->getProperty(key);
    if(previous) {
        OSData *data=OSDynamicCast(OSData,previous);uint32_t word=0;
        if(!data || data->getLength()!=sizeof(word))return false;
        memcpy(&word,data->getBytesNoCopy(),sizeof(word));return word==value;
    }
    OSData *data=OSData::withBytes(&value,sizeof(value));
    bool result=data && entry->setProperty(key,data);OSSafeReleaseNULL(data);added=result;return result;
}
extern "C" {
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status=-1;
volatile uint32_t native_legacy_init_result,native_legacy_start_result,native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match,native_legacy_object_size,native_legacy_released;
volatile uint64_t native_legacy_object,native_legacy_nub,native_legacy_workloop;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object,native_legacy_guard_caller;
volatile int native_legacy_surface_status=-1;
volatile uint32_t native_legacy_surface_found;
volatile uint64_t native_legacy_video_base,native_legacy_video_bytes;
volatile uint64_t native_legacy_gop_map,native_legacy_gop_virtual,native_legacy_gop_physical,native_legacy_gop_bytes;
volatile uint32_t native_legacy_gop_width,native_legacy_gop_height;
volatile uint32_t native_legacy_registration_calls,native_legacy_properties_length;
volatile uint32_t native_legacy_dt_attached;
volatile int native_legacy_unit_scale_status=-1;
volatile uint32_t native_legacy_unit_scale_calls,native_legacy_chosen_scale,native_legacy_chosen_rotation;
volatile uint32_t native_legacy_pm_stage,native_legacy_pm_calls,native_legacy_pm_callbacks,native_legacy_pm_ordinal;
volatile int native_legacy_pm_status=-1;
volatile uint32_t native_legacy_swap_validation_calls,native_legacy_swap_validation_result,native_legacy_swap_validation_reason;
volatile uint64_t native_legacy_swap_request,native_legacy_swap_surface;
volatile uint32_t native_legacy_transfer_calls;
volatile int native_legacy_transfer_status=-1;
volatile uint64_t native_legacy_transfer_bytes,native_legacy_transfer_request;
volatile uint32_t native_legacy_retirement_calls,native_legacy_retired_generation,native_legacy_presented_generation,native_legacy_retired_frames;
volatile uint64_t native_legacy_retired_current,native_legacy_retired_pending;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls,native_legacy_client_type;
volatile int native_legacy_client_pid,native_legacy_client_status=-1;
volatile uint64_t native_legacy_client_task,native_legacy_client_object;
char native_legacy_client_class[64];
// Round 39 probe array. Defined by the kernel in __DATA,__bss (osfmk/kern/startup.c, right after
// round 38's native_boot_marker), so the host reads it by symbol through the same delta rule. Slot 0
// holds this boot's nonce (low 32 bits, high 32 = 0x554E5831); every other slot is stamped with
// 0x554E5831 ^ nonce in its upper half, which is what makes a slot written by an earlier boot
// (__bss is not zeroed by the loader) recognisable. Slots 1..6 are written from here, 0/7..10 from
// the kernel; nothing here changes a decision, a return or a wait.  Round 43 grows the array to 32
// slots (19..31: client identity + the shape of the values we publish, build/round43/R43-CLIENT-ID.md).
extern volatile uint64_t native_boot_probe[32];
#define NATIVE_PROBE_MAGIC (0x554E5831u ^ (uint32_t)native_boot_probe[0])
#define NATIVE_PROBE_STAMP(slot,payload) \
    (native_boot_probe[slot] = ((uint64_t)NATIVE_PROBE_MAGIC << 32) | (uint64_t)((payload) & 0xFFFFFFFFu))
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern int boot_progress_prepare_scanout(void) __attribute__((weak_import));
extern void boot_progress_cancel_scanout(void) __attribute__((weak_import));
extern void boot_progress_stage(const char *) __attribute__((weak_import));
volatile uint32_t native_legacy_prepare_calls,native_legacy_prepare_reason,native_legacy_prepare_attempts;
volatile uint32_t native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts;
volatile uint64_t native_legacy_prepare_wait_us;
static uint64_t probeNowUs(void) {uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls=native_legacy_prepare_calls+1;native_legacy_prepare_reason=0;native_legacy_prepare_attempts=0;
    if (!boot_progress_prepare_scanout) return true;
    if (ml_at_interrupt_context()) {native_legacy_prepare_reason=1;return false;}
    if (!ml_get_interrupts_enabled()) {native_legacy_prepare_reason=2;return false;}
    // Yield to any in-flight diagnostic writer; never spin on a preempted
    // holder or claim a frame that the console can still overwrite.
    const uint64_t began=probeNowUs();
    for (unsigned attempt=0;attempt<100;++attempt) {
        native_legacy_prepare_attempts=attempt+1;
        if (boot_progress_prepare_scanout()) {
            if(attempt) {
                native_legacy_prepare_retried=native_legacy_prepare_retried+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
                if(attempt+1>native_legacy_prepare_max_attempts)native_legacy_prepare_max_attempts=attempt+1;
            }
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures=native_legacy_prepare_failures+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
    native_legacy_prepare_reason=3;
    if(boot_progress_cancel_scanout)boot_progress_cancel_scanout();
    return false;
}
__attribute__((noinline)) void native_legacy_display_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_gop_mapping_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_client_checkpoint(void) {__asm__ volatile("" ::: "memory");}
void native_legacy_pm_observed(unsigned stage,IOReturn status,unsigned long ordinal) {
    native_legacy_pm_stage=stage;native_legacy_pm_status=status;native_legacy_pm_ordinal=(uint32_t)ordinal;
    native_legacy_pm_calls=native_legacy_pm_calls+1;
    if(stage==3)native_legacy_pm_callbacks=native_legacy_pm_callbacks+1;
}
__attribute__((noinline)) void native_legacy_swap_validation_checkpoint(bool,unsigned,const void *,const void *) {__asm__ volatile("" ::: "memory");}
// Last rejected swap request, copied from the original request layout the validator reads (offsets
// qualified in NativeLegacyDisplay::validateSwap). Observation only; nothing here changes the verdict.
volatile uint32_t native_legacy_swap_accepted_count,native_legacy_swap_rejected_count,native_legacy_rej_reason;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3],native_legacy_rej_options[3],native_legacy_rej_size[2],native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];   // width, height, format, planes, stride, allocation, descriptor bytes of the last rejected surface
// The last rejected request itself. The request lives in the kernel heap, whose virtual addresses are
// not derivable from the text slide, so the whole buffer is copied here where the host can read it by
// symbol. 0x8a8 is the largest offset the original verifier touches.
volatile uint8_t native_legacy_rej_bytes[0x8a8];
volatile uint32_t native_legacy_rej_bytes_len;
volatile uint32_t native_legacy_kick_calls,native_legacy_kick_stage;
volatile uint64_t native_legacy_kick_surface;
volatile uint32_t native_legacy_gate[6];
volatile uint32_t native_legacy_kick_gate[6];
// Execution-order ring of the selector-5 submit, the swap kick and the retirement path. A wedge that
// freezes the guest log can still be read out of guest memory by symbol: the last 64 events carry a
// physical-counter timestamp (cntfrq_el0) and the per-tag counters and last times show which stage
// stopped. Observation only; nothing here changes a decision.
#define NATIVE_LEGACY_EVENTS 64
volatile uint32_t native_legacy_ev_pos;
volatile uint64_t native_legacy_ev_ring_time[NATIVE_LEGACY_EVENTS];
volatile uint32_t native_legacy_ev_ring_tag[NATIVE_LEGACY_EVENTS];
volatile uint32_t native_legacy_ev_ring_info[NATIVE_LEGACY_EVENTS];
volatile uint32_t native_legacy_ev_count[32];
volatile uint64_t native_legacy_ev_last[32];
volatile uint64_t native_legacy_ev_display,native_legacy_ev_request,native_legacy_ev_head,native_legacy_ev_next,native_legacy_ev_tail;
// The first surfaced swap request's surface, copied out word for word before any getter is called, so
// the field layout the kit's offsets assume can be checked against this board's IOSurface. The other
// words are the values the validator read and the descriptor object it dereferenced.
volatile uint64_t native_legacy_ev_surface,native_legacy_ev_memory,native_legacy_ev_memory_len;
volatile uint64_t native_legacy_ev_surface_wh,native_legacy_ev_surface_fmt;
volatile uint64_t native_legacy_ev_surface_stride,native_legacy_ev_surface_alloc;
volatile uint64_t native_legacy_ev_surface_bytes[64];
extern "C" void native_legacy_surface_dumped(void *surface) {
    if(!surface)return;
    native_legacy_ev_surface=(uint64_t)surface;
    memcpy((void *)native_legacy_ev_surface_bytes,surface,0x200);
}
extern "C" void native_legacy_ev(unsigned tag,unsigned info) {
    uint64_t now;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(now));
    uint32_t pos=native_legacy_ev_pos;native_legacy_ev_pos=pos+1;pos&=NATIVE_LEGACY_EVENTS-1;
    native_legacy_ev_ring_time[pos]=now;native_legacy_ev_ring_tag[pos]=tag;native_legacy_ev_ring_info[pos]=info;
    if(tag<32){native_legacy_ev_count[tag]=native_legacy_ev_count[tag]+1;native_legacy_ev_last[tag]=now;}
    // Round 39, slot 3: the swap submit. tag 1 is the swap-selector entry (NativeLegacyDisplay's
    // externalMethod stamps it for selector 3|4|5|6) and 5 of those four is the submit -- the one
    // whose queue validation starts the swap chain. hit is computed with cset, so no branch is added.
    uint32_t hit=(uint32_t)((tag==1u)&(info==5u));
    NATIVE_PROBE_STAMP(3,(uint32_t)native_boot_probe[3]+hit);
    // Round 41, slots 11..14: which selectors the client actually sends.  tag 30 is the externalMethod
    // entry (NativeLegacyDisplay stamps it once per call, for every selector, before any decision);
    // [11] last selector, [12] selector-0 count, [13] the block/layer reads 43|44|56, and [14] a hit
    // bitmap whose bit (selector & 31) says the selector was seen.  One store site, no branch, and no
    // verdict, buffer or return value is touched.
    if(tag==30u){
        NATIVE_PROBE_STAMP(11,info);
        NATIVE_PROBE_STAMP(12,(uint32_t)native_boot_probe[12]+(uint32_t)(info==0u));
        NATIVE_PROBE_STAMP(13,(uint32_t)native_boot_probe[13]+(uint32_t)((info==43u)|(info==44u)|(info==56u)));
        NATIVE_PROBE_STAMP(14,(uint32_t)(native_boot_probe[14]|(1ull<<(info&31u))));
    }
}
// Round 48: the fifth array.  native_boot_probe[11..14] only keeps the *last* selector and a 32-bit
// seen-map, so it cannot say how many times each selector ran or what each one returned.  This array
// answers the whole protocol on its own, at one store site, without touching any decision.  Layout
// (little-endian 64-bit slots, __DATA,__bss of this kext, beside native_legacy_ev_count):
//
//   [0]      header  = 0x53454C31 << 32 | (uint32_t)native_boot_probe[0]  (magic + this boot's nonce)
//   [1]      total externalMethod calls, low 32 bits (raw counter; header proves it is this boot's)
//   [2..5]   256-bit "selector seen" bitmap: bit(sel) of slot 2+sel/64
//   [6..37]  per-selector call count, uint8 saturating: byte(sel) of slot 6+sel/8,  sel 0..255
//   [38..64] exact IOReturn of selector 64..90: slot 38+(sel-64) = magic<<32 | (rc & 0xFFFFFFFF)
//   [65..72] last 8 calls as a ring: sel<<32 | (rc & 0xFFFF), at 65+(total&7)
//   [73]     the last selector that returned anything but success: sel<<32 | full 32-bit rc
//   [74]     selector 17 only: calls<<32 | last args->structureInputSize (0xC0C = the 3084-byte table)
//
// magic here is 0x554E5831 ^ nonce, the same stamp the probe arrays use, so a slot left by an earlier
// boot fails the reader's test.  The header is (re)blessed whenever the nonce differs, which also
// clears nothing else: the reader must read [1..72] only after [0] matches.
// Round 52: the sixth array's writer (defined after the vsync counters below, which its snapshot reads).
extern "C" void native_legacy_r52_note(unsigned kind,uint32_t value);
volatile uint64_t native_boot_sel[80];
extern "C" void native_legacy_sel_record(unsigned selector,uint32_t rc) {
    const uint64_t magic=((uint64_t)0x554E5831u)^(uint32_t)native_boot_probe[0];
    if((uint32_t)(native_boot_sel[0]>>32)!=(uint32_t)0x53454C31u ||
       (uint32_t)native_boot_sel[0]!=(uint32_t)native_boot_probe[0])
        native_boot_sel[0]=((uint64_t)0x53454C31u<<32)|(uint64_t)(uint32_t)native_boot_probe[0];
    native_boot_sel[1]=(uint64_t)((uint32_t)native_boot_sel[1]+1u);
    if(selector<256u) {
        volatile uint64_t *bm=&native_boot_sel[2u+(selector>>6)];
        *bm=(*bm)|((uint64_t)1<<(selector&63u));
        volatile uint64_t *ct=&native_boot_sel[6u+(selector>>3)];
        const unsigned shift=8u*(selector&7u);
        uint32_t c=(uint32_t)(((*ct)>>shift)&0xffu);
        if(c<255u)c++;
        *ct=((*ct)&~((uint64_t)0xffu<<shift))|((uint64_t)c<<shift);
    }
    if(selector>=64u && selector<=90u)
        native_boot_sel[38u+(selector-64u)]=(magic<<32)|(uint64_t)rc;
    {
        volatile uint64_t *rl=&native_boot_sel[65u+(native_boot_sel[1]&7u)];
        *rl=((uint64_t)(selector&0xffffu)<<32)|(uint64_t)(rc&0xffffu);
    }
    // Round 50, slot 73: the last selector that returned anything but success, with its **full** 32-bit
    // IOReturn.  The ring keeps only the low 16 bits, which is enough to recognise 0x02C7 but not to
    // read it as the kIOReturnUnsupported it is; this slot keeps sel<<32 | rc whole.  One store, no
    // branch on the value, and no decision reads it.
    if((rc&0xFFFFFFFFu)!=0u)
        native_boot_sel[73]=((uint64_t)(selector&0xFFFFFFFFu)<<32)|(uint64_t)(rc&0xFFFFFFFFu);
    // Round 52: refresh the sixth array's snapshot slots on every externalMethod (kind 8 adds no counter).
    native_legacy_r52_note(8u,selector);
}
// Round 50, slot 74: selector 17 (setGammaTable) is the only bring-up call whose argument is a 3084-byte
// structure *input* and whose answer carries no output at all, so neither the bitmap, the counter nor the
// ring can say whether the caller really sent a table or an empty block.  This stamps
// calls<<32 | last args->structureInputSize; 0xC0C is the size 20F66's own handler demands, and it is
// also what proves the size, because that handler answers 0xe00002c2 for any other length.
extern "C" void native_legacy_gamma_note(unsigned size) {
    volatile uint64_t *p=&native_boot_sel[74];
    const uint32_t calls=(uint32_t)(*p>>32)+1u;
    *p=((uint64_t)calls<<32)|(uint64_t)((uint32_t)size&0xFFFFFFFFu);
}
// Round 42, slots 15..18: the property layer.  NativeLegacyDisplay::publishDisplayModes() computes all
// four words itself and only stores them here, so nothing in this file decides anything:
//   which=0 -> [15] bitmap, bit0 TimingElements / 1 ColorElements / 2 DisplayAttributes /
//                  3 IOMFBNumLayers setProperty returned true; bits 4..7 the same four keys read back
//                  through getProperty afterwards.
//   which=1 -> [16] number of those eight bits that are set ("published keys").
//   which=2 -> [17] last property a consumer read from this service: 1 ColorElements, 2 TimingElements,
//                  3 DisplayAttributes, 4 IOMFBNumLayers, 5 any other key, 0 none since boot.
//   which=3 -> [18] DisplayAttributes' OSSerialize length in bytes after it was published (0: the
//                  dictionary could not be serialised, or was never published).
extern "C" void native_legacy_props(unsigned which,uint64_t value) {
    switch(which){
    case 0: NATIVE_PROBE_STAMP(15,(uint32_t)value);break;
    case 1: NATIVE_PROBE_STAMP(16,(uint32_t)value);break;
    case 2: NATIVE_PROBE_STAMP(17,(uint32_t)value);break;
    case 3: NATIVE_PROBE_STAMP(18,(uint32_t)value);break;
    default: break;
    }
}
// Round 43, slots 19/20/29/30: the *process name* of the client that opened the display, 16 bytes of
// p_comm split into four 4-byte ASCII chunks.  Each slot keeps the per-boot tag in its high 32 bits
// (0x554E5831 ^ nonce, the same rule as every other slot), so only 32 bits remain for the payload --
// four ASCII bytes, not eight.  Decoding: b = slot & 0xFFFFFFFF; c0 = b&0xFF, c1 = (b>>8)&0xFF,
// c2 = (b>>16)&0xFF, c3 = (b>>24)&0xFF (little-endian byte order of the four name bytes).  A slot from
// an earlier boot fails the high-32 magic test, so a stale name cannot be mistaken for this boot's.
//   chunk 0 -> [19] name bytes 0..3   chunk 1 -> [20] name bytes 4..7
//   chunk 2 -> [29] name bytes 8..11  chunk 3 -> [30] name bytes 12..15
extern "C" void native_legacy_client_name(unsigned chunk,uint32_t word) {
    switch(chunk){
    case 0: NATIVE_PROBE_STAMP(19,word);break;
    case 1: NATIVE_PROBE_STAMP(20,word);break;
    case 2: NATIVE_PROBE_STAMP(29,word);break;
    case 3: NATIVE_PROBE_STAMP(30,word);break;
    default: break;
    }
}
// Round 43, slots 21..25,31: the shape of the values we hand the importer.  publishDisplayModes()
// computes every word itself and only stores it here; nothing in this file decides anything.
//   which=0 -> [21] client pid (a second, single-purpose copy of slot 2's word)
//   which=1 -> [22] TimingElements: element count (low 16) | bytes of one element's ElementData (high 16)
//   which=2 -> [23] ColorElements:  element count (low 16) | bytes of one element's ElementData (high 16)
//   which=3 -> [24] DisplayAttributes: dictionary entries (low 16) | serialised length in bytes (high 16)
//   which=4 -> [25] DisplayAttributes first key, name bytes 0..3 (same 4-byte ASCII packing as above)
//   which=5 -> [31] DisplayAttributes first key, name bytes 4..7
extern "C" void native_legacy_pub_shape(unsigned which,uint64_t value) {
    switch(which){
    case 0: NATIVE_PROBE_STAMP(21,(uint32_t)value);break;
    case 1: NATIVE_PROBE_STAMP(22,(uint32_t)value);break;
    case 2: NATIVE_PROBE_STAMP(23,(uint32_t)value);break;
    case 3: NATIVE_PROBE_STAMP(24,(uint32_t)value);break;
    case 4: NATIVE_PROBE_STAMP(25,(uint32_t)value);break;
    case 5: NATIVE_PROBE_STAMP(31,(uint32_t)value);break;
    default: break;
    }
}
// Round 43, slots 26/27/28: how many times a *consumer* asked this service for each of the three keys
// the importer reads, in its own read order.  A count that stays 0 while an earlier one climbs is the
// key the consumer stopped at.  key: 0 ColorElements->[26], 1 TimingElements->[27],
// 2 DisplayAttributes->[28].  The read-and-add is the same store-only idiom as slots 12/13; it is not
// atomic, so a torn increment under concurrency can undercount -- it never names a wrong key.
extern "C" void native_legacy_key_read(unsigned key) {
    switch(key){
    case 0: NATIVE_PROBE_STAMP(26,(uint32_t)native_boot_probe[26]+1u);break;
    case 1: NATIVE_PROBE_STAMP(27,(uint32_t)native_boot_probe[27]+1u);break;
    case 2: NATIVE_PROBE_STAMP(28,(uint32_t)native_boot_probe[28]+1u);break;
    default: break;
    }
}
void native_legacy_surface_rejected(uint64_t width,uint64_t height,uint32_t format,uint32_t planes,uint64_t stride,uint64_t allocation,uint64_t bytes) {
    native_legacy_rej_surface[0]=width;native_legacy_rej_surface[1]=height;native_legacy_rej_surface[2]=format;native_legacy_rej_surface[3]=planes;
    native_legacy_rej_surface[4]=stride;native_legacy_rej_surface[5]=allocation;native_legacy_rej_surface[6]=bytes;
}
static void recordRejectedSwap(unsigned reason,const void *request,const void *surface) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(request);
    if(!bytes)return;
    native_legacy_rej_reason=reason;
    // iOS 16 keeps the four surface pointers at +0x888 (the original slot-296 verifier reads
    // [request+0x888+i*8] and the single pointer at +0x898).
    uint64_t surfaces[4]={};memcpy(surfaces,bytes+2184,sizeof(surfaces));
    for(unsigned i=0;i<4;++i)native_legacy_rej_surfaces[i]=surfaces[i];
    memcpy((void *)native_legacy_rej_bytes,bytes,sizeof(native_legacy_rej_bytes));
    native_legacy_rej_bytes_len=sizeof(native_legacy_rej_bytes);
    const unsigned stateOffsets[3]={792,796,800},optionOffsets[3]={804,808,812};
    for(unsigned i=0;i<3;++i){uint32_t a=0,b=0;memcpy(&a,bytes+stateOffsets[i],4);memcpy(&b,bytes+optionOffsets[i],4);
        native_legacy_rej_state[i]=a;native_legacy_rej_options[i]=b;}
    uint32_t w=0,h=0;memcpy(&w,bytes+816,4);memcpy(&h,bytes+820,4);native_legacy_rej_size[0]=w;native_legacy_rej_size[1]=h;
    const unsigned rectOffsets[2]={17,81};
    for(unsigned r=0;r<2;++r){uint32_t rect[4]={};memcpy(rect,bytes+rectOffsets[r],sizeof(rect));
        for(unsigned i=0;i<4;++i)native_legacy_rej_rects[r][i]=rect[i];}
    char name[32]={};
    if(surface){const OSObject *object=reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta=object->getMetaClass();const char *cls=meta?meta->getClassName():nullptr;
        if(cls)strlcpy(name,cls,sizeof(name));}
    memcpy(native_legacy_rej_class,name,sizeof(name));
}
// Content statistics of presented frames (copy = kind 0, blank fill = kind 1): the first 32 are kept, with the time
// in seconds since the first frame. A per-frame record shows the animation cadence and when the OS blanks the panel.
#define NATIVE_LEGACY_FRAMES 32
volatile uint32_t native_legacy_frame_count;
volatile uint32_t native_legacy_frame_kind[NATIVE_LEGACY_FRAMES];
volatile uint32_t native_legacy_frame_time[NATIVE_LEGACY_FRAMES];
volatile uint64_t native_legacy_frame_stats[NATIVE_LEGACY_FRAMES][5];
static uint64_t frameEpoch;
void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy) {
    if(kind<2)droidvm_virtio_gpu_boot_dirty();
    uint32_t n=native_legacy_frame_count;
    uint64_t now,frequency;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(now));__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
    if(!frameEpoch)frameEpoch=now;
    if(n<NATIVE_LEGACY_FRAMES) {
        native_legacy_frame_kind[n]=kind;
        native_legacy_frame_time[n]=frequency?(uint32_t)((now-frameEpoch)/frequency):0;
        native_legacy_frame_stats[n][0]=count;native_legacy_frame_stats[n][1]=minx;native_legacy_frame_stats[n][2]=miny;
        native_legacy_frame_stats[n][3]=maxx;native_legacy_frame_stats[n][4]=maxy;
    }
    native_legacy_frame_count=n+1;
    // Round 39, slot 6: the frame counter, restated in the probe array so one 64-byte read can tell a
    // copied frame from a stale word without trusting the old counter's address.
    NATIVE_PROBE_STAMP(6,n+1);
}
volatile uint32_t native_legacy_frame_colors[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4],native_legacy_frame_color_other[8];
// Called right after the matching native_legacy_frame_observed(); fills slot count-1 (or the blank slot).
void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other) {
    uint32_t n=native_legacy_frame_count;
    if(!n || n>8)return;   // dominant colours are kept for the first eight frames only
    n-=1;
    for(unsigned i=0;i<4;++i){native_legacy_frame_colors[n][i]=colors[i];native_legacy_frame_color_counts[n][i]=counts[i];}
    native_legacy_frame_color_other[n]=other;
}
// The life of every accepted swap, from the kernel's side: validated (the client submitted it), offered to the GPU copy (or started on the CPU),
// and retired. Times are microseconds since boot; the last 64 are kept.
struct SwapEvent {uint64_t submitted,offered,done;uint32_t number;};
static SwapEvent swapEvents[64];static uint32_t swapEventCount;
extern "C" void native_legacy_swap_stage(unsigned stage) {
    const uint64_t now=probeNowUs();
    uint32_t total=swapEventCount;
    if(stage==0) {
        SwapEvent &e=swapEvents[total%64];e={now,0,0,total+1};swapEventCount=total+1;return;
    }
    uint32_t first=total>64?total-64:0;
    for(uint32_t i=first;i<total;++i) {
        SwapEvent &e=swapEvents[i%64];
        if(stage==1 && !e.offered && !e.done){e.offered=now;return;}
        if(stage==2 && !e.done){e.done=now;if(!e.offered)e.offered=now;return;}
    }
}
extern "C" unsigned native_legacy_swap_timeline(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    uint32_t total=swapEventCount,first=total>40?total-40:0;
    for(uint32_t i=first;i<total && at+90<cap;++i) {
        const SwapEvent &e=swapEvents[i%64];
        uint64_t previous=i>first?swapEvents[(i-1)%64].submitted:e.submitted;
        at+=snprintf(out+at,cap-at,"W%u t=%llu.%03llus +%llums offer=%lldms done=%lldms\n",e.number,(unsigned long long)(e.submitted/1000000),
            (unsigned long long)((e.submitted/1000)%1000),(unsigned long long)((e.submitted-previous)/1000),
            e.offered?(long long)((e.offered-e.submitted)/1000):-1LL,e.done?(long long)((e.done-e.submitted)/1000):-1LL);
    }
    return at;
}
// The display refresh tick (NativeLegacyDisplay, sheng-vsync): vsync messages sent, arms, idle stops, late ticks, starts, refresh
// properties reported at that rate, and the rate.
static volatile uint64_t vsyncEvents[6];
static volatile unsigned vsyncHz;
void native_legacy_vsync_observed(unsigned event,unsigned hz) {
    if(event<6)vsyncEvents[event]=vsyncEvents[event]+1;
    vsyncHz=hz;
}
// Round 52: the sixth array (native_boot_r52, 96 volatile uint64_t, __DATA,__bss, defined by the
// kernel next to the exit probe in bsd/kern/kern_exit.c).  It answers "why is no frame committed":
// is the display client still alive, is the display layer still armed, does the 60 Hz tick run, and
// did backboardd / SpringBoard / runningboardd / WindowServer exit.  Same stamping as the other
// arrays: high 32 bits = 0x554E5831 ^ nonce (nonce = low 32 bits of native_boot_probe[0]), low 32
// bits = payload, so a slot left over from an earlier boot fails the magic test.
//   [0]  marker 0x52320001 (any r52 write stamps it)   [1] newUserClient attempts
//   [2]  newUserClient successes                       [3] clientClose (IOServiceClose) calls
//   [4]  last clientClose IOReturn (full 32 bits)      [5] NativeLegacyClient::free calls
//   [6]  NativeLegacyClient::stop calls                [7] NativeLegacyDisplay::stop calls
//   [8]  NativeLegacyDisplay::free calls               [9] live clients (success - close, floor 0)
//   [10] last newUserClient pid
//   [11] exit bitmap bits0..3 | matched exits << 16  (0 backboardd, 1 SpringBoard, 2 runningboardd,
//        3 WindowServer) -- written by the kernel block in proc_prepareexit()
//   [12] exit counts per name, byte0..byte3 in that order (kernel)
//   [13] last matched exit: (rv & 0xFFFF) | ((nameIdx+1) << 16) (kernel)
//   [14] last matched exit pid (kernel)
//   [15] native_legacy_start_result | (native_legacy_probe_match << 16)
//   [16] native_legacy_kick_calls        [17] native_legacy_frame_count
//   [18] native_legacy_swap_validation_calls
//   [19] vsync tick count (native_legacy_ev_count[17])
//   [20] vsync arm successes (vsyncEvents[0])   [21] sent (vsyncEvents[1])
//   [22] idle (vsyncEvents[2])   [23] started (vsyncEvents[4])   [24] vsyncHz
//   [25] pid of the client that last called registerNotificationPort (0 = none)
//   [26] registerNotificationPort calls
//   [27] ticks that read vsyncWanted()==true (expect 0: vsyncTick clears vsyncArmed first)
//   [28] arm caller bitmap: bit0 startVsync, bit1 kickSwapQueue, bit2 client selector 9
//   [29] swap_validation_result | kick_gate[5] << 8 | kick_stage << 16
//   [30] reserved   [31] last swap_validation_reason
extern "C" volatile uint64_t native_boot_r52[96];
static inline uint32_t r52magic(void){return 0x554E5831u^(uint32_t)native_boot_probe[0];}
static inline uint32_t r52get(unsigned slot){
    volatile uint64_t *p=&native_boot_r52[slot];
    return (uint32_t)(*p>>32)==r52magic()?(uint32_t)(*p):0u;
}
static inline void r52put(unsigned slot,uint32_t payload){
    native_boot_r52[slot]=((uint64_t)r52magic()<<32)|(uint64_t)payload;
}
extern "C" void native_legacy_r52_note(unsigned kind,uint32_t value) {
    r52put(0,0x52320001u);
    r52put(15,(native_legacy_start_result?1u:0u)|(native_legacy_probe_match?0x10000u:0u));
    r52put(16,native_legacy_kick_calls);
    r52put(17,native_legacy_frame_count);
    r52put(18,native_legacy_swap_validation_calls);
    r52put(19,native_legacy_ev_count[17]);
    r52put(20,(uint32_t)vsyncEvents[0]);
    r52put(21,(uint32_t)vsyncEvents[1]);
    r52put(22,(uint32_t)vsyncEvents[2]);
    r52put(23,(uint32_t)vsyncEvents[4]);
    r52put(24,(uint32_t)vsyncHz);
    r52put(29,(native_legacy_swap_validation_result?1u:0u)|((native_legacy_kick_gate[5]&1u)<<8)|
        ((native_legacy_kick_stage&0xFFu)<<16));
    r52put(31,native_legacy_swap_validation_reason);
    switch(kind){
    case 1: r52put(1,r52get(1)+1u);break;                                  /* newUserClient attempt */
    case 2: r52put(2,r52get(2)+1u);r52put(9,r52get(9)+1u);r52put(10,value);break; /* newUserClient success */
    case 3: {uint32_t alive=r52get(9);r52put(3,r52get(3)+1u);r52put(4,value);
             r52put(9,alive?alive-1u:0u);break;}                           /* clientClose(rc) */
    case 4: r52put(6,r52get(6)+1u);break;                                  /* client stop */
    case 5: r52put(5,r52get(5)+1u);break;                                  /* client free */
    case 6: r52put(7,r52get(7)+1u);break;                                  /* display stop */
    case 7: r52put(8,r52get(8)+1u);break;                                  /* display free */
    case 10: case 11: case 12:                                             /* armVsync success, reason=kind-10 */
        r52put(28,r52get(28)|(1u<<(kind-10u)));break;
    case 13: r52put(26,r52get(26)+1u);r52put(25,value);break;              /* registerNotificationPort(pid) */
    case 14: r52put(27,r52get(27)+1u);break;                               /* tick saw wanted==true */
    default: break;                                                        /* 8/9: snapshot only */
    }
}
extern "C" unsigned native_legacy_prepare_report(char *out,unsigned cap) {
    return snprintf(out,cap,"prepare calls=%u failures=%u retried=%u max_attempts=%u waited_ms=%llu vsync hz=%u sent=%llu arms=%llu idle=%llu late=%llu start=%llu refresh=%llu",
        native_legacy_prepare_calls,native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts,
        (unsigned long long)(native_legacy_prepare_wait_us/1000),vsyncHz,(unsigned long long)vsyncEvents[1],(unsigned long long)vsyncEvents[0],
        (unsigned long long)vsyncEvents[2],(unsigned long long)vsyncEvents[3],(unsigned long long)vsyncEvents[4],(unsigned long long)vsyncEvents[5]);
}
void native_legacy_swap_validation_observed(bool accepted,unsigned reason,const void *request,const void *surface) {
    if(accepted)native_legacy_swap_stage(0);
    if(accepted)native_legacy_swap_accepted_count=native_legacy_swap_accepted_count+1;
    else {native_legacy_swap_rejected_count=native_legacy_swap_rejected_count+1;recordRejectedSwap(reason,request,surface);
        // Round 39, slot 5: the reason code of the last rejected swap, low 16 bits. Written only on a
        // rejection (this branch already existed), so a passing validation does not erase the verdict.
        NATIVE_PROBE_STAMP(5,reason);}
    native_legacy_swap_validation_calls=native_legacy_swap_validation_calls+1;
    native_legacy_swap_validation_result=accepted;native_legacy_swap_validation_reason=reason;
    native_legacy_swap_request=(uintptr_t)request;native_legacy_swap_surface=(uintptr_t)surface;
    native_legacy_swap_validation_checkpoint(accepted,reason,request,surface);
    // Round 39, slot 4: accepted | rejected << 16, copied from the two counters this function keeps.
    NATIVE_PROBE_STAMP(4,(uint32_t)(native_legacy_swap_accepted_count&0xFFFFu)|((uint32_t)(native_legacy_swap_rejected_count&0xFFFFu)<<16));
}
// Time of the pixel copy into the scanout buffer (counter ticks): swaps completed, last/maximum/sum, for the banner.
volatile uint64_t native_legacy_copy_n,native_legacy_copy_last,native_legacy_copy_max,native_legacy_copy_sum,native_legacy_copy_bytes_last,native_legacy_copy_bytes_sum;
void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes) {
    native_legacy_copy_bytes_last=bytes;native_legacy_copy_bytes_sum=native_legacy_copy_bytes_sum+bytes;
    native_legacy_copy_n=native_legacy_copy_n+1;native_legacy_copy_last=ticks;native_legacy_copy_sum=native_legacy_copy_sum+ticks;
    if(ticks>native_legacy_copy_max)native_legacy_copy_max=ticks;
}
__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status,const void *request,uint64_t bytes) {
    native_legacy_transfer_calls=native_legacy_transfer_calls+1;
    if(status==kIOReturnSuccess)native_legacy_swap_stage(2);
    native_legacy_transfer_status=status;native_legacy_transfer_request=(uintptr_t)request;native_legacy_transfer_bytes=bytes;
    if(status!=kIOReturnSuccess && boot_progress_stage) {
        char message[120];snprintf(message,sizeof(message),"DISPLAY COPY FAILED status=%08x prepare=%u tries=%u",
          (unsigned)status,native_legacy_prepare_reason,native_legacy_prepare_attempts);
        boot_progress_stage(message);
    }
}
// Whether the frame just offered went to the virtio GPU display. Its host has finished reading a frame when it answers the frame's
// flush (crosvm copies it out: a flip's flush waits for the display's blit to read it, the other sinks read it before returning),
// and the display reports a frame only after that, which is when NativeLegacyDisplay offers the next one. So the swap may retire
// as soon as the display takes it: that releases the frame before, already copied, and the render server may draw the next frame
// while this one waits for its GPU work and its flush (home-page drags about 26 -> 28 fps in an A/B; each frame still waits
// about 20 ms for its GPU work and 20 ms for its flush, one after the other).
static bool offeredToVirtioDisplay;
// 0 retires the virtio display's swaps after its report again, as other clients' (an A/B switch, written in guest memory).
volatile uint32_t droidvm_virtio_retire_on_offer=1;
// format: GopFramebuffer's NGPSwap format (NativeGOPWire.h). The virtio GPU display scans the surface out as it lies, 32-bit BGRA rows
// (NGP_BGRX8888, 1) only; a half-float frame (iPadOS 27's 'RGhA') goes to the GOP presenter's GPU conversion, or the CPU copy.
// A frame neither takes is copied by the CPU (NativeLegacyDisplay's copy, or its half-float conversion) as soon as this returns, and
// the render server submits a swap once its GPU work is submitted, not done: the copy would read the surface before the GPU drew it
// (iPadOS 27's half-float frames showed black, every one). When that copy is what the screen shows -- a format the virtio display
// does not scan out, or no virtio display -- it first waits, as the virtio display's worker does, for the GPU work submitted until
// now: at most DROIDVM_CPU_COPY_WAIT_US, then it copies what is there. A BGRA frame the busy virtio display refused is not waited
// for (that display shows the next one; the copy only keeps the GOP framebuffer current).
extern "C" uint64_t droidvm_virtgpu_submitted(void);
extern "C" bool droidvm_virtgpu_finished(uint64_t order);
extern "C" volatile uint32_t droidvm_virtio_display_state;
volatile uint64_t droidvm_cpu_copy_waits,droidvm_cpu_copy_wait_us,droidvm_cpu_copy_late;
static constexpr uint64_t DROIDVM_CPU_COPY_WAIT_US=200000;
static void waitForGpuWork() {
    const uint64_t work=droidvm_virtgpu_submitted();
    if(droidvm_virtgpu_finished(work))return;
    uint64_t begin=mach_absolute_time(),elapsed=0,ns=0;
    bool drawn=false;
    do {
        delay_for_interval(100,NSEC_PER_USEC);
        drawn=droidvm_virtgpu_finished(work);
        absolutetime_to_nanoseconds(mach_absolute_time()-begin,&ns);elapsed=ns/1000;
    } while(!drawn && elapsed<DROIDVM_CPU_COPY_WAIT_US);
    droidvm_cpu_copy_waits=droidvm_cpu_copy_waits+1;droidvm_cpu_copy_wait_us=droidvm_cpu_copy_wait_us+elapsed;
    if(!drawn)droidvm_cpu_copy_late=droidvm_cpu_copy_late+1;
}
bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    offeredToVirtioDisplay=format==1 && droidvm_virtio_gpu_offer(display,memory,stride,width,height);
    if(offeredToVirtioDisplay)return true;
    if(gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter,display,memory,stride,width,height,format))return true;
    if(format!=1 || droidvm_virtio_display_state!=2)waitForGpuWork();
    return false;
}
extern "C" bool native_legacy_gpu_retires_on_offer(void *) {return offeredToVirtioDisplay && droidvm_virtio_retire_on_offer;}
void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status=(uint32_t)status;native_legacy_gpu_fallbacks=native_legacy_gpu_fallbacks+1;
}
__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(display);
    uint64_t current=0,pending=0;uint32_t completed=0,presented=0,frames=0;
    memcpy(&current,bytes+5472,8);memcpy(&pending,bytes+5480,8);
    memcpy(&completed,bytes+5820,4);memcpy(&presented,bytes+5824,4);memcpy(&frames,bytes+252,4);
    native_legacy_retired_current=current;native_legacy_retired_pending=pending;
    native_legacy_retired_generation=completed;native_legacy_presented_generation=presented;native_legacy_retired_frames=frames;
    native_legacy_retirement_calls=native_legacy_retirement_calls+1;
}
// The display object's properties as they are now (the registration copy above predates setDisplayRefreshProperties and the rest): for the
// UFS log. Returns the bytes written (NUL-terminated).
extern "C" unsigned native_legacy_properties_now(char *out,unsigned cap) {
    if(!out || !cap)return 0;
    out[0]=0;
    IOService *display=reinterpret_cast<IOService *>(native_legacy_object);
    if(!display)return 0;
    OSSerialize *xml=OSSerialize::withCapacity(8192);
    unsigned size=0;
    if(xml && display->serializeProperties(xml)) {
        size=xml->getLength();if(size>=cap)size=cap-1;
        memcpy(out,xml->text(),size);out[size]=0;
    }
    OSSafeReleaseNULL(xml);
    return size;
}
void native_legacy_registration_observed(IOService *display) {
    native_legacy_registration_calls=native_legacy_registration_calls+1;
    OSSerialize *xml=OSSerialize::withCapacity(2048);
    if(xml && display->serializeProperties(xml)) {
        unsigned size=xml->getLength();if(size>=sizeof(native_legacy_properties))size=sizeof(native_legacy_properties)-1;
        memcpy(native_legacy_properties,xml->text(),size);native_legacy_properties[size]=0;native_legacy_properties_length=size;
    }
    OSSafeReleaseNULL(xml);
}
void native_legacy_client_enter(task_t task,uint32_t type) {
    native_legacy_client_calls=native_legacy_client_calls+1;native_legacy_client_task=(uintptr_t)task;
    native_legacy_client_type=type;
    // Round 43: resolve the client's process.  get_bsdtask_info() returns the proc_t XNU attached to
    // the task (set_bsdtask_info() in bsd/kern/kern_fork.c) and proc_pid() reads its pid -- both are
    // plain BSD functions declared in the public sys/proc.h, so they link without the kernel-private
    // proc layout.  struct proc's *fields* are opaque to a kext (EXPORT_HDRS does not carry
    // proc_internal.h), so p_comm is read through the exported accessor proc_name(pid,buf,size)
    // (bsd/sys/proc.h:281), not by dereferencing the pointer: proc_name() strlcpy's p_comm into buf
    // and NUL-terminates, and writes an empty buf when the pid is gone, so a null proc -> empty name.
    proc_t proc=task?(proc_t)get_bsdtask_info(task):nullptr;
    native_legacy_client_pid=proc?proc_pid(proc):0;
    char nameBuf[17]={0};
    if(native_legacy_client_pid>0)proc_name(native_legacy_client_pid,nameBuf,(int)sizeof(nameBuf));
    // Round 39, slots 1 and 2: the framebuffer user client was opened, and by whom. Only a user task
    // can reach newUserClient() (IOConnectTrap), so a non-zero pid here is the "a process is talking
    // to the display" fact, and a zero slot 1 says no process ever did.
    NATIVE_PROBE_STAMP(1,native_legacy_client_calls);
    NATIVE_PROBE_STAMP(2,(uint32_t)native_legacy_client_pid);
    // Round 43: paste p_comm's first 16 bytes into four 4-byte ASCII chunks (slots 19/20/29/30) and
    // restate the pid in slot 21.  A null proc leaves the chunks 0, which decodes to an empty name --
    // itself the answer to "did we ever get a process here".
    uint32_t nameChunk[4]={0u,0u,0u,0u};
    for(unsigned i=0;i<16;++i)nameChunk[i>>2]|=(uint32_t)(uint8_t)nameBuf[i]<<((i&3u)*8u);
    native_legacy_client_name(0,nameChunk[0]);native_legacy_client_name(1,nameChunk[1]);
    native_legacy_client_name(2,nameChunk[2]);native_legacy_client_name(3,nameChunk[3]);
    native_legacy_pub_shape(0,(uint32_t)native_legacy_client_pid);
}
// Every framebuffer user client seen (object, pid), with what it does: the original client's vtable is copied and two entries (externalMethod, slot 168,
// and registerNotificationPort(port,type,refCon), slot 175) are pointed at wrappers that count and forward to the original function. The original code
// is not touched; only this object's vptr names the copy. XNU's ARM64 vptr points at slot 0 (the original code dispatches with ldr x8,[vptr,#slot*8]).
enum {kSeenClients=8,kSelectors=96,kRegEvents=8,kVtableSlots=256};
struct ClientStat {
    uintptr_t object;int pid;uint32_t calls,fails;uint32_t selector_calls[kSelectors],selector_fails[kSelectors],selector_status[kSelectors];
    unsigned regs;struct {uint32_t type;uint64_t port;uint32_t ref,status;} reg[kRegEvents];
    uint64_t sel6_first[3],sel6_last[3];uint32_t sel6_distinct;uint64_t sel6_seen[8][3];uint32_t sel6_calls[8],sel6_fails[8],sel6_status[8];
    uint32_t seq_count;struct {uint32_t a,b,c,status,done,presented;} seq[24];
    uintptr_t original_external,original_register;
};
static ClientStat seenClients[kSeenClients];static unsigned seenClientCount;
typedef IOReturn (*ExternalFn)(IOUserClient *,uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *);
typedef IOReturn (*RegisterFn)(IOUserClient *,mach_port_t,UInt32,UInt32);
static ClientStat *statFor(IOUserClient *client) {
    for(unsigned i=0;i<seenClientCount;++i)if(seenClients[i].object==(uintptr_t)client)return &seenClients[i];
    return nullptr;
}
static IOReturn wrappedExternal(IOUserClient *client,uint32_t selector,IOExternalMethodArguments *args,IOExternalMethodDispatch *dispatch,OSObject *target,void *ref) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<ExternalFn>(stat->original_external)(client,selector,args,dispatch,target,ref):kIOReturnNotAttached;
    if(stat) {
        if(selector==6 && args && args->scalarInput && args->scalarInputCount>=3) {
            const uint64_t *in=args->scalarInput;
            if(!stat->sel6_distinct && !stat->sel6_first[0] && !stat->sel6_first[1])memcpy(stat->sel6_first,in,sizeof stat->sel6_first);
            memcpy(stat->sel6_last,in,sizeof stat->sel6_last);
            int at=-1;
            for(unsigned k=0;k<stat->sel6_distinct && k<8;++k)if(!memcmp(stat->sel6_seen[k],in,24))at=(int)k;
            if(at<0 && stat->sel6_distinct<8){at=(int)stat->sel6_distinct++;memcpy(stat->sel6_seen[at],in,24);}
            if(stat->seq_count<24){
                auto &e=stat->seq[stat->seq_count++];e.a=(uint32_t)in[0];e.b=(uint32_t)in[1];e.c=(uint32_t)in[2];e.status=(uint32_t)status;
                const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
                e.done=e.presented=0;if(object){memcpy(&e.done,object+5820,4);memcpy(&e.presented,object+5824,4);}
            }
            if(at>=0){++stat->sel6_calls[at];if(status)++stat->sel6_fails[at];stat->sel6_status[at]=(uint32_t)status;}
        }
        ++stat->calls;if(status)++stat->fails;
        if(selector<kSelectors){++stat->selector_calls[selector];if(status)++stat->selector_fails[selector];stat->selector_status[selector]=(uint32_t)status;}
    }
    return status;
}
static IOReturn wrappedRegister(IOUserClient *client,mach_port_t port,UInt32 type,UInt32 refCon) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<RegisterFn>(stat->original_register)(client,port,type,refCon):kIOReturnNotAttached;
    if(stat && stat->regs<kRegEvents){auto &e=stat->reg[stat->regs++];e.type=type;e.port=(uint64_t)(uintptr_t)port;e.ref=refCon;e.status=(uint32_t)status;}
    native_legacy_r52_note(13u,stat?(uint32_t)stat->pid:0u);
    return status;
}
static void interpose(IOUserClient *client,int pid) {
#if __has_feature(ptrauth_calls)
    // The vtable pointer and its entries are signed: a copied vtable would not authenticate. Clients are not interposed.
    (void)client;(void)pid;return;
#endif
    if(seenClientCount>=kSeenClients)return;
    ClientStat &stat=seenClients[seenClientCount];
    memset(&stat,0,sizeof stat);
    uintptr_t *vtable=*reinterpret_cast<uintptr_t **>(client);
    uintptr_t *copy=static_cast<uintptr_t *>(IOMalloc(kVtableSlots*sizeof(uintptr_t)));
    if(!copy)return;
    memcpy(copy,vtable,kVtableSlots*sizeof(uintptr_t));
    stat.object=(uintptr_t)client;stat.pid=pid;stat.original_external=copy[168];stat.original_register=copy[175];
    copy[168]=(uintptr_t)&wrappedExternal;copy[175]=(uintptr_t)&wrappedRegister;
    ++seenClientCount;
    *reinterpret_cast<uintptr_t **>(client)=copy;
}
// The display object's state words the original wait selector tests (offsets 5832..5864, as dwords), for the log.
// NOTE (20F66): +0x16B0 does not exist in this class -- the measured instance size is 0x1660 and the state setter
// writes requested/powered at +0x1474/+0x1478.  This window is a 21H461-only debug offset, so on 20F66 it reads
// NativeLegacyDisplay's own members (or uninitialised tail), not the original size fields; a run of zeros here is
// expected and must not be read as "the field exists and is zero".
extern "C" unsigned native_legacy_state_words(char *out,unsigned cap) {
    out[0]=0;
    const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
    if(!object)return 0;
    unsigned at=snprintf(out,cap,"d+5808:");
    for(unsigned o=5808;o<5872 && at+16<cap;o+=4){uint32_t v;memcpy(&v,object+o,4);at+=snprintf(out+at,cap-at," %x",v);}
    return at;
}
extern "C" unsigned native_legacy_clients_dump(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    for(unsigned c=0;c<seenClientCount && at+120<cap;++c) {
        const ClientStat &s=seenClients[c];
        at+=snprintf(out+at,cap-at,"C%u pid=%d calls=%u fails=%u regs=%u",c,s.pid,s.calls,s.fails,s.regs);
        for(unsigned r=0;r<s.regs && r<kRegEvents && at+60<cap;++r)
            at+=snprintf(out+at,cap-at," reg(t%u,p%llx,r%x)=%x",s.reg[r].type,(unsigned long long)s.reg[r].port,s.reg[r].ref,s.reg[r].status);
        at+=snprintf(out+at,cap-at,"\n");
        for(unsigned k=0;k<s.sel6_distinct && k<8 && at+100<cap;++k)
            at+=snprintf(out+at,cap-at,"  sel6 args %llx %llx %llx: %u calls %u fails last %x\n",(unsigned long long)s.sel6_seen[k][0],(unsigned long long)s.sel6_seen[k][1],(unsigned long long)s.sel6_seen[k][2],s.sel6_calls[k],s.sel6_fails[k],s.sel6_status[k]);
        for(unsigned k=0;k<s.seq_count && at+90<cap;++k)
            at+=snprintf(out+at,cap-at,"  s6#%u %x %x %x -> %x [5820]=%x [5824]=%x\n",k,s.seq[k].a,s.seq[k].b,s.seq[k].c,s.seq[k].status,s.seq[k].done,s.seq[k].presented);
        unsigned n=0;
        for(unsigned sel=0;sel<kSelectors && at+40<cap;++sel) {
            if(!s.selector_calls[sel])continue;
            if(!n)at+=snprintf(out+at,cap-at,"  sel");
            at+=snprintf(out+at,cap-at," %u:%u/%u/%x",sel,s.selector_calls[sel],s.selector_fails[sel],s.selector_status[sel]);
            if(++n%6==0)at+=snprintf(out+at,cap-at,"\n  sel");
        }
        if(n)at+=snprintf(out+at,cap-at,"\n");
    }
    return at;
}
void native_legacy_client_observed(IOReturn status,IOUserClient *client) {
    if(client && !status)interpose(client,native_legacy_client_pid);
    native_legacy_client_status=status;native_legacy_client_object=(uintptr_t)client;
    if(client)strlcpy(native_legacy_client_class,client->getMetaClass()->getClassName(),sizeof(native_legacy_client_class));
    native_legacy_client_checkpoint();
}
__attribute__((noinline)) bool native_legacy_gop_mapping_observed(IOService *object,IOMemoryMap *mapping,uint32_t width,uint32_t height) {
    if((uintptr_t)object!=native_legacy_object)panic("NativeLegacyDisplay: wrong mapping owner");
    native_legacy_gop_map=(uintptr_t)mapping;native_legacy_gop_virtual=mapping->getVirtualAddress();
    native_legacy_gop_physical=mapping->getPhysicalAddress();native_legacy_gop_bytes=mapping->getLength();
    native_legacy_gop_width=width;native_legacy_gop_height=height;
    if(boot_progress_pulse_anchor && !diagnosticAnchorMapping) {
        PE_Video anchorVideo={};
        if(!PE_current_console(&anchorVideo) && anchorVideo.v_depth==32 &&
           anchorVideo.v_rowBytes<=65536 &&
           anchorVideo.v_width==width && anchorVideo.v_height==height &&
           anchorVideo.v_baseAddr==mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if(boot_progress_pulse_anchor(mapping->getVirtualAddress(),mapping->getLength(),width,height,
                (unsigned)anchorVideo.v_rowBytes))diagnosticAnchorMapping=mapping;
            else mapping->release();
        }
    }
    native_legacy_gop_mapping_checkpoint();
    unsigned enabled=0;PE_parse_boot_argn("offline-legacy-unit-scale",&enabled,sizeof(enabled));
    if(!enabled)return true;
    native_legacy_unit_scale_calls=native_legacy_unit_scale_calls+1;native_legacy_unit_scale_status=1;
    unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    PE_Video video={};
    // The value is the UI scale: logical points = actual scanout pixels / scale (1..3). It changes
    // only the published display-scale; the scanout copy still moves one actual pixel per pixel.
    if(enabled<1 || enabled>3 || phase!=4 || unitScaleChosen || PE_current_console(&video) ||
       video.v_width!=width || video.v_height!=height || video.v_rotate ||
       mapping->getPhysicalAddress()!=video.v_baseAddr)return false;
    // Explicit offline UI policy: `enabled` actual GOP scanout pixels per logical
    // point in each direction (1 = native pixels). This is not physical pixel density,
    // panel timing, an Apple device identity or a synthesized mode list.
    unitScaleChosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    if(!unitScaleChosen || !publishOrMatchWord(unitScaleChosen,"display-scale",enabled,unitScaleAdded) ||
       !publishOrMatchWord(unitScaleChosen,"display-rotation",video.v_rotate,unitRotationAdded)) {
        finishUnitScalePolicy(false);return false;
    }
    OSData *scale=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-scale"));
    OSData *rotation=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale=0,actualRotation=0;
    if(!scale || !rotation || scale->getLength()!=4 || rotation->getLength()!=4) {
        finishUnitScalePolicy(false);return false;
    }
    memcpy(&actualScale,scale->getBytesNoCopy(),4);memcpy(&actualRotation,rotation->getBytesNoCopy(),4);
    native_legacy_chosen_scale=actualScale;native_legacy_chosen_rotation=actualRotation;
    native_legacy_unit_scale_status=actualScale==enabled && actualRotation==video.v_rotate?0:2;
    if(native_legacy_unit_scale_status){finishUnitScalePolicy(false);return false;}
    return true;
}
__attribute__((noreturn,noinline)) void native_legacy_backend_guard(unsigned slot,void *object,void *caller) {
    native_legacy_guard_slot=slot;native_legacy_guard_object=(uintptr_t)object;native_legacy_guard_caller=(uintptr_t)caller;
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u copy=%08x bytes=%llu retire=%u handoff=%u/%u",
      slot,(uint64_t)(uintptr_t)caller,native_legacy_stage,native_legacy_pm_stage,
      native_legacy_swap_validation_result,native_legacy_swap_validation_reason,
      (unsigned)native_legacy_transfer_status,native_legacy_transfer_bytes,native_legacy_retirement_calls,
      native_legacy_prepare_reason,native_legacy_prepare_attempts);
}
void native_legacy_display_probe(void);
void native_legacy_display_probe(void) {
    // The registration path and optional original-userclient inspection both
    // reach this boot-thread entry. Run class constructors only once; a second
    // postModLoad would attempt to register the same metaclasses again.
    if(native_legacy_stage)return;
#if !DROIDVM_NATIVE_KEXT
    native_legacy_stage=1;void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if(!handle){native_legacy_display_checkpoint();return;}
    native_legacy_display_static_init();native_gop_presenter_static_init();native_legacy_meta_status=OSMetaClass::postModLoad(handle);
    if(native_legacy_meta_status){native_legacy_display_checkpoint();return;}
#else
    native_legacy_stage=1;native_legacy_meta_status=0;   // registered as the kext loaded
#endif
    IOLog("ios16: probe: registered meta=%d, reading console\n",(int)native_legacy_meta_status);
    PE_Video video={};native_legacy_stage=2;
    if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height || video.v_depth!=32
        || video.v_rotate || video.v_width>16384 || video.v_height>16384 || video.v_rowBytes<video.v_width*4
        || video.v_rowBytes>UINT64_MAX/video.v_height){native_legacy_display_checkpoint();return;}
    IOLog("ios16: probe: console base=%#llx w=%u h=%u row=%u depth=%u\n",(unsigned long long)video.v_baseAddr,(unsigned)video.v_width,(unsigned)video.v_height,(unsigned)video.v_rowBytes,(unsigned)video.v_depth);
    IOLog("ios16: probe: allocating\n");
    IOService *display=native_legacy_display_allocate();native_legacy_object=(uintptr_t)display;
    IOLog("ios16: probe: allocated %#llx\n",(unsigned long long)native_legacy_object);
    if(!display){native_legacy_display_checkpoint();return;}
    native_legacy_object_size=display->getMetaClass()->getClassSize();
    IOLog("ios16: probe: classSize=%u\n",(unsigned)native_legacy_object_size);
    native_legacy_parent_match=(display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") && display->metaCast("IOService"));
    IOLog("ios16: probe: calling init\n");
    native_legacy_stage=3;native_legacy_init_result=display->init();
    IOLog("ios16: probe: init=%d\n",(int)native_legacy_init_result);
    unsigned phase=1;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    if(native_legacy_init_result && (phase==2 || phase==3 || phase==4)) {
        // IOSurface matches the real IOBSD resource, published by bsd_autoconf.
        // Retain this actual object until that normal lifecycle boundary.
        pendingLegacyDisplay=display;return;
    }
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
extern "C" volatile uint32_t droidvm_virtio_display_refresh_hz;
// The panel's refresh rate for NativeLegacyDisplay (its tick and the refresh properties the render server paces by): boot-arg
// sheng-vsync where given (sheng-vsync=0: no tick, the render server's own 1/60 s, for an A/B), else the virtio GPU scanout's mode, the VM's display
// setting (crosvm's refresh-rate, read from the device's EDID when the display starts, before the framebuffer registers). A mode of
// 60 Hz or less answers 0, as no boot-arg did: no tick, and the render server's own 1/60 s.
extern "C" unsigned native_legacy_refresh_hz(void) {
    unsigned hz=0;
    if(PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz)))return hz;
    return droidvm_virtio_display_refresh_hz>60?droidvm_virtio_display_refresh_hz:0;
}
void native_legacy_display_late_probe(void);
#if !DROIDVM_KEXT_INPUT
extern void native_hid_input_probe(void);
#endif
#if !DROIDVM_KEXT_KEYSTORE
extern void native_keystore_probe(void);
#endif
extern void native_touch_probe(void);
extern void sheng_cpufreq_probe(void);
extern void sheng_gpu_power_probe(void);
void native_legacy_display_late_probe(void) {
    IOLog("ios16: late: enter\n");
    droidvm_virtio_gpu_display_start();
#if !DROIDVM_NATIVE_KEXT   // as a kext, the display and the GPU only: the kernel's late probe runs the rest (DroidVMLateProbe.cpp)
#if !DROIDVM_KEXT_KEYSTORE   // the keystore kext (ipados27/kexts/DroidVMKeyStore.json) runs it from its own starter
    native_keystore_probe();
#endif
    sheng_cpufreq_probe();
#endif
    sheng_gpu_power_probe();
#if !DROIDVM_NATIVE_KEXT
    native_touch_probe();
#if !DROIDVM_KEXT_INPUT   // the input kext (ipados27/kexts/DroidVMInput.json) runs it from its own starter
    native_hid_input_probe();
#endif
#endif
    IOLog("ios16: late: pending display %#llx\n",(unsigned long long)(uintptr_t)pendingLegacyDisplay);
    IOService *display=pendingLegacyDisplay;pendingLegacyDisplay=nullptr;
    native_legacy_surface_status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    IOLog("ios16: late: IOSurface load=%d\n",(int)native_legacy_surface_status);
    if(!display) {
        // The early probe ran before the kernelcache kexts load, so IOMobileFramebufferLegacy had no
        // registered metaclass and nothing could be allocated.  Kexts load for real now, so take the
        // second chance: the service still has to come up under the family's own class, or none of
        // the graphics clients (which match on that class) will ever find it.
        display=native_legacy_display_allocate_late();
        if(!display){IOLog("ios16: late: no display\n");return;}
        native_legacy_object=(uintptr_t)display;
        native_legacy_object_size=display->getMetaClass()->getClassSize();
        native_legacy_parent_match=(display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") && display->metaCast("IOService"));
        native_legacy_stage=3;native_legacy_init_result=display->init();
        IOLog("ios16: late: allocated %#llx classSize=%u init=%d match=%u\n",
            (unsigned long long)native_legacy_object,(unsigned)native_legacy_object_size,
            (int)native_legacy_init_result,(unsigned)native_legacy_parent_match);
        if(!native_legacy_init_result){native_legacy_stage=7;display->release();native_legacy_released=1;return;}
    }
    OSDictionary *matching=IOService::nameMatching("IOCoreSurfaceRoot");
    IOService *surface=matching?IOService::waitForMatchingService(matching,5000000000ULL):nullptr;
    native_legacy_surface_found=surface!=nullptr;OSSafeReleaseNULL(surface);OSSafeReleaseNULL(matching);
    IOLog("ios16: late: surface found=%d\n",(int)native_legacy_surface_found);
    PE_Video video={};
    if(!native_legacy_surface_status && native_legacy_surface_found && !PE_current_console(&video)
        && video.v_baseAddr && video.v_width && video.v_height && video.v_depth==32
        && !video.v_rotate && video.v_width<=16384 && video.v_height<=16384
        && video.v_rowBytes>=video.v_width*4 && video.v_rowBytes<=UINT64_MAX/video.v_height) {
        native_legacy_video_base=video.v_baseAddr;native_legacy_video_bytes=video.v_rowBytes*video.v_height;
        // A real firmware framebuffer resource, with addresses and extent
        // obtained from the actual GOP handoff. It has no invented compatible,
        // display list, panel timing, GPU/fence completion or vendor registers.
#if NATIVE_LEGACY_PLAIN_NUB
        // iPadOS 27: a plain service, as upstream sheng's probe makes it. An IOPlatformDevice expects the platform expert as its
        // provider (compareName calls it), not the resources.
        native_legacy_stage=4;IOService *nub=new IOService;
#else
        IOLog("ios16: late: building nub\n");
        native_legacy_stage=4;IOPlatformDevice *nub=new IOPlatformDevice;
#endif
        native_legacy_nub=(uintptr_t)nub;bool nubAttached=false,nubStarted=false,attached=false,started=false;
        IORegistryEntry *displayTreeParent=nullptr;bool dtAttached=false;
        IOService *parent=IOService::getResourceService();
        IODeviceMemory *memory=IODeviceMemory::withRange(video.v_baseAddr,video.v_rowBytes*video.v_height);
        OSArray *ranges=OSArray::withCapacity(1);
        if(nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory);nub->setDeviceMemory(ranges);nub->setName("NativeGOPFramebuffer");
            nubAttached=nub->attach(parent);if(nubAttached)nubStarted=nub->start(parent);
            if(nubStarted) {
                unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
                if(phase==4) {
                    // This is the actually implemented GOP display subsystem,
                    // attached to its real IOPlatformDevice memory resource.
                    // No Apple/vendor compatible or panel timing is supplied.
                    displayTreeParent=IORegistryEntry::fromPath("/arm-io",gIODTPlane);
                    const char type[]="display-subsystem";OSData *data=OSData::withBytes(type,sizeof(type));
                    if(displayTreeParent && data && nub->setProperty("device_type",data)) {
                        nub->setName("gop-display",gIODTPlane);dtAttached=nub->attachToParent(displayTreeParent,gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);native_legacy_dt_attached=dtAttached;
                }
                if(phase==3) {
                    IOService *presenter=native_gop_presenter_create();bool presenterAttached=false;
                    if(presenter && presenter->init() && (presenterAttached=presenter->attach(nub)) && presenter->start(nub)) {
                        // Explicit own transport service only. The incomplete
                        // original framebuffer backend is never published.
                        activeGOPPresenter=presenter;activeGOPNub=nub;nub=nullptr;nubAttached=false;nubStarted=false;
                    } else {if(presenterAttached)presenter->detach(nub);OSSafeReleaseNULL(presenter);}
                } else {
                    SInt32 score=0;native_legacy_probe_match=(phase!=4 || dtAttached) && display->probe(nub,&score)==display;
                    if(native_legacy_probe_match)attached=display->attach(nub);
                    if(attached){native_legacy_stage=5;started=display->start(nub);native_legacy_start_result=started;}
                    if(started && phase==4) {
                        activeLegacyDisplay=display;activeGOPNub=nub;native_legacy_stage=10;
                        {
                            // What a client's IOServiceGetMatchingService("IOMobileFramebuffer") will find.
                            OSDictionary *m=IOService::serviceMatching("IOMobileFramebuffer");
                            IOService *found=m?IOService::waitForMatchingService(m,100000000ULL):nullptr;
                            IOLog("ios16: probe: class match IOMobileFramebuffer -> %p\n",(void *)found);
                            OSSafeReleaseNULL(found);OSSafeReleaseNULL(m);
                        }
                        {
                            unsigned gpu=0;PE_parse_boot_argn("sheng-fb-gpu",&gpu,sizeof gpu);
                            if(gpu==1) {
                                IOService *handoff=native_gop_presenter_create();
                                // Not a child of the display subsystem's node: the original display code enumerates that node's children (int-075/077:
                                // SpringBoard found no display and crashed with the presenter attached there, registered or not).
                                IOService *home=IOService::getResourceService();
                                bool handoffAttached=false;
                                if(handoff && home)native_gop_presenter_set_source(handoff,nub);
                                if(handoff && home && handoff->init() && (handoffAttached=handoff->attach(home)) && handoff->start(home))gpuHandoffPresenter=handoff;
                                else {if(handoffAttached)handoff->detach(home);OSSafeReleaseNULL(handoff);}
                            }
                        }
                        finishUnitScalePolicy(true);
                        OSSafeReleaseNULL(displayTreeParent);
                        native_legacy_display_checkpoint();return;
                    }
                }
            }
        }
        native_legacy_stage=6;finishUnitScalePolicy(false);
        if(started)display->stop(nub);if(attached)display->detach(nub);
        if(dtAttached)nub->detachFromParent(displayTreeParent,gIODTPlane);
        if(nubStarted)nub->stop(parent);if(nubAttached)nub->detach(parent);
        OSSafeReleaseNULL(ranges);OSSafeReleaseNULL(memory);OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
}
