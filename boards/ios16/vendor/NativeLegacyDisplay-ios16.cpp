#include "NativeLegacyRequest.h"
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reuse the unchanged original generic framebuffer implementation. Unknown
// backend leaves stop; this class is not yet a published system display.
#include "OriginalLegacyFramebufferABI.h"
#include "NativeGOPWire.h"
#include "NativeHalfCodes.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <pexpert/pexpert.h>
extern "C" __attribute__((noreturn)) void native_legacy_backend_guard(unsigned,void *,void *);
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" bool native_legacy_gop_mapping_observed(IOService *,IOMemoryMap *,uint32_t,uint32_t);
extern "C" void native_legacy_registration_observed(IOService *);
extern "C" void native_legacy_swap_stage(unsigned);
extern "C" void native_legacy_client_enter(task_t,uint32_t);
extern "C" void native_legacy_client_observed(IOReturn,IOUserClient *);
extern "C" void native_legacy_pm_observed(unsigned,IOReturn,unsigned long);
// iOS 16 board: read the surface's ivars directly instead of calling the reference
// kernel's accessor addresses (see the builder).  The offsets are the ones this
// board's prelinked IOSurface kext stores them at in IOSurface::initWithProperties:
// width +0x90, height +0x94, bytesPerRow +0x98, pixelFormat +0xa4, allocationSize
// +0xac, planeCount +0xb0.  The backing IOMemoryDescriptor is +0x38: the kext's own
// prepare path passes [this+0x38] to IOMemoryDescriptor::setContext and its exported
// getter at 0x4a4e71c is exactly "ldr x0,[x0,#0x38]; ret".  (+0x30 is the device
// cache: its +0x80 is an IORecursiveLock, so it is not the descriptor.)
static inline uint64_t nativeLegacySurfaceField(OSObject *object,unsigned offset,unsigned size) {
    uint64_t value=0;
    memcpy(&value,reinterpret_cast<const unsigned char *>(object)+offset,size);
    return value;
}
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *object) {
    const uint64_t pointer=nativeLegacySurfaceField(object,0x38,8);
    if(pointer<0xffff000000000000ULL || (pointer&7))return nullptr;
    return reinterpret_cast<IOMemoryDescriptor *>(pointer);
}
extern "C" uint64_t native_legacy_surface_width(OSObject *object) {return nativeLegacySurfaceField(object,0x90,4);}
extern "C" uint64_t native_legacy_surface_height(OSObject *object) {return nativeLegacySurfaceField(object,0x94,4);}
extern "C" uint64_t native_legacy_surface_stride(OSObject *object) {return nativeLegacySurfaceField(object,0x98,4);}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *object) {return nativeLegacySurfaceField(object,0xac,4);}
extern "C" uint32_t native_legacy_surface_format(OSObject *object) {return static_cast<uint32_t>(nativeLegacySurfaceField(object,0xa4,4));}
extern "C" uint32_t native_legacy_surface_planes(OSObject *object) {
    // +0xb0 is the count of entries in the surface's IOSurfacePlaneInfo array; a
    // surface without plane info is the ordinary single-plane (non-planar) buffer.
    const uint32_t count=static_cast<uint32_t>(nativeLegacySurfaceField(object,0xb0,4));
    return count<=1?0:count;
}
extern "C" void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy);
extern "C" void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other);
extern "C" void native_legacy_swap_validation_observed(bool,unsigned,const void *,const void *);
// The surface of a rejected swap, as the validator read it: width, height, format, planes, stride, allocation, descriptor length.
extern "C" void native_legacy_surface_rejected(uint64_t,uint64_t,uint32_t,uint32_t,uint64_t,uint64_t,uint64_t);
// Diagnostics for the transfer stage: how many kicks the family made, how far the last one got
// (1 gate, 2 request, 3 validated, 4 blank fill, 5 surface, 6 descriptor) and the surface it read.
extern "C" {extern volatile uint32_t native_legacy_kick_calls,native_legacy_kick_stage;}
extern "C" {extern volatile uint64_t native_legacy_kick_surface;}
extern "C" {extern volatile uint32_t native_legacy_kick_gate[6];}
// Round 52: the sixth probe array (native_boot_r52, defined by the kernel in bsd/kern/kern_exit.c).
// One writer, native_legacy_r52_note(kind,value), lives in LegacyDisplayProbe-ios16.cpp; this file
// only reports the client / display / vsync events it sees. Stores only, no decision changes.
extern "C" void native_legacy_r52_note(unsigned,uint32_t);
extern "C" {extern volatile int native_legacy_client_pid;}
// Event ring shared with LegacyDisplayProbe: tags 1/2 selector 5 enter/leave, 3/4 kick enter/leave,
// 5/6/7 a kick reached its request and validation, 8 finishTransfer, 9/10/11/12 retirement stages,
// 13/14 verifySwap, 15/16 the family translator call, 17 the frame tick.
extern "C" void native_legacy_ev(unsigned,unsigned);
// Round 48: observation of the client's selector protocol into a fifth array (native_boot_sel).
// Called once per externalMethod with the selector and the exact IOReturn the body produced. It
// records only; it changes no decision, return value or wait (body in LegacyDisplayProbe-ios16.cpp).
extern "C" void native_legacy_sel_record(unsigned,uint32_t);
// Round 50: selector 17 is the *write* half of the gamma pair (3084 bytes of structure **input**, no
// output), and the ring cannot show a size.  This stamps the last structureInputSize into native_boot_sel
// [74] next to the call count, so a 3084-byte table and an empty block can be told apart after the boot
// (body in LegacyDisplayProbe-ios16.cpp).  It records only.
extern "C" void native_legacy_gamma_note(unsigned);
// Round 42 (property layer): the four slots this file writes straight through — 15 the setProperty /
// read-back bitmap, 16 the number of keys published, 17 the last property a *consumer* read from this
// service, 18 DisplayAttributes' serialised length. One store each, defined in LegacyDisplayProbe.
extern "C" void native_legacy_props(unsigned,uint64_t);
// Round 43: the client's process name (p_comm, four 4-byte ASCII chunks into slots 19/20/29/30), the
// shape of the values we publish (slots 21..25,31) and the per-key consumer read counts (26/27/28).
// Defined in LegacyDisplayProbe; each call is a store (or a read-and-store) and nothing else.
extern "C" void native_legacy_client_name(unsigned,uint32_t);
extern "C" void native_legacy_pub_shape(unsigned,uint64_t);
extern "C" void native_legacy_key_read(unsigned);
extern "C" void native_legacy_surface_dumped(void *);
extern "C" {extern volatile uint64_t native_legacy_ev_display,native_legacy_ev_request,native_legacy_ev_head,native_legacy_ev_next,native_legacy_ev_tail;
extern volatile uint64_t native_legacy_ev_surface,native_legacy_ev_memory,native_legacy_ev_memory_len;
extern volatile uint64_t native_legacy_ev_surface_wh,native_legacy_ev_surface_fmt;
extern volatile uint64_t native_legacy_ev_surface_stride,native_legacy_ev_surface_alloc;}
// The queue-submit gate the family's workloop action tests: it only calls slot 336 when this+0x147c
// is zero and this+0x1474 is non-zero. [0..2] are captured when a swap is validated, [3..5] at start.
extern "C" {extern volatile uint32_t native_legacy_gate[6];}
extern "C" bool native_legacy_prepare_scanout(void);
extern "C" void native_legacy_transfer_observed(IOReturn,const void *,uint64_t);
extern "C" void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes);
extern "C" void native_legacy_retirement_observed(IOService *);
// GPU hand-off (boot-arg sheng-fb-gpu=1): the frame is offered to the privileged GPU client instead of being copied; the swap retires when the
// client reports the GPU copy done (native_legacy_gpu_complete). A refused offer or a failed copy uses the CPU copy below and is counted.
// format: NGP_BGRX8888, or for a half-float surface NGP_RGBA16F_LINEAR / NGP_RGBA16F_ENCODED (the client converts it on the GPU).
extern "C" bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
// The compositor's swapped surfaces, for a display that fetches them itself: [0] distinct surfaces seen, [1] swaps checked; for the first four, at
// [2 + 3 * k]: allocation bytes, physical segments, largest segment (KiB). The pages are wired for the count and released.
extern "C" {volatile uint32_t native_legacy_surfaces[14];}
// Direct scanout (sheng-dpu-scanout=2): the display's two pipes fetch the compositor's surface through the display bank's window
// (NativeUfs native_ufs_dpu_map). [0] flips, [1] surfaces mapped, [2] map failures, [3] latches that took over 50 ms, [4] longest latch (us),
// [5] latch total (us, for the mean), [6] surfaces let go, [7] swaps that fell back to the copy, [8] flips back to the boot memory.
extern "C" {volatile uint32_t native_legacy_direct[9];}
extern "C" uint32_t native_ufs_dpu_map(unsigned slot,const uint64_t *pages,unsigned count) __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_dpu_state __attribute__((weak_import));
static void noteSurface(OSObject *surface,IOMemoryDescriptor *memory)
{
    static OSObject *seen[4];
    native_legacy_surfaces[1]=native_legacy_surfaces[1]+1;
    for(OSObject *known:seen)if(known==surface)return;
    const unsigned k=native_legacy_surfaces[0];
    native_legacy_surfaces[0]=k+1;
    if(k>=4)return;
    seen[k]=surface;
    if(memory->prepare()!=kIOReturnSuccess)return;
    uint32_t segments=0;uint64_t largest=0;
    for(IOByteCount offset=0,length=0;offset<memory->getLength() && segments<100000;offset+=length,++segments) {
        if(!memory->getPhysicalSegment(offset,&length,kIOMemoryMapperNone) || !length)break;
        if(length>largest)largest=length;
    }
    memory->complete();
    native_legacy_surfaces[2+3*k]=uint32_t(memory->getLength());native_legacy_surfaces[3+3*k]=segments;native_legacy_surfaces[4+3*k]=uint32_t(largest>>10);
}
extern "C" void native_legacy_gpu_fallback_observed(int status);
// Swaps retired when the GPU client took the frame (before its copy finished), and copies that then failed after such a retirement.
extern "C" {volatile uint64_t native_legacy_early_retires,native_legacy_early_failures;}
// Whether the GPU client that just took a frame lets its swap retire at once (a platform hook; by default no). Retiring a swap
// releases the frame before it, not the one offered: the offered frame stays this class's until the client reports it
// (native_legacy_gpu_complete), and only then is the next frame offered. So a client may say yes when it has finished reading the
// previous frame before it takes the next one -- a consumer that copies each frame out by the time it reports it. The render
// server then draws the next frame while this one is still on its way, instead of waiting for its whole trip.
extern "C" __attribute__((weak)) bool native_legacy_gpu_retires_on_offer(void *display) {(void)display;return false;}
// Swaps the family gave up on after waiting 5 s for them (cancelSwapsAfterTimeout).
extern "C" {volatile uint64_t native_legacy_swap_timeouts;}
// Display refresh tick (native_legacy_refresh_hz(): boot-arg sheng-vsync=<Hz> by default, 0: off). The original family sends the compositor's vsync message (type 5)
// through native_legacy_vsync_notify, the unchanged original sender, but only a platform subclass calls it from the panel's vblank and
// that subclass is not part of this port: without it the render server never saw a vsync. The GOP scanout has no vblank interrupt, so a
// work-loop timer stands in for it while at least one client has vsync notifications enabled. Events: 0 armed, 1 sent, 2 idle (no client),
// 3 late (deadline passed, cadence restarted), 4 started, 5 refresh properties reported at that rate.
extern "C" void native_legacy_vsync_notify(void *display,uint64_t timestamp,uint64_t continuousTime,uint64_t interval);
// The panel's refresh rate in Hz for the tick and the refresh properties below (0: none, the render server's own 1/60 s). By default
// boot-arg sheng-vsync; a platform may answer otherwise (its display device's mode), letting the boot-arg still win.
extern "C" __attribute__((weak)) unsigned native_legacy_refresh_hz(void) {
    unsigned hz=0;PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));return hz;
}
// The unchanged original setDisplayRefreshProperties: publishes IOMFBDisplayRefresh from slot 301 (getRefreshAttributes below).
extern "C" bool native_legacy_set_refresh_properties(void *display);
extern "C" void native_legacy_vsync_observed(unsigned event,unsigned hz);
extern "C" uint64_t mach_continuous_time(void);
extern "C" void flush_dcache64(addr64_t addr,unsigned count,int phys);
// 32-bit BGRA, plain ('BGRA') or in Apple's lossless-compressed spelling ('&BGA', one plane): the GPU that renders the surface here writes plain rows
// either way (no compression is implemented), so the bytes are the same.
static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=1);
}
// 64-bit RGBA half float ('RGhA', one plane): iPadOS 27's render server picks it for this panel's framebuffer once a Metal device renders
// (every Metal frame was refused while only BGRA was taken). The copy converts it to the scanout's BGRA (convertHalfRows below).
static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}
static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes);}
// One byte per positive half bit pattern (32768); negative values and NaNs give 0, values of 1.0 and above 255.
static uint8_t *halfTable() {
    static uint8_t *table;
    if(table)return table;
    uint8_t *made=static_cast<uint8_t *>(IOMalloc(32768));
    if(!made)return nullptr;
    unsigned mode=1;PE_parse_boot_argn("sheng-fb-half",&mode,sizeof(mode));
    const uint16_t *thresholds=mode==2?native_half::kEncoded:native_half::kLinear;
    unsigned code=0;
    for(unsigned bits=0;bits<32768;++bits) {
        while(code<255 && bits>=thresholds[code])++code;
        made[bits]=(bits>=0x7c00)?(bits==0x7c00?255:0):uint8_t(code);
    }
    if(!__sync_bool_compare_and_swap(&table,(uint8_t *)nullptr,made))IOFree(made,32768);
    return table;
}
// Rows of RGBA half floats to the scanout's BGRA rows (alpha opaque). Returns false when the table cannot be made or a row runs past either end.
static bool convertHalfRows(volatile void *dst,uint64_t dstLength,uint64_t dstStride,const void *src,uint64_t srcLength,uint64_t srcStride,
                            uint32_t width,uint32_t height) {
    const uint8_t *table=halfTable();
    if(!table || dstStride<uint64_t(width)*4 || srcStride<uint64_t(width)*8 || !height ||
       dstStride*(height-1)+uint64_t(width)*4>dstLength || srcStride*(height-1)+uint64_t(width)*8>srcLength)return false;
    for(uint32_t y=0;y<height;++y) {
        const uint64_t *in=reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(src)+srcStride*y);
        volatile uint32_t *out=reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst)+dstStride*y);
        for(uint32_t x=0;x<width;++x) {
            const uint64_t p=in[x];
            const uint32_t r=uint32_t(p)&0xffff,g=uint32_t(p>>16)&0xffff,b=uint32_t(p>>32)&0xffff;
            const uint32_t rv=(r&0x8000)?0:table[r],gv=(g&0x8000)?0:table[g],bv=(b&0x8000)?0:table[b];
            out[x]=0xff000000u|(rv<<16)|(gv<<8)|bv;
        }
    }
    return true;
}
// A user client of our own.  The family's IOMobileFramebufferUserClient attaches fine but its teardown
// wedges the kernel before it ever reaches our display (no close/stop of ours is called), and it was
// written for the family's internal state, which a display built around the loader's framebuffer does
// not have.  This one only has to stay alive, answer the connections the render server makes, and hand
// out the scanout memory; every selector it is asked for is logged, which is also the only way to see
// which IOMobileFramebuffer calls the client side actually makes.
static uint64_t gScanoutPa=0,gScanoutBytes=0;   // the loader's GOP buffer, for client mappings
// The display's own geometry and refresh hooks, for the client below (the display class is defined later).
static uint32_t gDisplayWidth=0,gDisplayHeight=0;
static void (*gArmVsync)(void *)=nullptr;
static bool (*gVsyncWanted)(void *)=nullptr;
static void (*gAnnouncePower)(void *)=nullptr;
static uint32_t gSelectorCalls[64];
// Round 50: the gamma ramp the compositor last *set* (selector 17), so 17 and 27 cannot disagree.
// 3084 B = three 0x101-entry 32-bit tables; gGammaRampSet=0 means "never set" and 27 answers the panel's
// identity ramp instead.  A GOP panel has no LUT, so the only truthful "current table" is this one.
static uint32_t gGammaRamp[3*0x101];
static uint32_t gGammaRampSet;
// Round 51: the panel's dot pitch (selector 28), in dots/pixels per inch.  20F66's getDotPitch
// (provider slot 188, 0xfffffff004c1f128) returns a u32 read from the 4-byte "dot-pitch" OSData
// property (name at 0xfffffff003f6e8cd), and selector 29 (slot 189, 0xfffffff004c1f260) divides
// its two u32 geometry fields by that value as floats (ucvtf + fdiv), so the unit that makes 29
// a length is pixels per inch and its result is inches.  1024x1366 is the logical-point geometry
// of a 12.9" panel (native 2732x2048 = 264 ppi -> 132.3 points per inch); 132 is the integer
// pitch at the geometry selector 8 reports, and gives 29 a true 12.93" diagonal (7.76" x 10.35").
static const uint32_t kDotPitch=132;
// A hidden instance of the family's own user client, used as a *translator*: its externalMethod knows the
// selector table and the argument layouts (it is the code the render server was written against), and it
// acts on our provider, so its answers come from this display.  It is created through the family's own
// newUserClient (a qualified call, or our override would recurse into itself) and it is never stopped:
// its stop path is what freezes this kernel.
// It belongs to the *kernel* task, not to whoever opened the display: a client opened for a user task is
// terminated when that task exits, which runs the same clientStop that freezes this kernel (k144: the
// framebuffer opened by MobileGestaltHelper made one, and the guest died the moment pid 97 went away).
// One translator serves every client; it only stores per-selector state that this display owns anyway.
static IOUserClient *gTranslator=nullptr;
extern "C" { extern task_t kernel_task; }
class NativeLegacyClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeLegacyClient)
    task_t clientTask=nullptr;
    static bool inFamily;
public:
    // A selector forwarded to the translator, which must not lead back into this method.
    IOReturn familyMethod(uint32_t selector,IOExternalMethodArguments *args,IOReturn *status) {
        if(!gTranslator && !inFamily) {
            IOMobileFramebufferLegacy *display=reinterpret_cast<IOMobileFramebufferLegacy *>(getProvider());
            IOUserClient *created=nullptr;
            inFamily=true;
            IOReturn made=display?display->IOMobileFramebufferLegacy::newUserClient(kernel_task,nullptr,0,&created):kIOReturnNoDevice;
            if((made!=kIOReturnSuccess || !created) && display) {
                IOLog("ios16: cli: translator refused kernel_task (%#x), using the caller\n",(unsigned)made);
                made=display->IOMobileFramebufferLegacy::newUserClient(current_task(),nullptr,0,&created);
            }
            inFamily=false;
            IOLog("ios16: cli: family translator -> %#x client=%p\n",(unsigned)made,(void *)created);
            if(made==kIOReturnSuccess && created)gTranslator=created;else return kIOReturnNoDevice;
        }
        if(!gTranslator)return kIOReturnNoDevice;
        inFamily=true;
        native_legacy_ev(15,selector);
        IOReturn answer=gTranslator->externalMethod(selector,args,nullptr,nullptr,nullptr);
        native_legacy_ev(16,(unsigned)answer&0xffffu);
        inFamily=false;
        *status=answer;
        return answer;
    }
    bool initWithTask(task_t task,void *security,UInt32 type,OSDictionary *properties) override {
        if(!IOUserClient::initWithTask(task,security,type,properties))return false;
        clientTask=task;
        IOLog("ios16: cli: initWithTask type=%u\n",(unsigned)type);
        return true;
    }
    bool start(IOService *provider) override {
        if(!IOUserClient::start(provider))return false;
        IOLog("ios16: cli: start provider=%p\n",(void *)provider);
        return true;
    }
    void stop(IOService *provider) override {
        IOLog("ios16: cli: stop\n");
        native_legacy_r52_note(4u,0u);
        IOUserClient::stop(provider);
        IOLog("ios16: cli: stop done\n");
    }
    void free() override {IOLog("ios16: cli: free\n");native_legacy_r52_note(5u,0u);IOUserClient::free();}
    IOReturn clientClose() override {
        IOLog("ios16: cli: clientClose\n");
        IOReturn status=IOUserClient::clientClose();
        native_legacy_r52_note(3u,(uint32_t)status);
        IOLog("ios16: cli: clientClose -> %#x\n",(unsigned)status);
        return status;
    }
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
        IOLog("ios16: cli: memory type=%u (%llu bytes at %#llx)\n",(unsigned)type,
              (unsigned long long)gScanoutBytes,(unsigned long long)gScanoutPa);
        if(!memory || !gScanoutBytes)return kIOReturnUnsupported;
        IOMemoryDescriptor *descriptor=IOMemoryDescriptor::withPhysicalAddress(gScanoutPa,gScanoutBytes,kIODirectionOutIn);
        if(!descriptor)return kIOReturnNoMemory;
        if(options)*options=0;
        *memory=descriptor;
        return kIOReturnSuccess;
    }
    // 20F66 (r41): this image's client API is exactly 59 selectors, 0..58.  Until this round every
    // selector this backend did not list was answered with kIOReturnSuccess and *untouched* outputs, so
    // the client read an uninitialised structure, concluded it could not configure a display mode and
    // never submitted a frame (probe[1]=5 opens, probe[3]=0 submits).  Now every selector of 0..58 that
    // is not ours is answered by the family's own implementation through the translator (the code the
    // render server was written against); only 8 stays ours (geometry) and 3/4/5/6 keep their forwarding.
    // Nothing above 58 is ever forwarded: 145/146 do not exist in this image and used to freeze the boot,
    // and the fallthrough now returns an error instead of a success with empty outputs.
    // Round 48: externalMethodObserved is the unchanged r41 body (it still decides every selector).
    // Round 48 only wraps it: the virtual externalMethod records (selector, IOReturn) into
    // native_boot_sel, then returns the very same IOReturn.  Not one branch of the decision moves.
    IOReturn externalMethodObserved(uint32_t selector,IOExternalMethodArguments *args,IOExternalMethodDispatch *dispatch,
                            OSObject *target,void *ref) {
        IOReturn familyStatus=kIOReturnNoDevice;
        IOReturn forwarded=kIOReturnUnsupported;
        // Round 41 probe[11..14]: the client's own selector sequence, stamped once per call before any
        // decision (tag 30, handled in LegacyDisplayProbe-ios16.cpp's native_legacy_ev).
        native_legacy_ev(30,selector);
        const bool swapSelector=selector==3 || selector==4 || selector==5 || selector==6;
        if(swapSelector){native_legacy_ev(1,selector);forwarded=familyMethod(selector,args,&familyStatus);native_legacy_ev(2,(unsigned)forwarded&0xffffu);}
        // The render server polls the wait selector at the panel rate, so logging every call would push the
        // whole boot out of the kernel's message ring: log the first few of each, then one in five hundred.
        const uint32_t nth=selector<64?(++gSelectorCalls[selector]):0;
        if(nth<=4 || (nth%500)==0) {
            IOLog("ios16: cli: method %u #%u scalars=%u/%u struct=%u/%u family=%#x\n",(unsigned)selector,nth,
                  args?(unsigned)args->scalarInputCount:0,args?(unsigned)args->scalarOutputCount:0,
                  args?(unsigned)args->structureInputSize:0,args?(unsigned)args->structureOutputSize:0,
                  (unsigned)familyStatus);
            if(args) {
                // What the caller actually asked: the scalar words, then the head of any structure input.
                for(uint32_t i=0;i<args->scalarInputCount && i<6;i++)
                    IOLog("ios16: cli:   in[%u]=%#llx\n",(unsigned)i,(unsigned long long)args->scalarInput[i]);
                if(args->structureInput && args->structureInputSize>=4) {
                    const uint32_t *w=(const uint32_t *)args->structureInput;
                    uint32_t n=args->structureInputSize/4;if(n>8)n=8;
                    IOLog("ios16: cli:   struct=%#x %#x %#x %#x %#x %#x %#x %#x\n",n>0?w[0]:0,n>1?w[1]:0,
                          n>2?w[2]:0,n>3?w[3]:0,n>4?w[4]:0,n>5?w[5]:0,n>6?w[6]:0,n>7?w[7]:0);
                }
                if(swapSelector) {
                    if(args->scalarOutput)for(uint32_t i=0;i<args->scalarOutputCount && i<6;i++)
                        IOLog("ios16: cli:   out[%u]=%#llx\n",(unsigned)i,(unsigned long long)args->scalarOutput[i]);
                    if(args->structureOutput && args->structureOutputSize>=4) {
                        const uint32_t *w=(const uint32_t *)args->structureOutput;
                        uint32_t n=args->structureOutputSize/4;if(n>8)n=8;
                        IOLog("ios16: cli:   outStruct=%#x %#x %#x %#x %#x %#x %#x %#x\n",n>0?w[0]:0,n>1?w[1]:0,
                              n>2?w[2]:0,n>3?w[3]:0,n>4?w[4]:0,n>5?w[5]:0,n>6?w[6]:0,n>7?w[7]:0);
                    }
                }
            }
        }
        // A wait for a swap this display is not tracking answers Busy forever (there never is a request in
        // the family client's queue, because the frames are submitted to the display and copied by its
        // kickSwapQueue).  The render server treats Busy as "the display is not there yet" and never presents,
        // so a wait the backend does not know about is reported as completed: the copy is synchronous.
        if(selector==6 && forwarded==kIOReturnBusy)return kIOReturnSuccess;
        if(swapSelector)return forwarded;
        // Everything else in 0..58 that is not ours: the family answers, from its own dispatch
        // table.  r49 read that table whole to place the selectors above 58 (built kernel
        // 0xfffffff005dec4d8, 24 B/entry; the stride is the lookup at 0xfffffff004c013b4:
        // "mov x10,#0x18; mul; add").  Entries 0..58 exist, then 66..69 and 72..86 -- the zero
        // at 59..65/70/71 is a hole, not the end (r40 stopped at the first zero and called 59 the
        // length).  74 is answered below from its own entry (scalIn=1 scalOut=1 structOut=64)
        // because its provider method is this class's slot 212; 78/79/84 are in the switch too.
        // Its answer is used as is (success or error); a failure falls through to the answers
        // below and the selector keeps the family's error code instead of a fabricated success.
        // 8, 28 and 29 are answered by this file: 8 is our geometry, 28 our dot pitch, and 29 must
        // divide that same geometry (the family's slot 189 reads +0x1458/+0x145c, which this
        // backend never populates -- selector 8 was already kept out of the family for that reason).
        IOReturn fallback=kIOReturnUnsupported;
        if(selector<=58 && selector!=8 && selector!=28 && selector!=29) {
            const IOReturn answer=familyMethod(selector,args,&familyStatus);
            if(answer==kIOReturnSuccess)return answer;
            fallback=answer;
        }
        switch(selector) {
        case 8:     // getDisplaySize: this backend's own geometry, always.
            if(args && args->scalarOutput && args->scalarOutputCount>=2) {
                args->scalarOutput[0]=gDisplayWidth;args->scalarOutput[1]=gDisplayHeight;
            }
            return kIOReturnSuccess;
        case 9: {   // setVSyncNotifications: recorded here, the tick is armed if one is running.
            // 20F66 answers 9 with the unsupported stub, so this body only runs when the family refused
            // it: the local tick is still armed, and the caller gets the family's verdict, not a success.
            void *display=getProvider();
            IOLog("ios16: cli: vsync notify (wanted=%d)\n",gVsyncWanted?gVsyncWanted(display):-1);
            if(gArmVsync)gArmVsync(display);
            return fallback;
        }
        case 12: {  // requestPowerChange: the state has to be announced, or nothing ever presents.
            void *display=getProvider();
            IOLog("ios16: cli: power change %#llx\n",(unsigned long long)(args && args->scalarInputCount ? args->scalarInput[0] : 0));
            if(gAnnouncePower)gAnnouncePower(display);
            return kIOReturnSuccess;
        }
        case 18:    // isMainDisplay
            if(args && args->scalarOutput && args->scalarOutputCount>=1)args->scalarOutput[0]=1;
            return kIOReturnSuccess;
        case 7:     // getId
            if(args && args->scalarOutput && args->scalarOutputCount>=1)args->scalarOutput[0]=1;
            return kIOReturnSuccess;
        // The 20F66 client's bring-up sequence also uses the setters/queries below (all measured
        // on the r48 guest).  Their arguments are plain words or one fixed block; this backend has
        // no panel/gamma/device hardware behind them, so accepting a setter and returning the
        // neutral value a GOP panel really has is the honest answer.  The family's own base
        // bodies are unresolved hooks (they return kIOReturnUnsupported unread), which is why the
        // compositor never got past this block:
        case 15:    // setDebugFlags: 2 words in, previous flags out (the client's handler passes a
                    // zero-initialised scalar-output slot for it).  No debug mode: previous = 0.
            if(args && args->scalarOutput && args->scalarOutputCount>=1)args->scalarOutput[0]=0;
            return kIOReturnSuccess;
        case 17: {  // setGammaTable -- the write half of 27, and the call the r49 guest stopped on.
                    // 20F66 table entry 17 @0xfffffff005dec670 is fn=0xfffffff004c025f0 with
                    // scalIn=0 structIn=3084 scalOut=0 structOut=0, so it checks exactly one thing:
                    // its handler does "ldr w8,[args,#0x38]; subs x8,x8,#0xc0c; cset w8,eq"
                    // (0xfffffff004c0260c-14) and answers kIOReturnBadArgument (0xe00002c2) when
                    // args->structureInputSize != 3084, else passes args->structureInput
                    // (args+0x30) to provider slot 200 (+0x640, base body 0xfffffff004c1cda0 =
                    // "mov w0,#0x2c7; movk w0,#0xe000,lsl #16; ret").  So the r49 ring's rc=0x2c7
                    // *is* the proof that the caller sent the full 3084 bytes: a short block would
                    // have read 0xe00002c2.  3084 = 3*0x101*4, the same three ramps 27 returns.
                    // There is no output to fill; the honest answer is to accept the table, keep it
                    // as this panel's current ramp, and let 27 report it back verbatim.
            native_legacy_gamma_note(args?(unsigned)args->structureInputSize:0u);
            if(!args || !args->structureInput || args->structureInputSize<4u)
                return kIOReturnBadArgument;
            const uint32_t bytes=(uint32_t)(args->structureInputSize<3084u?args->structureInputSize:(IOByteCount)3084u);
            if(!gGammaRampSet) {
                // First set: start from the identity ramp so a partial block still describes a full
                // table rather than zeros (0 is a black ramp, not "unset").
                for(unsigned k=0;k<0x101;++k) {
                    const uint32_t v=(uint32_t)((k*1023u)/0x100u);
                    gGammaRamp[k]=v|(v<<10);
                }
                memcpy(gGammaRamp+0x101,gGammaRamp,0x101*sizeof(uint32_t));
                memcpy(gGammaRamp+0x202,gGammaRamp,0x101*sizeof(uint32_t));
                gGammaRampSet=1;
            }
            memcpy(gGammaRamp,args->structureInput,bytes);
            return kIOReturnSuccess;
        }
        case 22:    // setDisplayDevice: one word.  The GOP scanout is the only device; accept it.
            return kIOReturnSuccess;
        case 27: {  // getGammaTable: exactly three 0x101-entry 32-bit ramps = 3084 B (the 21H461
                    // reference names 27 getGammaTable and 3084 = 3*0x101*4).  A GOP panel has no
                    // gamma LUT, so the truthful table is the identity: each word carries two
                    // 10-bit fields (v | v<<10) and the three ramps are the same.
            if(!args || !args->structureOutput || args->structureOutputSize<3084)
                return kIOReturnBadArgument;
            if(gGammaRampSet) {
                // Round 50: 17 already handed us a table, so this is the current one -- the same
                // 3084 bytes the compositor wrote, not a second opinion about it.
                memcpy(args->structureOutput,gGammaRamp,sizeof(gGammaRamp));
                return kIOReturnSuccess;
            }
            uint32_t *table=static_cast<uint32_t *>(args->structureOutput);
            for(unsigned k=0;k<0x101;++k) {
                const uint32_t v=(uint32_t)((k*1023u)/0x100u);
                table[k]=v|(v<<10);
            }
            memcpy(table+0x101,table,0x101*sizeof(uint32_t));
            memcpy(table+0x202,table,0x101*sizeof(uint32_t));
            return kIOReturnSuccess;
        }
        case 28:    // getDotPitch: one u32 scalar output.  20F66 handler 0xfffffff004c02a40 calls
                    // slot 188 (base body 0xfffffff004c1f128), which reads the 4-byte "dot-pitch"
                    // OSData property (0xfffffff003f6e8cd) and stores its first u32; the unit is
                    // dots per inch (see kDotPitch), not a distance per dot.
            if(!args || !args->scalarOutput || args->scalarOutputCount<1)
                return kIOReturnBadArgument;
            args->scalarOutput[0]=kDotPitch;
            return kIOReturnSuccess;
        case 29: {  // dot-pitch-normalised display size: an 8-byte structure output, two IEEE-754
                    // binary32 floats.  Slot 189 (0xfffffff004c1f260) first calls 188 with a stack
                    // u32, then: ucvtf/fdiv of [this+0x145c] by it -> out[0] (0x4c1f2c8-0x4c1f2e0),
                    // and of [this+0x1458] by it -> out[1] (0x4c1f2e4-0x4c1f2fc).  Selector 8's
                    // provider (0x4c267dc/0x4c26804) maps +0x1458 to its first output (width) and
                    // +0x145c to its second (height), so the pair here is height/pitch then
                    // width/pitch -- the same reversed order slot 189 produces -- in inches.
            if(!args || !args->structureOutput || args->structureOutputSize<8)
                return kIOReturnBadArgument;
            const float pitch=(float)kDotPitch;
            float *out=static_cast<float *>(args->structureOutput);
            out[0]=(float)gDisplayHeight/pitch;
            out[1]=(float)gDisplayWidth/pitch;
            return kIOReturnSuccess;
        }
        case 33:    // setVideoPowerSaving: the loader owns the panel's power; nothing to change.
            return kIOReturnSuccess;
        case 50:    // setBrightnessCorrection: no brightness hardware in this backend.
            return kIOReturnSuccess;
        case 74: {  // supportedFrameInfo (20F66 table entry 74: scalIn=1, scalOut=1,
                    // structOut=64; handler 0xfffffff004c02c04).  The client asks which optional
                    // frame-info trace keys this display supports: the index arrives as
                    // scalarInput[0], the count goes to scalarOutput[0] and the key block to the
                    // 64-byte structure output.  A GOP panel has no such keys, so the answer is
                    // success with an empty set -- and the key block is cleared, not left as the
                    // caller's uninitialised bytes.
            if(args && args->scalarOutput && args->scalarOutputCount>=1)args->scalarOutput[0]=0;
            if(args && args->structureOutput && args->structureOutputSize)
                bzero(args->structureOutput,args->structureOutputSize<64?args->structureOutputSize:64);
            return kIOReturnSuccess;
        }
        case 78:    // 20F66 table entry 78 reaches provider slot 222, and 0xfffffff004c26698 is a
                    // body that only answers kIOReturnUnsupported ("mov w0,#0x2c7; movk
                    // w0,#0xe000,lsl #16; ret").  Apple's client tolerates that on the real 20F66
                    // panel, so this stays Unsupported: answering it success would be a fiction.
            return kIOReturnUnsupported;
        case 79:    // changeFrameInfo: the client's handler passes the caller's structure output
                    // straight through (handler 0xfffffff004c01edc reads args+0x58 into x6).  This
                    // backend carries no frame-info state, so the changed block is empty: zero the
                    // caller's buffer and accept -- the same answer the 21H461 port gave 79.
            if(args && args->structureOutput && args->structureOutputSize)
                bzero(args->structureOutput,args->structureOutputSize);
            return kIOReturnSuccess;
        case 84:    // 20F66 table entry 84 is a 4-byte structure input and no output (its handler
                    // 0xfffffff004c029c8 forwards args->structureInput to provider slot 203, whose
                    // base body is the same Unsupported stub).  It is the frame-info block's
                    // setter; with 74 reporting an empty key set there is nothing to change, but
                    // the client treats the setter's failure as "this display cannot be
                    // configured".  Accept it as a no-op, like 79.
            return kIOReturnSuccess;
        }
        // No case 79 mode-id table: 20F66's 79 is changeFrameInfo above, not the 21H461
        // "GetBlock(0x40)" read (the dead path r40 documented).  Selector 8 aside, an
        // unanswered selector is an error instead of a success with untouched outputs.
        return fallback;
    }
    // Round 48: the virtual the family calls.  It runs the unchanged body and then records the
    // selector and its exact return code once per call into native_boot_sel (LegacyDisplayProbe).
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *args,IOExternalMethodDispatch *dispatch,
                            OSObject *target,void *ref) override {
        IOReturn rc=externalMethodObserved(selector,args,dispatch,target,ref);
        native_legacy_sel_record(selector,(uint32_t)rc);
        return rc;
    }
};
OSDefineMetaClassAndStructors(NativeLegacyClient,IOUserClient)
bool NativeLegacyClient::inFamily=false;
// Set once the display service is up in the PM tree. An injected finger set has to be announced as a user
// activity: the lock screen's idle timer is driven by the power tree, so without this the guest believes
// nobody has touched it since boot and blanks the panel again as soon as it is woken.
static void *gActivityService = nullptr;
volatile uint32_t native_user_activity_calls;

class NativeLegacyDisplay : public IOMobileFramebufferLegacy {
    OSDeclareDefaultStructors(NativeLegacyDisplay)
    IOMemoryMap *bootMapping=nullptr;
    uint32_t scanBudget=32;
    void *shadow=nullptr;uint64_t shadowBytes=0;bool shadowValid=false;
    bool primary=false;
    bool logicalPM=false;
    bool transferred=false;
    // Round 42 (property layer): whether IOMFBNumLayers went in, and a re-entrancy flag so the
    // read-back half of the round-42 probe bitmap does not stamp slot 17 as a *consumer* read.
    bool layersPublished=false;
    bool publishingProps=false;
    // Every request the validator accepted and the family has not retired yet. A client may submit swap N+1 while swap N is still on the GPU
    // (int-131: swap 3 was validated during swap 2's GPU copy and one remembered pointer lost swap 2, which then never retired and left
    // every wait on it busy), so more than one can be pending.
    const OriginalLegacySwapRequest *validated[8]={};
    bool isValidated(const OriginalLegacySwapRequest *request) const {
        if(!request)return false;
        for(auto entry: validated)if(entry==request)return true;
        return false;
    }
    void removeValidated(const OriginalLegacySwapRequest *request) {for(auto &entry: validated)if(entry==request)entry=nullptr;}
    void addValidated(const OriginalLegacySwapRequest *request) {
        if(isValidated(request))return;
        for(auto &entry: validated)if(!entry){entry=request;return;}
        validated[0]=request;
    }
    const OriginalLegacySwapRequest *gpuRequest=nullptr;
    uint64_t gpuLength=0;
    bool gpuBypass=false;
    // Diagnostic early retirement only (sheng-early-retire=1); normal swaps retire after the GPU copy.
    bool gpuRetired=false;
    // How a half-float surface is encoded (boot-arg sheng-fb-half=2: values already sRGB-encoded), as the GPU client converts it.
    static uint32_t halfOfferFormat() {
        unsigned mode=1;PE_parse_boot_argn("sheng-fb-half",&mode,sizeof(mode));
        return mode==2?NGP_RGBA16F_ENCODED:NGP_RGBA16F_LINEAR;
    }
    // The refresh tick runs on the family's work loop, the loop of the command gate that registers and removes the vsync clients, so the
    // client list is stable while the sender walks it (20F66: the list is the TAILQ at +0x1578/+0x1580, see vsyncWanted below).
    IOTimerEventSource *vsyncTimer=nullptr;
    uint64_t vsyncInterval=0,vsyncNext=0;
    unsigned vsyncHz=0;
    bool vsyncArmed=false;
    // Direct scanout state, used on the work loop only. DPU 9.2 inside the MDP block (0xae01000): VIG 0 and 1 at 0x4000 and 0x6000 (source
    // address 0 at +0x14, stride 0 at +0x24; VIG 1 takes the right half through its own source x), CTL 0 at 0x15000 (flush at +0x18, VIG 0
    // and 1 are bits 0 and 1). i562: a flush of the two pipes latched within 5.4 ms with no start (the panel refreshes by itself).
    struct DirectSlot {OSObject *surface;IOMemoryDescriptor *memory;uint32_t iova;uint64_t used;};
    static constexpr unsigned kDirectSlots=4;
    DirectSlot directSlots[kDirectSlots]={};
    IOMemoryMap *mdpMap=nullptr;
    volatile uint32_t *mdp=nullptr;
    uint64_t *directPages=nullptr;
    IOTimerEventSource *latchTimer=nullptr;
    const OriginalLegacySwapRequest *latchRequest=nullptr;
    uint64_t latchStart=0,directClock=0;
    int shownSlot=-1,pendingSlot=-1;
    bool directOn=false,directBoot=true;
    static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;
    void startDirect() {
        unsigned mode=0;PE_parse_boot_argn("sheng-dpu-scanout",&mode,sizeof(mode));
        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state || !(native_ufs_dpu_state>>31) || !primary)return;
        IODeviceMemory *memory=IODeviceMemory::withRange(0xae01000,0x8f000);
        mdpMap=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        if(memory)memory->release();
        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));
        IOWorkLoop *loop=getWorkLoop();
        latchTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::latchFired):nullptr;
        if(!mdpMap || !directPages || !latchTimer || loop->addEventSource(latchTimer)!=kIOReturnSuccess) {
            OSSafeReleaseNULL(mdpMap);OSSafeReleaseNULL(latchTimer);
            if(directPages){IOFreeData(directPages,8192*sizeof(uint64_t));directPages=nullptr;}
            return;
        }
        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());
        directOn=true;
    }
    void flip(uint32_t iova,uint32_t stride) {
        for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}
        __asm__ volatile("dsb sy" ::: "memory");
        mdp[kCtlFlush/4]=0x3;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    // The slot that holds this surface, mapping it into a free one (never the one on screen or the one waiting to latch) the first time.
    int directSlot(OSObject *surface,IOMemoryDescriptor *memory) {
        ++directClock;
        int pick=-1;
        for(unsigned k=0;k<kDirectSlots;++k)if(directSlots[k].surface==surface && directSlots[k].memory==memory){directSlots[k].used=directClock;return int(k);}
        for(unsigned k=0;k<kDirectSlots;++k) {
            if(int(k)==shownSlot || int(k)==pendingSlot)continue;
            if(pick<0 || !directSlots[k].surface || (directSlots[pick].surface && directSlots[k].used<directSlots[pick].used))pick=int(k);
        }
        if(pick<0)return -1;
        DirectSlot &slot=directSlots[pick];
        if(slot.surface) {
            slot.memory->complete();OSSafeReleaseNULL(slot.memory);OSSafeReleaseNULL(slot.surface);
            native_legacy_direct[6]=native_legacy_direct[6]+1;
        }
        if(memory->getLength()>8192ull*4096 || memory->prepare()!=kIOReturnSuccess){native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}
        unsigned count=0;bool ok=true;
        for(IOByteCount offset=0;offset<memory->getLength() && ok;) {
            IOByteCount length=0;
            const addr64_t pa=memory->getPhysicalSegment(offset,&length,kIOMemoryMapperNone);
            if(!pa || (pa&0xfff) || !length){ok=false;break;}
            for(IOByteCount at=0;at<length && offset+at<memory->getLength();at+=4096)directPages[count++]=pa+at;
            offset+=length;
        }
        const uint32_t iova=ok?native_ufs_dpu_map(unsigned(pick),directPages,count):0;
        if(!iova){memory->complete();native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}
        surface->retain();memory->retain();
        slot={surface,memory,iova,directClock};
        native_legacy_direct[1]=native_legacy_direct[1]+1;
        return pick;
    }
    static void latchFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->latchTick();}
    void latchTick() {
        if(!latchRequest)return;
        uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-latchStart,&ns);
        if((mdp[kCtlFlush/4]&0x3) && ns<50000000ull){latchTimer->setTimeoutUS(500);return;}
        if(ns>=50000000ull)native_legacy_direct[3]=native_legacy_direct[3]+1;
        const uint32_t us=uint32_t(ns/1000);
        if(us>native_legacy_direct[4])native_legacy_direct[4]=us;
        native_legacy_direct[5]=native_legacy_direct[5]+us;
        shownSlot=pendingSlot;pendingSlot=-1;
        const OriginalLegacySwapRequest *request=latchRequest;latchRequest=nullptr;
        finishTransfer(request,true);
    }
    // Back to the boot loader's memory (the blank frame and the copy are drawn there).
    void directToBoot() {
        if(!directOn || directBoot)return;
        flip(kBootIova,kBootStride);directBoot=true;shownSlot=-1;
        native_legacy_direct[8]=native_legacy_direct[8]+1;
    }
    // 20F66: the 21H461 client-queue offset (5592/0x15D8) does not exist in this class -- an exhaustive immediate
    // scan of the 20F66 image finds no access to +0x15D8 (the real client list is a TAILQ at +0x1578/+0x1580 with a
    // 32-bit counter at +0x1588).  Reading it would only ever yield zero, so ask our own tick instead: notify
    // whenever the timer this driver armed is running.
    bool vsyncWanted() const {return vsyncArmed;}
    // Selector 72's registration of a vsync client ends in kickSwapQueue (slot 290), which arms the tick; the tick stops by itself once
    // the last client is removed.
    void armVsync(unsigned reason=0) {
        // No vsync client is required: the tick is also what moves the swap queue (see vsyncTick).
        if(!vsyncTimer || vsyncArmed)return;
        vsyncArmed=true;vsyncNext=mach_absolute_time()+vsyncInterval;
        vsyncTimer->wakeAtTime(vsyncNext);native_legacy_vsync_observed(0,vsyncHz);
        // Round 52: count the arm and remember which caller did it (0 startVsync, 1 kickSwapQueue, 2 selector 9).
        if(reason<3u)native_legacy_r52_note(10u+reason,0u);
    }
    static void vsyncFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->vsyncTick();}
    void vsyncTick() {
        native_legacy_ev(17,0);
        native_legacy_r52_note(9u,0u);   // Round 52: tick counter snapshot (also refreshes every snapshot slot)
        vsyncArmed=false;
        if(!vsyncTimer)return;
        const bool wanted=vsyncWanted();
        const uint64_t now=mach_absolute_time();
        if(wanted) {
            native_legacy_r52_note(14u,0u);   // Round 52: a tick actually saw vsyncWanted()==true
            native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval);
            native_legacy_vsync_observed(1,vsyncHz);
        } else {
            native_legacy_vsync_observed(2,vsyncHz);
        }
        // On a real panel the vblank handler both reports the deadline and moves the swap queue on;
        // slot 290 is never called from the family text itself (verified in __PLK_TEXT_EXEC) and the
        // family's own start-swap hook (slot 284) is an empty stub, so this tick is the only thing
        // that can hand the compositor a frame. It has to keep running like a vblank: the family only
        // calls slot 284 when the display attributes change, which a steady composition never does.
        vsyncNext+=vsyncInterval;
        if(vsyncNext<=now){vsyncNext=now+vsyncInterval;native_legacy_vsync_observed(3,vsyncHz);}
        vsyncArmed=true;vsyncTimer->wakeAtTime(vsyncNext);
        kickSwapQueue();
    }
    void startVsync() {
        unsigned hz=native_legacy_refresh_hz();
        // The tick is also what moves the swap queue on this board (see vsyncTick), so it has to run
        // even when the boot argument asks for no compositor notifications (sheng-vsync=0).
        if(!hz)hz=60;
        if(hz>240 || !primary || !bootMapping || vsyncTimer)return;
        IOWorkLoop *loop=getWorkLoop();
        if(!loop)return;
        IOTimerEventSource *timer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::vsyncFired);
        if(!timer)return;
        if(loop->addEventSource(timer)!=kIOReturnSuccess){timer->release();return;}
        nanoseconds_to_absolutetime(1000000000ull/hz,&vsyncInterval);
        vsyncHz=hz;vsyncTimer=timer;native_legacy_vsync_observed(4,hz);
        // A client may already have registered: arm under the gate, like the registration does.
        loop->runAction([](OSObject *owner,void *,void *,void *,void *)->IOReturn {
            static_cast<NativeLegacyDisplay *>(owner)->armVsync();return kIOReturnSuccess;
        },this);
    }
    void stopVsync() {
        if(!vsyncTimer)return;
        IOLog("ios16: drv: stopVsync\n");
        vsyncTimer->cancelTimeout();
        // Removing an event source from inside the work loop that is running this call deadlocks on the
        // loop's gate, which is what a client teardown looks like from the loop thread.
        if(IOWorkLoop *loop=getWorkLoop()){if(loop->inGate())IOLog("ios16: drv: stopVsync in gate\n");else loop->removeEventSource(vsyncTimer);}
        OSSafeReleaseNULL(vsyncTimer);vsyncArmed=false;
    }
public:
    // For the client: a registration it forwarded to the translator only queues the client; the tick has
    // to be armed separately, and this is the gate-safe way to ask.
    static void armVsyncThunk(void *display) {static_cast<NativeLegacyDisplay *>(display)->armVsync(2u);}
    static bool vsyncWantedThunk(void *display) {return static_cast<NativeLegacyDisplay *>(display)->vsyncWanted();}
    // requestPowerChange was answered with a bare success before; the state has to be announced by the
    // display, or the render server keeps waiting for a panel that never reports itself as lit.
    static void announcePowerThunk(void *display) {static_cast<NativeLegacyDisplay *>(display)->announcePoweredByFirmware();}
    // Called by the GPU client's completion (any thread): the swap is finished on the framebuffer's work loop.
    void gpuComplete(int status) {
        struct Args {NativeLegacyDisplay *display;int status;} args={this,status};
        IOWorkLoop *loop=getWorkLoop();
        auto action=[](OSObject *,void *a0,void *,void *,void *)->IOReturn {
            Args *a=static_cast<Args *>(a0);a->display->finishGpuSwap(a->status);return kIOReturnSuccess;
        };
        if(loop)loop->runAction(action,this,&args);else finishGpuSwap(status);
    }
    void free() override {IOLog("ios16: drv: free\n");native_legacy_r52_note(7u,0u);stopVsync();gActivityService=nullptr;if(logicalPM){PMstop();logicalPM=false;}primary=false;OSSafeReleaseNULL(bootMapping);IOMobileFramebufferLegacy::free();}
    void stop(IOService *provider) override {
        IOLog("ios16: drv: stop enter provider=%p\n",(void *)provider);
        native_legacy_r52_note(6u,0u);
        stopVsync();
        transferred=false;for(auto &entry: validated)entry=nullptr;gpuRequest=nullptr;gpuRetired=false;
        directToBoot();latchRequest=nullptr;pendingSlot=-1;
        if(latchTimer){latchTimer->cancelTimeout();if(IOWorkLoop *loop=getWorkLoop())loop->removeEventSource(latchTimer);OSSafeReleaseNULL(latchTimer);}
        directOn=false;
        gActivityService=nullptr;if(logicalPM){PMstop();logicalPM=false;}
        primary=false;
        IOLog("ios16: drv: stop family\n");
        IOMobileFramebufferLegacy::stop(provider);
        IOLog("ios16: drv: stop done\n");
        OSSafeReleaseNULL(bootMapping);
    }
    // The panel is already lit by the firmware's GOP framebuffer, which is the one thing the original code's power-state word (the "powered" word
    // of the state pair) is meant to say; the platform subclass that normally writes it is not part of this
    // port, so without it the user client's wait (selector 6) answers kIOReturnBusy forever and the compositor never presents. This is the
    // original state setter (the virtual the original code calls with this same request shape) with only the powered word named.
    void announcePoweredByFirmware() {
        OriginalLegacyStateRequest request={1,0,0,1,1,{}};
        applyStateRequest(&request,false);
    }
    // CoreAnimation reads the panel's modes from the IORegistry properties TimingElements
    // and ColorElements.  Without them FBSDisplayMode has no caMode and SpringBoard traps in
    // FrontBoardServices with "FBSDisplayMode cannot be configured as requested : %@".
    // Publish one real mode: the GOP panel size at its refresh rate, 8-bit RGB, ID 1.
    //
    // Round 42 (property layer, build/round42/R42-PROPS.md §1): the 20F66 importer is
    // __ZN10IOAVFamily... at 0xfffffff005b94568 in com.apple.iokit.IOAVFamily.  It reads, in this
    // order, getProperty("ColorElements"), getProperty("TimingElements") and
    // getProperty("DisplayAttributes"); the first two are safeMetaCast to OSArray (the same class
    // slot 0xfffffff006dd2ff8 that AudioElements is cast to) and must answer getCount()!=0, the third
    // is safeMetaCast to OSDictionary (the slot ProductAttributes uses, 0xfffffff006dd2e28).  A
    // missing key, a wrong type or an empty array returns 0 from the whole importer (0x5b9468c:
    // "mov w0,#0"), there is no partial success.  We used to publish only the first two, so the
    // importer could never succeed.  Element dictionaries additionally carry the two keys Apple's
    // own producer emits (0x5bba360 timing: ElementType 0 + 80-byte ElementData; 0x5bb8000
    // colour: ElementType 1 + 32-byte ElementData) -- a dict without ElementType is rejected by
    // the one type-aware parser in that kext (0x5ba19f4 "cbz x0" -> 0, 0x5ba1a04 "cmp w0,#2").
    void publishDisplayModes() {
        auto num=[](uint64_t value,unsigned bits=32)->OSNumber * {return OSNumber::withNumber(value,bits);};
        OSDictionary *color=OSDictionary::withCapacity(8);
        OSDictionary *horizontal=OSDictionary::withCapacity(4);
        OSDictionary *vertical=OSDictionary::withCapacity(4);
        OSDictionary *timing=OSDictionary::withCapacity(8);
        OSDictionary *attrs=OSDictionary::withCapacity(4);
        OSArray *colors=OSArray::withCapacity(1);
        OSArray *timings=OSArray::withCapacity(1);
        if(!color||!horizontal||!vertical||!timing||!attrs||!colors||!timings)goto out;
        publishingProps=true;
        {
            unsigned hz=native_legacy_refresh_hz();
            if(hz<1||hz>240)hz=60;
            const uint64_t rate=(uint64_t)hz<<16;
            // A colour element: ElementType 1 and a 32-byte ElementData, the shape Apple's own
            // colour-element serializer emits (0x5bb8000: "mov w2,#1" for ElementType, then
            // ElementData from element+0x20 for 0x20 bytes, order Depth(+0x20), PixelEncoding(+0x24),
            // DynamicRange(+0x28), Colorimetry(+0x2c), EOTF(+0x30)).  These words repeat the discrete
            // keys below, so the blob and the keys cannot disagree.
            const uint32_t colorBlob[8]={8u,0u,0u,1u,1u,0u,0u,0u};
            OSData *colorData=OSData::withBytes(colorBlob,sizeof(colorBlob));
            color->setObject("ElementType",num(1));
            if(colorData)color->setObject("ElementData",colorData);
            color->setObject("ID",num(1));color->setObject("PixelEncoding",num(0));
            color->setObject("Depth",num(8));color->setObject("Colorimetry",num(1));
            color->setObject("EOTF",num(1));color->setObject("DynamicRange",num(0));
            color->setObject("Score",num(1));color->setObject("IsVirtual",kOSBooleanFalse);
            colors->setObject(color);
            horizontal->setObject("Active",num(gDisplayWidth));horizontal->setObject("Total",num(gDisplayWidth));
            horizontal->setObject("SyncRate",num(rate));horizontal->setObject("PreciseSyncRate",num(rate));
            vertical->setObject("Active",num(gDisplayHeight));vertical->setObject("Total",num(gDisplayHeight));
            vertical->setObject("SyncRate",num(rate));vertical->setObject("PreciseSyncRate",num(rate));
            // A timing element: ElementType 0 and an 80-byte ElementData, the shape Apple's timing
            // serializer emits (0x5bba360: "mov x2,#0" for ElementType, then ElementData from the
            // element's first byte for 0x50 bytes -- the same serializer that fills ColorModes and,
            // through 0x5bc2138, HorizontalAttributes/VerticalAttributes, i.e. the key set below).
            // These 20 words are this panel's geometry and rate in the order the keys publish them.
            const uint32_t timingBlob[20]={gDisplayWidth,gDisplayWidth,(uint32_t)rate,(uint32_t)rate,
                                           gDisplayHeight,gDisplayHeight,(uint32_t)rate,(uint32_t)rate,
                                           (uint32_t)rate,gDisplayWidth,gDisplayHeight,1u,
                                           0u,0u,0u,0u,0u,0u,0u,0u};
            OSData *timingData=OSData::withBytes(timingBlob,sizeof(timingBlob));
            timing->setObject("ElementType",num(0));
            if(timingData)timing->setObject("ElementData",timingData);
            timing->setObject("ID",num(1));timing->setObject("Score",num(1));
            timing->setObject("IsVirtual",kOSBooleanFalse);timing->setObject("IsOverscanned",kOSBooleanFalse);
            timing->setObject("HorizontalAttributes",horizontal);
            timing->setObject("VerticalAttributes",vertical);
            timing->setObject("ColorModes",colors);
            timings->setObject(timing);
            // Round 42 probe[15] bits 0..3: did each of the four keys go in.
            uint32_t bits=0,published=0;
            bits|=setProperty("TimingElements",timings)?1u:0u;
            bits|=setProperty("ColorElements",colors)?2u:0u;
            // DisplayAttributes: the key we never published.  Apple's own publisher (0x5bd911c on the
            // service, 0x5bd913c filling it) stores one dictionary holding Rotation / RotationIncrement
            // / HardwareMirrorSupport / ColorDitherRemoval, so the same four keys are used here with the
            // only values a GOP panel can claim.
            attrs->setObject("Rotation",num(0));
            attrs->setObject("RotationIncrement",num(0));
            attrs->setObject("HardwareMirrorSupport",kOSBooleanFalse);
            attrs->setObject("ColorDitherRemoval",kOSBooleanFalse);
            bits|=setProperty("DisplayAttributes",attrs)?4u:0u;
            bits|=layersPublished?8u:0u;
            // bits 4..7 are the read-back half: the same four keys, asked of ourselves through
            // getProperty, so a key that was accepted but then dropped by the property table shows up.
            bits|=getProperty("TimingElements")?16u:0u;
            bits|=getProperty("ColorElements")?32u:0u;
            bits|=getProperty("DisplayAttributes")?64u:0u;
            bits|=getProperty("IOMFBNumLayers")?128u:0u;
            for(unsigned b=0;b<8;++b)if(bits&(1u<<b))published++;
            unsigned attrsLength=0;
            {OSSerialize *xml=OSSerialize::withCapacity(1024);
             if(xml){if(attrs->serialize(xml))attrsLength=xml->getLength();OSSafeReleaseNULL(xml);}}
            native_legacy_props(0,bits);
            native_legacy_props(1,published);
            native_legacy_props(3,attrsLength);
            // Round 43: publish the *shape* of what went in, so a wrong element size or a wrong key can
            // be told from a wrong count without a second boot.  Counts are the arrays'/dictionary's own
            // getCount(); "element bytes" is the ElementData we attached to the one element (80 for the
            // timing element, 32 for the colour element).  High 16 = bytes, low 16 = count.
            {
                unsigned timingBytes=timingData?(unsigned)timingData->getLength():0u;
                unsigned colorBytes=colorData?(unsigned)colorData->getLength():0u;
                native_legacy_pub_shape(1,((uint64_t)(timingBytes&0xFFFFu)<<16)|(uint64_t)(timings->getCount()&0xFFFFu));
                native_legacy_pub_shape(2,((uint64_t)(colorBytes&0xFFFFu)<<16)|(uint64_t)(colors->getCount()&0xFFFFu));
                native_legacy_pub_shape(3,((uint64_t)(attrsLength&0xFFFFu)<<16)|(uint64_t)(attrs->getCount()&0xFFFFu));
                // The first key of the DisplayAttributes dictionary, 8 bytes, as two 4-byte chunks.
                // OSDictionary iteration is hash-ordered, so this is any one real key, not necessarily
                // "Rotation"; all four keys are >= 8 chars, so reading 8 bytes never leaves the string.
                uint32_t k0=0,k1=0;
                OSCollectionIterator *it=OSCollectionIterator::withCollection(attrs);
                if(it){
                    OSString *first=OSDynamicCast(OSString,it->getNextObject());
                    const char *s=first?first->getCStringNoCopy():nullptr;
                    if(s)for(unsigned i=0;i<8;++i){uint32_t c=(uint32_t)(uint8_t)s[i];if(i<4)k0|=c<<((i&3u)*8u);else k1|=c<<((i&3u)*8u);}
                    OSSafeReleaseNULL(it);
                }
                native_legacy_pub_shape(4,k0);
                native_legacy_pub_shape(5,k1);
            }
            IOLog("ios16: drv: published display mode %ux%u@%u caMode ids 1/1 %u keys bits 0x%02x attrs %u B\n",
                  (unsigned)gDisplayWidth,(unsigned)gDisplayHeight,hz,published,(unsigned)bits,attrsLength);
            OSSafeReleaseNULL(colorData);OSSafeReleaseNULL(timingData);
        }
        publishingProps=false;
out:
        OSSafeReleaseNULL(attrs);OSSafeReleaseNULL(timings);OSSafeReleaseNULL(colors);OSSafeReleaseNULL(timing);
        OSSafeReleaseNULL(vertical);OSSafeReleaseNULL(horizontal);OSSafeReleaseNULL(color);
    }
    // Round 42 probe[17]: which property a consumer actually asks this service for.  A read issued by
    // publishDisplayModes itself (publishingProps) is not a consumer read and is not stamped.
    OSObject *getProperty(const char *key) const override {
        if(!publishingProps) {
            unsigned id=5;
            if(key){
                if(!strcmp(key,"ColorElements")){id=1;native_legacy_key_read(0);}
                else if(!strcmp(key,"TimingElements")){id=2;native_legacy_key_read(1);}
                else if(!strcmp(key,"DisplayAttributes")){id=3;native_legacy_key_read(2);}
                else if(!strcmp(key,"IOMFBNumLayers"))id=4;
            }
            native_legacy_props(2,id);
        }
        return IORegistryEntry::getProperty(key);
    }
    bool start(IOService *provider) override {
        IOLog("ios16: drv: start provider=%p primary=%d mapping=%d\n",(void *)provider,(int)primary,(int)(bootMapping!=NULL));
        if(!startDisplay(provider)){IOLog("ios16: drv: startDisplay failed\n");return false;}
        {const unsigned char *base=reinterpret_cast<const unsigned char *>(this);
         native_legacy_gate[3]=*(volatile uint32_t *)(base+0x1474);
         native_legacy_gate[4]=*(volatile uint32_t *)(base+0x1478);
         native_legacy_gate[5]=*(volatile uint32_t *)(base+0x147c);}
        IOLog("ios16: drv: startDisplay ok, publishing layer + vsync\n");
        publishOneLayer();
        publishDisplayModes();
        gArmVsync=&NativeLegacyDisplay::armVsyncThunk;gVsyncWanted=&NativeLegacyDisplay::vsyncWantedThunk;
        gAnnouncePower=&NativeLegacyDisplay::announcePowerThunk;
        startVsync();startDirect();
        // IOService::start() itself publishes nothing (it is an empty "return true" in this kernel): a service only becomes
        // visible to IOServiceGetMatchingServices -- which is how every graphics client finds the display -- once
        // registerService() runs.  The family's own start did that, and we never reach it (it refuses a non-AppleARMIODevice
        // provider), so nothing has ever registered this display.  Do it here, now that the hardware, the layer and vsync are up.
        registerService();
        IOLog("ios16: drv: started\n");return true;
    }
    // CoreAnimation reads how many layers the display scans out from IOMFBNumLayers (MaxNumLayers). Without the property it may hand a
    // full-screen layer (an app's Metal layer) to the display as a detached layer of its own, copied through the IOSurfaceAccelerator
    // scaler, which does not exist here (backboardd aborts: "Failed to create IOSurfaceAccelerator"). This display scans out one layer.
    void publishOneLayer() {
        OSDictionary *layers=OSDictionary::withCapacity(1);
        OSNumber *count=OSNumber::withNumber(1ULL,32);
        // Round 42 probe[15] bit 3: publishDisplayModes() runs right after this and reports whether
        // the one-layer statement actually reached the property table.
        layersPublished=layers && count && layers->setObject("MaxNumLayers",count) && setProperty("IOMFBNumLayers",layers);
        OSSafeReleaseNULL(count);OSSafeReleaseNULL(layers);
    }
    bool startDisplay(IOService *provider) {
        IOLog("ios16: drv: original start begin\n");
        bool base=IOMobileFramebufferLegacy::start(provider);
        IOLog("ios16: drv: original start returned %d\n",(int)base);
        if(!base) {
            // On this board the family's start gives up before it ever reaches startHardware (it
            // expects an AppleARMIODevice provider with panel resources).  Do the two things the
            // display path needs from it: bring the service up, then map the loader's framebuffer.
            if(!IOService::start(provider)){IOLog("ios16: drv: IOService::start failed\n");return false;}
            IOLog("ios16: drv: IOService::start ok, calling startHardware\n");
            if(!startHardware()){IOLog("ios16: drv: startHardware failed\n");return false;}
            IOLog("ios16: drv: startHardware ok primary=%d mapping=%d\n",(int)primary,(int)(bootMapping!=NULL));
        }
        // The original probe() tail allocates the swap mutex at +0x1590.  This
        // manually constructed display never runs that tail, but opaque169
        // still locks it when selector 4 reaches the original family client.
        unsigned char *family=reinterpret_cast<unsigned char *>(static_cast<IOMobileFramebufferLegacy *>(this));
        void **swapLock=reinterpret_cast<void **>(family+0x1590);
        if(!*swapLock)*swapLock=IOLockAlloc();
        if(!*swapLock){IOLog("ios16: drv: swap lock allocation failed\n");return false;}
        IOLog("ios16: drv: swap lock %p\n",*swapLock);
        if(primary && bootMapping)announcePoweredByFirmware();
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-pm",&enabled,sizeof(enabled));
        if(!enabled)return true;
        unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
        if(enabled!=1 || phase!=4 || !provider || !bootMapping || !primary) {
            native_legacy_pm_observed(1,kIOReturnNotReady,0);IOMobileFramebufferLegacy::stop(provider);return false;
        }
        // Actual IOKit PM lifecycle for logical scanout scheduling only. GOP
        // provides no panel power switch: neither state advertises physical
        // power output, power control or a hardware power transition.
        static IOPMPowerState states[2]={};
        states[0].version=states[1].version=1;
        states[1].capabilityFlags=kIOPMDeviceUsable;
        PMinit();logicalPM=initialized;
        if(!logicalPM){native_legacy_pm_observed(1,kIOReturnNotReady,0);IOMobileFramebufferLegacy::stop(provider);return false;}
        provider->joinPMtree(this);
        IOReturn status=registerPowerDriver(this,states,2);native_legacy_pm_observed(1,status,0);
        if(status==kIOReturnSuccess){status=changePowerStateToPriv(1);native_legacy_pm_observed(2,status,1);}
        if(status!=kIOReturnSuccess){PMstop();logicalPM=false;IOMobileFramebufferLegacy::stop(provider);return false;}
        gActivityService=this;
        return true;
    }
    IOReturn setPowerState(unsigned long ordinal,IOService *device) override {
        if(!logicalPM)return IOMobileFramebufferLegacy::setPowerState(ordinal,device);
        if(ordinal>1 || !bootMapping){native_legacy_pm_observed(3,kIOReturnUnsupported,ordinal);return kIOReturnUnsupported;}
        native_legacy_pm_observed(3,kIOReturnSuccess,ordinal);
        IOReturn status=IOMobileFramebufferLegacy::setPowerState(ordinal,device);
        native_legacy_pm_observed(4,status,ordinal);return status;
    }
    // The explicit offline system-client experiment publishes only the real
    // GOP mode. Unknown backend calls retain their stop-with-caller guards.
    void registerService(IOOptionBits options=0) override {
        // Registration is exactly what this display needs (it is how the graphics clients find it), so it is
        // no longer an audit-worthy unknown: publish, and record what the registry ends up holding.
        unsigned hz=native_legacy_refresh_hz();
        if(primary && hz>60 && hz<=240)native_legacy_set_refresh_properties(this);
        IOService::registerService(options);native_legacy_registration_observed(this);
        IOLog("ios16: drv: registered as %s\n",getMetaClass()->getClassName());
    }
    bool isMainDisplay() override {return primary;}
    // The render server paces its display timer by the minimum refresh interval in IOMFBDisplayRefresh (int-209: no vsync client ever
    // registered, frames came every 16.7 ms), and the generic slot 301 fixes it at 1/60 s. With a refresh rate above 60 Hz it reports the panel's
    // own rate instead; the maximum interval and the step keep the original values. Words in 32.32 seconds, then their mach times.
    // The original maximum interval is 1/24 s (int-240), which offers the render server a range from 24 Hz to the panel's. The panel has no
    // variable refresh, so sheng-vsync-fixed=1 reports the maximum interval equal to the minimum: one fixed rate.
    bool getRefreshAttributes(uint64_t *words,bool fixed) override {
        if(!IOMobileFramebufferLegacy::getRefreshAttributes(words,fixed) || !words)return false;
        unsigned hz=native_legacy_refresh_hz();
        if(hz<=60 || hz>240)return true;
        unsigned locked=0;PE_parse_boot_argn("sheng-vsync-fixed",&locked,sizeof(locked));
        const uint64_t interval=(1ull<<32)/hz;
        uint64_t machTime=0;nanoseconds_to_absolutetime(interval*1000000000ull>>32,&machTime);
        words[0]=interval;words[1]=machTime;
        if(fixed || locked==1){words[2]=interval;words[3]=machTime;}
        native_legacy_vsync_observed(5,hz);
        return true;
    }
    // A swap the client submitted while the previous one was still on its way (transferred) is not kicked by the family again: without the
    // re-kick after each retirement it waited for the next submission (int-143: every offer came one frame late, a still screen showed the
    // previous frame until the user touched it again). A retirement inside a kick only asks the running kick to loop.
    bool kicking=false,rekick=false;
    void kickSwapQueue() override {
        native_legacy_ev(3,0);
        native_legacy_kick_calls=native_legacy_kick_calls+1;
        armVsync(1u);
        if(kicking){rekick=true;native_legacy_ev(4,0);return;}
        kicking=true;
        do {
            rekick=false;
            kickOnce();
            gpuBypass=false;
        } while(rekick && !transferred);
        kicking=false;
        native_legacy_ev(4,0);
    }
    void kickOnce() {
        native_legacy_ev(5,0);
        native_legacy_kick_stage=1;
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-transfer",&enabled,sizeof(enabled));
        // Which of the stage-1 conditions stops the kick: transfer flag, already transferred, power,
        // boot mapping, primary, and whether the family's queue holds a request at all.
        native_legacy_kick_gate[0]=enabled;
        native_legacy_kick_gate[1]=transferred?1:0;
        native_legacy_kick_gate[2]=logicalPM?1:0;
        native_legacy_kick_gate[3]=bootMapping?1:0;
        native_legacy_kick_gate[4]=primary?1:0;
        if(enabled!=1 || transferred || !logicalPM || !bootMapping || !primary)return;
        const OriginalLegacySwapRequest *request=pendingSwapRequest();
        native_legacy_kick_gate[5]=request?1:0;
        if(!request)return;
        native_legacy_ev(6,0);
        native_legacy_kick_stage=2;
        if(!isValidated(request))return;
        native_legacy_ev(7,0);
        native_legacy_kick_stage=3;
        // This bounded first-frame transfer preserves the original queue's
        // resource ownership. Separately gated retirement follows the copy;
        // neither path signals a hardware fence, announces a vblank or
        // claims general producer synchronization.
        // The owned GPU instrument completes its work before submission.
        // The separate original software-renderer experiment uses completed
        // synchronous CPU surfaces, with no GPU or display fence fabricated.
        OSObject *surface=nullptr;
        memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+kRequestSurfaces,sizeof(surface));
        native_legacy_kick_surface=(uint64_t)surface;
        if(!surface) {
            native_legacy_kick_stage=4;
            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.
            PE_Video blank={};
            uint32_t bw=0,bh=0;getDisplayDimensions(&bw,&bh);
            uint64_t blankLength=(uint64_t)bw*bh*4;
            if(PE_current_console(&blank) || blank.v_baseAddr!=bootMapping->getPhysicalAddress() ||
               blank.v_width!=bw || blank.v_height!=bh || blank.v_depth!=32 || blank.v_rotate ||
               !native_legacy_surface_bounds(bw,bh,blank.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
                native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
            }
            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            directToBoot();
            if(!native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {
                native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            shadowValid=false;
            transferred=true;
            native_legacy_frame_observed(1,0,0,0,0,0);
            {const uint32_t colors[4]={0xff000000U,0,0,0};const uint64_t counts[4]={(uint64_t)bw*bh,0,0,0};native_legacy_frame_colors_observed(colors,counts,0);}
            native_legacy_transfer_observed(kIOReturnSuccess,request,blankLength);
            finishTransfer(request);
            return;
        }
        native_legacy_kick_stage=5;
        if(!surface->metaCast("IOSurface"))return;
        native_legacy_kick_stage=6;
        IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
        PE_Video video={};
        uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
        uint64_t length=(uint64_t)width*height*4;
        uint64_t sourceStride=native_legacy_surface_stride(surface);
        uint64_t allocation=native_legacy_surface_allocation(surface);
        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||
           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||
           !nativeScanoutFormat(native_legacy_surface_format(surface),native_legacy_surface_planes(surface)) ||
           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||
           video.v_width!=width || video.v_height!=height || video.v_depth!=32 || video.v_rotate ||
           !native_legacy_surface_bounds(width,height,video.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
            native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
        // The diagnostic renderer repaints the page over the scanout until it is told the system owns the display; the GPU path needs that as much
        // as the CPU copy (int-093: accepted swaps were GPU-copied under a page that kept drawing).
        if(!gpuBypass) {
            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
        }
        noteSurface(surface,memory);
        const bool half=nativeHalf(native_legacy_surface_format(surface),native_legacy_surface_planes(surface));
        if(directOn && !half && !gpuBypass && !latchRequest) {
            const int slot=directSlot(surface,memory);
            if(slot>=0) {
                native_legacy_swap_stage(1);
                flip(directSlots[slot].iova,uint32_t(sourceStride));directBoot=false;
                native_legacy_direct[0]=native_legacy_direct[0]+1;
                shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;
                latchStart=mach_absolute_time();latchTimer->setTimeoutUS(500);
                return;
            }
            native_legacy_direct[7]=native_legacy_direct[7]+1;
        }
        directToBoot();
        if(!gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {
            // The GPU writes the scanout memory behind the CPU's back: the differential copy's picture of it is stale from now on.
            native_legacy_swap_stage(1);
            shadowValid=false;gpuRequest=request;gpuLength=length;transferred=true;
            // Retaining the memory only prevents deallocation; it does not prevent the
            // compositor from overwriting its contents after retirement. Normal completion
            // must wait for finishGpuSwap, when the consumer has finished reading it -- unless
            // the client says it is done with the previous frame (native_legacy_gpu_retires_on_offer).
            // Otherwise early retirement is an explicitly unsafe diagnostic override.
            unsigned early=0;PE_parse_boot_argn("sheng-early-retire",&early,sizeof(early));
            if((early==1 || native_legacy_gpu_retires_on_offer(this)) && retireSwap(request,true)) {
                gpuRetired=true;native_legacy_early_retires=native_legacy_early_retires+1;
            }
            return;
        }
        // Surfaces may be write-combined (iPadOS 27 display surfaces are): reading them uncached costs seconds per frame. Read through
        // a cacheable view, after cleaning and invalidating it so lines from the previous frame are not reused.
        IOMemoryMap *source=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);
        if(!source || !source->getVirtualAddress() || source->getLength()<allocation) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNoMemory,request,0);return;
        }
        flush_dcache64((addr64_t)source->getVirtualAddress(),(unsigned)source->getLength(),false);
        if(half) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyStart));
            if(!convertHalfRows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request);
            return;
        }
        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
            bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
            source->getLength(),sourceStride,width,height)) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }
        // The two content scans read every pixel again; they only describe the first frames (the probe keeps 32).
        if(scanBudget) {
            --scanBudget;
            uint64_t scan[5];
            if(native_legacy_frame_scan(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,scan))
                native_legacy_frame_observed(0,scan[0],scan[1],scan[2],scan[3],scan[4]);
            uint32_t colors[4];uint64_t counts[4],other=0;
            if(native_legacy_frame_colors(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,colors,counts,&other))
                native_legacy_frame_colors_observed(colors,counts,other);
        }
        if(!native_legacy_prepare_scanout()) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
        uint64_t copyStart;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyStart));
        uint64_t stored=UINT64_MAX;
        {
            // Store only what changed since the previous frame (the scanout memory is slow device memory).
            uint64_t need=(uint64_t)width*height*4;
            // Differential copy is opt-in (sheng-fb-diff=1): on hardware it reads the whole source every frame and was not faster
            // than the plain copy (143-285 ms per swap either way), and the first boots with it were followed by an unresponsive
            // lock screen that disappeared with the plain copy (int-005).
            static int diffOff=-1;
            if(diffOff<0){unsigned v=0;PE_parse_boot_argn("sheng-fb-diff",&v,sizeof v);diffOff=(v!=1);}
            if(!diffOff && !shadow && need<=(64ull<<20)){shadow=IOMallocAligned((vm_size_t)need,16384);if(shadow){shadowBytes=need;shadowValid=false;}}
            if(!diffOff && shadow && shadowBytes>=need)
                stored=native_legacy_copy_diff(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                    source->getLength(),sourceStride,width,height,shadow,shadowValid);
            if(stored!=UINT64_MAX)shadowValid=true;
        }
        if(stored==UINT64_MAX) {
            shadowValid=false;
            if(!native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            stored=length;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        {uint64_t copyEnd;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,stored);}
        OSSafeReleaseNULL(source);transferred=true;
        native_legacy_transfer_observed(kIOReturnSuccess,request,length);
        finishTransfer(request);
    }
    // The GPU client reported its copy (status 0) or lost it. Success retires the swap like a finished copy; anything else uses the CPU copy.
    void finishGpuSwap(int status) {
        const OriginalLegacySwapRequest *request=gpuRequest;
        if(!request)return;
        gpuRequest=nullptr;
        if(gpuRetired) {
            // The swap retired when the client took it; its copy ending only releases the next frame. A failed copy loses this frame
            // (the next one takes the CPU copy).
            gpuRetired=false;
            if(status==0)native_legacy_transfer_observed(kIOReturnSuccess,request,gpuLength);
            else {native_legacy_early_failures=native_legacy_early_failures+1;native_legacy_gpu_fallback_observed(status);gpuBypass=true;}
            transferred=false;kickSwapQueue();return;
        }
        if(status==0) {
            native_legacy_transfer_observed(kIOReturnSuccess,request,gpuLength);
            finishTransfer(request,true);return;
        }
        native_legacy_gpu_fallback_observed(status);
        transferred=false;gpuBypass=true;kickSwapQueue();
    }
    // Hands the pending head to the unchanged family's completion. Leaves transferred alone: the callers decide when the next frame may go.
    bool retireSwap(const OriginalLegacySwapRequest *request,bool force) {
        unsigned retire=0,cpuPresent=0;
        PE_parse_boot_argn("offline-legacy-retire",&retire,sizeof(retire));
        PE_parse_boot_argn("offline-legacy-cpu-present",&cpuPresent,sizeof(cpuPresent));
        if(!(retire==1 || cpuPresent==1 || force))return false;
        // Snapshot the family's queue exactly as the completion is about to see it: a retirement that
        // never returns can then be told apart from one that finished and left a later stage stuck.
        {auto base=reinterpret_cast<const unsigned char *>(this);
         const void *head=nullptr,*tail=nullptr,*next=nullptr;
         memcpy(&head,base+kLegacySwapHead,8);memcpy(&tail,base+kLegacySwapHead+8,8);
         if(head)memcpy(&next,reinterpret_cast<const unsigned char *>(head)+0x968,8);
         native_legacy_ev_display=(uint64_t)this;native_legacy_ev_request=(uint64_t)request;
         native_legacy_ev_head=(uint64_t)head;native_legacy_ev_next=(uint64_t)next;native_legacy_ev_tail=(uint64_t)tail;}
        native_legacy_ev(9,0);
        if(!activateOnlyPendingSwap(request))return false;
        native_legacy_ev(10,0);
        removeValidated(request);
        native_legacy_ev(11,0);
        IOMobileFramebufferLegacy::completeCurrentSwap();
        native_legacy_ev(12,0);
        native_legacy_retirement_observed(this);
        return true;
    }
    // Separately gated retirement after a real scanout store, shared by copied and blank frames.
    void finishTransfer(const OriginalLegacySwapRequest *request,bool force=false) {
        native_legacy_ev(8,request?1:0);
        // Only after the real copy and store barrier: select the actual pending head and let the unchanged family release it and wake
        // waiters. This reports memory scanout completion, not a panel vblank or hardware fence.
        if(!retireSwap(request,force))return;
        // The unchanged family has retired this generation and released its current reference. Permit the next independently validated
        // single pending frame. Keep the latch set while completion can reenter this method, and whenever retirement remains disabled.
        transferred=false;
        kickSwapQueue();
    }
#if defined(NATIVE_LEGACY_CANCEL_SWAPS) && NATIVE_LEGACY_CANCEL_SWAPS
    // swap_wait_gated gives up on a swap that has not completed in 5 s ("CommandWake didn't happen even after 5 seconds ... cancelling
    // swaps") and calls this first, then cancels its own queue. Forget the swaps this class tracks: a GPU copy that ends later finds no
    // request (finishGpuSwap), a request the family cancelled is no longer its queue's head, so nothing completes twice and the next
    // frame is not held behind the cancelled one. The family only logs the result; the slot used to be a guard that panicked.
    bool cancelSwapsAfterTimeout() override {
        native_legacy_swap_timeouts=native_legacy_swap_timeouts+1;
        for(auto &entry: validated)entry=nullptr;
        gpuRequest=nullptr;gpuRetired=false;transferred=false;
        return true;
    }
#endif
    IOReturn collectCompletionReports(uint32_t,void *,uint32_t *count,uint32_t) override {
        // The original completion helper passes null optional outputs and
        // ignores this IOReturn. GOP exposes no hardware completion telemetry.
        if(count)*count=0;
        return kIOReturnUnsupported;
    }
    bool verifySwap(const OriginalLegacySwapRequest *request) override {
        // The iOS 16 base implementation at slot 282 always returns false, so
        // selector 5 rejects every request before the queue can validate it.
        native_legacy_ev(13,0);
        const bool verified=validateSwap(request);
        native_legacy_ev(14,verified?1:0);
        return verified;
    }
    bool validateSwap(const OriginalLegacySwapRequest *request) override {
        // Qualified original request fields are packed; use memcpy for each
        // access. Accept only one full-frame, untransformed, nonplanar BGRA
        // surface with real original backing memory. No generic capability
        // or success is supplied for other layer/format/geometry contracts.
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        auto word=[&](unsigned offset){uint32_t value=0;memcpy(&value,bytes+offset,4);return value;};
        auto word64=[&](unsigned offset){uint64_t value=0;memcpy(&value,bytes+offset,8);return value;};
        OSObject *surface=nullptr;unsigned reason=1;bool accepted=false;
        uint32_t width=0,height=0;
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-validate",&enabled,sizeof(enabled));
        if(enabled==1 && logicalPM && primary && bootMapping && request) {
            reason=2;OSObject *surfaces[4]={};memcpy(surfaces,bytes+kRequestSurfaces,sizeof(surfaces));surface=surfaces[0];
            {const unsigned char *base=reinterpret_cast<const unsigned char *>(this);
             native_legacy_gate[0]=*(volatile uint32_t *)(base+0x1474);
             native_legacy_gate[1]=*(volatile uint32_t *)(base+0x1478);
             native_legacy_gate[2]=*(volatile uint32_t *)(base+0x147c);}
            getDisplayDimensions(&width,&height);
            // The bitmap at +0x318 is not a layer count: the original verifier only tests bit2
            // ("a primary surface is attached") and reads its pointer at +0x888, with bit31 marking
            // an attached background colour. A real frame from this board carries 0x80000007 with a
            // single IOSurface in slot 0, which the old "exactly one layer bit" test wrongly refused.
            // A surfaced swap is the first one that reaches the surface getters; copying the object out
            // before any of them runs keeps the field layout readable even if a later call wedges.
            if(surface) {
                native_legacy_surface_dumped(surface);
                native_legacy_ev(20,0);
            }
            const bool isSurface=surface && surface->metaCast("IOSurface");
            native_legacy_ev(21,isSurface?1:0);
            if(isSurface && !surfaces[1] && !surfaces[2] && !surfaces[3]) {
                reason=3;bool rectangles=true;
                const unsigned rectOffsets[]={kRequestRect0,kRequestRect1};
                for(unsigned offset: rectOffsets) {
                    uint32_t rect[4]={};memcpy(rect,bytes+offset,sizeof(rect));
                    rectangles=rectangles && rect[0]==0 && rect[1]==0 && rect[2]==width && rect[3]==height;
                }
                // The original verifier compares only +0x320, and only when the mask's top bit asks
                // for it, against a field this instance never fills. The full-display rectangles and
                // the surface's own size carry that contract here instead.
                bool options=word(kRequestOptions)==0;
                if(width && height && rectangles && options) {
                    reason=4;
                    native_legacy_ev(22,0);
                    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
                    native_legacy_ev_memory=(uint64_t)memory;
                    native_legacy_ev(23,0);
                    const uint64_t sw=native_legacy_surface_width(surface),sh=native_legacy_surface_height(surface);
                    const uint32_t sf=native_legacy_surface_format(surface),sp=native_legacy_surface_planes(surface);
                    native_legacy_ev_surface_wh=sw | (sh << 32);native_legacy_ev_surface_fmt=(uint64_t)sf | ((uint64_t)sp << 32);
                    native_legacy_ev(24,0);
                    // A surface larger than the display (rows or lines padded to the GPU's alignment) is accepted: only the visible rectangle,
                    // which the request's rectangles already name as the whole display, is copied.
                    const bool memoryObject=memory && memory->metaCast("IOMemoryDescriptor");
                    native_legacy_ev(25,memoryObject?1:0);
                    const uint64_t length=memoryObject?memory->getLength():0;
                    native_legacy_ev_memory_len=length;
                    native_legacy_ev(26,0);
                    const uint64_t ss=native_legacy_surface_stride(surface),sa=native_legacy_surface_allocation(surface);
                    native_legacy_ev_surface_stride=ss;native_legacy_ev_surface_alloc=sa;
                    const bool bounds=native_legacy_surface_bounds(width,height,ss,sa,length);
                    native_legacy_ev(27,bounds?1:0);
                    if(sw>=width && sh>=height && nativeScanoutFormat(sf,sp) && memoryObject && bounds) {
                        reason=0;accepted=true;native_legacy_ev(28,0);
                    } else {
                        native_legacy_surface_rejected(sw,sh,sf,sp,ss,sa,length);
                        native_legacy_ev(29,0);
                    }
                }
            }
        }
        if(!accepted && reason==2 && !surface && enabled==1) {
            // The compositor's first swaps of a boot carry no surface at all (verified from the whole
            // request buffer: +0x888, +0x898 and +0x8a0 are null, every rectangle is zero, options is
            // zero, and only the layer mask, the background colour at +0x320 and the swap id at +0x314
            // are set). The original verifier skips its layer comparison for such a request instead of
            // rejecting it, so present the requested background instead.
            bool pointers=false;
            for(unsigned offset=0;offset<0x28;offset+=8)pointers=pointers || word64(kRequestSurfaces+offset);
            bool options=word(kRequestOptions)==0;
            if(!pointers && width && height && options) {
                reason=5;accepted=true;
            }
        }
        // One-time evidence for the first swaps of a boot: which fields the compositor actually
        // filled, so a rejection names the exact contract that did not hold.
        static unsigned logged;
        if(!accepted && logged<6) {
            ++logged;
            IOLog("ios16: val: reason=%u mask=%#x opt=%#x dim320=%u opt324=%u s0=%p w=%u h=%u\n",
                  reason,word(kRequestMasks),word(kRequestOptions),word(kRequestDims),word(0x324),
                  (void *)surface,width,height);
        }
        if(accepted)addValidated(request);else removeValidated(request);
        native_legacy_swap_validation_observed(accepted,reason,request,surface);return accepted;
    }
    // Round 51: original slot-188 (0xfffffff004c1f128) returns the u32 from a 4-byte "dot-pitch"
    // OSData property on the platform object at this+0x13e8.  Our generic provider has no such
    // property, and selector 29 divides the selector-8 geometry by this value as float, so the
    // value is chosen for the geometry this backend reports (1024x1366 logical points on a 12.9"
    // panel = 132.3 points per inch; see kDotPitch).  Same constant as case 28 above.
    IOReturn getDotPitch(uint32_t *pitch) override {
        if(!pitch)return kIOReturnBadArgument;
        *pitch=kDotPitch;return kIOReturnSuccess;
    }
    // Selector 74 enumerates optional frame-info trace keys, not display modes.  This backend
    // implements no trace-key contract, so it answers success with an empty key set -- the shape
    // the real platform uses when it has no keys to offer.  The 20F66 client passes exactly three
    // arguments: its handler at 0xfffffff004c02c04 loads w1=scalarInput[0] (the index),
    // x2=args->scalarOutput (the count) and x3=args->structureOutput (key[64]) and calls provider
    // slot 0x6a0/8 = 212.  There is no fourth (mask) argument in this ABI: dereferencing one is
    // what made the old four-argument prototype unsafe the moment 74 was forwarded.
    IOReturn supportedFrameInfo(uint32_t index,uint32_t *count,char *key) override {
        (void)index;
        if(!count || !key)return kIOReturnBadArgument;
        *count=0;bzero(key,64);return kIOReturnSuccess;
    }
    // Any userland open (IOServiceOpen) lands here first; logging it separates "nothing looks for the
    // display" from "something looks and the client cannot be made".
    bool open(IOService *forClient,IOOptionBits options,void *arg) override {
        IOLog("ios16: drv: open client=%p options=%#x\n",(void *)forClient,(unsigned)options);
        return IOMobileFramebufferLegacy::open(forClient,options,arg);
    }
    void close(IOService *forClient,IOOptionBits options) override {
        IOLog("ios16: drv: close client=%p options=%#x\n",(void *)forClient,(unsigned)options);
        IOMobileFramebufferLegacy::close(forClient,options);
    }
    // The four-argument form is the virtual here (IOService keeps the properties-dictionary overload
    // non-virtual and forwards to it), so this is the hook IOServiceOpen actually lands on.
    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **client) override {
        IOLog("ios16: drv: newUserClient type=%u enter\n",(unsigned)type);
        native_legacy_client_enter(task,type);
        native_legacy_r52_note(1u,(uint32_t)type);
        if(!client)return kIOReturnBadArgument;
        // Our own client only.  Handing out the family's IOMobileFramebufferUserClient is what froze the
        // kernel in run139/run140/run143: the first client that closes (MobileGestaltHelper's) reaches
        // IOMobileFramebufferUserClient::stop and never returns.  Our client keeps a hidden family client
        // of its own as a translator and never stops it.
        NativeLegacyClient *handler=new NativeLegacyClient;
        if(!handler)return kIOReturnNoMemory;
        IOUserClient *base=reinterpret_cast<IOUserClient *>(handler);
        IOService *service=reinterpret_cast<IOService *>(handler);
        if(!handler->initWithTask(task,security,type,nullptr) || !service->attach(this) || !base->start(this)) {
            IOLog("ios16: drv: client setup failed\n");
            service->detach(this);return kIOReturnNoResources;
        }
        *client=base;
        IOLog("ios16: drv: newUserClient -> 0 client=%p\n",(void *)handler);
        native_legacy_client_observed(kIOReturnSuccess,base);
        native_legacy_r52_note(2u,(uint32_t)native_legacy_client_pid);
        return kIOReturnSuccess;
    }
    // iOS 16 board: the 21H461 installer wrote the field offsets (+5808/+5812) of a larger object; the 20F66 class
    // is 0x1660 bytes and the original slot-249 body is a stub returning 7, so the dimensions live in this subclass
    // instead (startHardware stores them, the family and the clients read them back through the owned slot).
    // The generated header no longer carries an installer at all (20F66 change list, item 4).
    uint32_t bootWidth=0,bootHeight=0;
    void installBootDimensions(uint32_t width,uint32_t height) {bootWidth=width;bootHeight=height;gDisplayWidth=width;gDisplayHeight=height;}
    void getDisplayDimensions(uint32_t *width,uint32_t *height) override {
        if(width)*width=bootWidth;
        if(height)*height=bootHeight;
    }
    bool startHardware() override {
        unsigned enabled=0;
        PE_parse_boot_argn("offline-legacy-gop",&enabled,sizeof(enabled));
        IOLog("ios16: hw: enter gop=%u\n",(unsigned)enabled);
        if(enabled!=1){IOLog("ios16: hw: offline-legacy-gop not 1\n");return false;}
        PE_Video video={};IOService *provider=getProvider();
        int console=provider?PE_current_console(&video):-1;
        IOLog("ios16: hw: provider=%p console=%d base=%#llx %ux%u depth=%u display=%u\n",(void *)provider,console,
              (unsigned long long)video.v_baseAddr,(unsigned)video.v_width,(unsigned)video.v_height,(unsigned)video.v_depth,(unsigned)video.v_display);
        if(!provider || console || !video.v_baseAddr ||
           !video.v_width || !video.v_height || video.v_depth!=32 || video.v_rotate ||
           video.v_width>16384 || video.v_height>16384 || video.v_rowBytes<video.v_width*4 ||
           video.v_rowBytes>UINT64_MAX/video.v_height){IOLog("ios16: hw: video geometry refused\n");return false;}
        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
        IOLog("ios16: hw: mapping=%p\n",(void *)mapping);
        if(!mapping){IOLog("ios16: hw: provider offered no device memory index 0\n");return false;}
        bool valid=mapping->getVirtualAddress() && mapping->getPhysicalAddress()==video.v_baseAddr &&
                   mapping->getLength()==video.v_rowBytes*video.v_height;
        IOLog("ios16: hw: map pa=%#llx want=%#llx len=%llu wantlen=%llu valid=%d\n",
              (unsigned long long)mapping->getPhysicalAddress(),(unsigned long long)video.v_baseAddr,
              (unsigned long long)mapping->getLength(),(unsigned long long)(video.v_rowBytes*video.v_height),(int)valid);
        if(valid) {
            gScanoutPa=mapping->getPhysicalAddress();gScanoutBytes=mapping->getLength();
            installBootDimensions((uint32_t)video.v_width,(uint32_t)video.v_height);
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            valid=width==video.v_width && height==video.v_height;
            IOLog("ios16: hw: dimensions %ux%u valid=%d\n",(unsigned)width,(unsigned)height,(int)valid);
            if(valid) {
                OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;
                valid=native_legacy_gop_mapping_observed(this,bootMapping,width,height);
#if defined(NATIVE_LEGACY_DEFAULT_SURFACE) && NATIVE_LEGACY_DEFAULT_SURFACE
                // The family calls its void slot 316 after startHardware. Our backend supplies the client's default surface.
                if(valid)valid=installDefaultSurface(width,height);
#endif
            }
        }
        OSSafeReleaseNULL(mapping);return valid;
    }
#define LEAF(n) __attribute__((noreturn,noinline)) void opaque##n() override { native_legacy_backend_guard(n,this,__builtin_return_address(0)); }
    NATIVE_LEGACY_LEAVES(LEAF)
#undef LEAF
};
OSDefineMetaClassAndStructors(NativeLegacyDisplay,IOMobileFramebufferLegacy)
// iOS 16 board: this kernel already carries the genuine IOMobileFramebufferLegacy (prelinked), so
// an instance of our own subclass registers under a shadow class: metaCast("IOMobileFramebufferLegacy")
// answers 0 and nothing in the graphics stack can match the service (the probe reported
// parent_match=0).  Allocate the object with the *real* metaclass instead, run the real constructor
// (which stores that metaclass and the family vptr), then install our overrides' vtable on top.
// The layout is the family's own (our class is 8 bytes larger, so the allocation is wide enough).
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
static const OSMetaClass *legacyMetaClass(const char *why) {
    const OSSymbol *name=OSSymbol::withCString("IOMobileFramebufferLegacy");
    const OSMetaClass *meta=name?OSMetaClass::getMetaClassWithName(name):nullptr;
    if(name)name->release();
    if(!meta) {
        // This kernel keeps its kexts in the kernelcache fileset: the code is prelinked (the link
        // above resolved against it) but the class is only registered when the kext itself loads,
        // which nothing has done yet.  IOSurface at the late probe proves that loading works.
        kern_return_t status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
        IOLog("ios16: alloc(%s): IOMobileGraphicsFamily load=%d\n",why,(int)status);
        name=OSSymbol::withCString("IOMobileFramebufferLegacy");
        meta=name?OSMetaClass::getMetaClassWithName(name):nullptr;
        if(name)name->release();
    }
    IOLog("ios16: alloc(%s): IOMobileFramebufferLegacy meta=%p\n",why,(void *)meta);
    return meta;
}
// Our class is a *shadow*: OSDefineMetaClassAndStructors gives it its own metaclass ("NativeLegacyDisplay",
// 6672 bytes) whose getMetaClass() answers for every instance -- so registration published IOClass
// "NativeLegacyDisplay" and metaCast("IOMobileFramebufferLegacy") answered 0, which is why no graphics
// client could ever find the display.  The object's vptr is ours, but its metaclass is only data: point
// that metaclass's name and superclass at the registered IOMobileFramebufferLegacy and the object becomes
// that class for everything that matters (metaCast, IOClass, matching), while the vtable stays ours.
// The fields are located by value -- the words in the metaclass that hold the pointers its own accessors
// return -- so no OSMetaClass layout is assumed.
static void adoptFamilyIdentity(IOService *object,const OSMetaClass *family) {
    const OSMetaClass *mine=object?object->getMetaClass():nullptr;
    if(!mine || !family || mine==family)return;
    const void *myName=(const void *)mine->getClassName();
    const void *realName=(const void *)family->getClassName();
    const OSMetaClass *mySuper=mine->getSuperClass();
    unsigned patched=0;
    uint64_t *words=(uint64_t *)(void *)mine;
    for(unsigned i=0;i<16;i++) {
        if(myName && words[i]==(uint64_t)(uintptr_t)myName) {
            words[i]=(uint64_t)(uintptr_t)realName;patched|=1;
        } else if(mySuper && words[i]==(uint64_t)(uintptr_t)mySuper) {
            words[i]=(uint64_t)(uintptr_t)family;patched|=2;
        }
    }
    IOService *match=(IOService *)object->metaCast("IOMobileFramebufferLegacy");
    IOLog("ios16: cls: mine=%p name=%s super=%p family=%p name=%s patched=%u match=%p\n",
          (void *)mine,(const char *)myName,(void *)mySuper,(void *)family,
          (const char *)realName,patched,(void *)match);
}
// The original class constructor, bound from the fixture's legacy_C2 by build-native-legacy-display-ios16.py
// (20F66: 0xfffffff004c0dbbc, the function that stores legacy_vptr 0x5def260 into [x0]).  It is called by symbol,
// never by a literal, so the generator's prologue check (sub sp,#0x30 / stp / add x29 and the stored address
// point) stands between us and a wrong address: entering 0x4c0bbbc here would start mid-function, write
// uninitialised x4..x7 into our stack frame and then continue with garbage arguments.
extern "C" void __ZN25IOMobileFramebufferLegacyC2EPK11OSMetaClass(void *,const OSMetaClass *);
static IOService *buildDisplay(const char *why,const OSMetaClass *meta) {
    // Our overrides' vtable, taken from a throwaway instance: the class's vtable symbol is local to
    // its own object file, and getMetaClass() is a per-class static, so the published object has to
    // be a real IOMobileFramebufferLegacy with our dispatch table written over its vptr.
    static void *overrides=nullptr;
    if(!overrides){
        NativeLegacyDisplay *sample=new NativeLegacyDisplay;
        if(sample){overrides=*(void **)sample;sample->release();}
    }
    if(!overrides){IOLog("ios16: alloc(%s): no overrides table\n",why);return nullptr;}
    void *memory=IOMalloc(sizeof(NativeLegacyDisplay));
    if(!memory){IOLog("ios16: alloc(%s): out of memory\n",why);return nullptr;}
    __ZN25IOMobileFramebufferLegacyC2EPK11OSMetaClass(memory,meta);
    *(void **)memory=overrides;
    IOLog("ios16: alloc(%s): real metaclass %p vtable %p object %p\n",why,(void *)meta,overrides,memory);
    IOService *object=(IOService *)memory;
    adoptFamilyIdentity(object,meta);
    return object;
}
extern "C" IOService *native_legacy_display_allocate(void) {
    const OSMetaClass *meta=legacyMetaClass("early");
    if(!meta)return nullptr;
    return buildDisplay("early",meta);
}
// Second chance for an allocation the early probe could not make: by the late probe the kernelcache
// kexts load for real (IOSurface proves it), so the family class is registered and can be asked for.
extern "C" IOService *native_legacy_display_allocate_late(void) {
    const OSMetaClass *meta=legacyMetaClass("late");
    if(!meta)return nullptr;
    return buildDisplay("late",meta);
}
extern "C" void native_legacy_gpu_complete(void *display,int status) {if(display)static_cast<NativeLegacyDisplay *>(display)->gpuComplete(status);}
// Called from the input driver on every published finger set: tell the power tree the guest was touched, so
// the lock screen's idle timer restarts instead of expiring once and staying expired for the whole session.
extern "C" void native_user_activity(void) {
    void *service=__atomic_load_n(&gActivityService,__ATOMIC_RELAXED);
    if(!service)return;
    NativeLegacyDisplay *d=static_cast<NativeLegacyDisplay *>(service);
    IOWorkLoop *loop=d->getWorkLoop();
    if(!loop)return;
    // Queued, never inline: activityTickle takes the power tree's locks and the input worker is not allowed
    // to wait for them (doing so on k212 wedged the guest). Same pattern as gpuComplete above.
    auto action=[](OSObject *o,void *,void *,void *,void *)->IOReturn {
        static_cast<NativeLegacyDisplay *>(o)->activityTickle(kIOPMSuperclassPolicy1,0);
        native_user_activity_calls=native_user_activity_calls+1;
        return kIOReturnSuccess;
    };
    loop->runAction(action,d,nullptr,nullptr,nullptr);
}

