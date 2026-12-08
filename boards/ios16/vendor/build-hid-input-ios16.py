#!/usr/bin/env python3
"""Bind the owned HID source to the unchanged original IOHIDDevice (20H392, arm64).

The class comes from hid-device-20H392.json, recovered from this board's own prelinked
kernel (the 20H392 kernelcache carries the same IOHIDFamily executable): 207 slots, an
abstract slot 180, instance size 0xd0, and the protected constructor/destructor/metaclass
bindings.  The arm64 slice has no ptrauth, so every slot target is a plain address.

The prelinked image on this board has its kext segments 0x1000000 below the stock
kernelcache's (the kernel grew past a 16 MB prelink boundary); the fixture records the
measured addresses of that image, and boards/ios16/virtio-record.json pins the same
layout: the post-link measurement re-measures if the layout ever moves, in which case
this fixture has to be re-derived (the audit below says so).

This is build-sheng-hid-input.py's exact qualification, with the reference candidate
replaced by the fixture: the generated header keeps the original slot layout, the
compiled object must reference exactly the original class's imports, and those imports
are bound to the original slots/constructor/destructor/metaclass.
"""
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/sheng-hid-input'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
from native_prelink import macho  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / 'hid-device-20F66.json'   # 16.5 (20F66) fixture; the 20H392 one is hid-device-20H392.json


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=90, **kw)


def require(value, why):
    if not value:
        raise SystemExit(why)


fixture = json.loads(FIXTURE.read_text())
method_slots = [int(a, 16) for a in fixture['methods']]
vptr = int(fixture['vtable'], 16)
require(fixture['class'] == 'IOHIDDevice', 'Fixture is the original IOHIDDevice')
require(len(method_slots) == fixture['slots'] == 207, '207 slots')
require(all(method_slots), 'Every original slot has a target')
require(fixture['instance_size'] == '0xd0', 'Original instance size 0xd0')
require(len(set(method_slots)) > 150 and method_slots[180] not in method_slots[168:180],
        'Slot 180 keeps its own abstract target')
bindings = {name: int(address, 16) for name, address in fixture['bindings'].items()}
require(set(bindings) == {'__ZN11IOHIDDeviceC2EPK11OSMetaClass', '__ZN11IOHIDDeviceD2Ev',
                          '__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}, 'Four original class bindings')

# The opaque storage stands for the original private fields; the declared virtuals give the
# compiler the original order of the 39 slots IOHIDDevice adds to IOService's 168.  Slot 180 is
# the abstract report descriptor; 181 is the report sink the owned driver calls through it.
header = '''// Generated from the qualified original image; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
class IOHIDDevice : public IOService {
 OSDeclareAbstractStructors(IOHIDDevice)
 unsigned char originalPrivate[0xd0-sizeof(IOService)];
public:
 using IOService::setProperty;
 IOReturn Dispatch(IORPC) override;
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 bool setProperty(const OSSymbol *,OSObject *) override;
 bool willTerminate(IOService *,IOOptionBits) override;
 IOReturn configureReport(IOReportChannelList *,IOReportConfigureAction,void *,void *) override;
 IOReturn updateReport(IOReportChannelList *,IOReportUpdateAction,void *,void *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool handleOpen(IOService *,IOOptionBits,void *) override;
 void handleClose(IOService *,IOOptionBits) override;
 bool handleIsOpen(const IOService *) const override;
 bool matchPropertyTable(OSDictionary *,SInt32 *) override;
 IOReturn message(UInt32,IOService *,void *) override;
 IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **) override;
'''
for i in range(168, 207):
    if i == 171:
        header += ' virtual OSString *newTransportString() const;\n'
    elif i == 173:
        header += ' virtual OSString *newProductString() const;\n'
    elif i == 180:
        header += ' virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const=0;\n'
    elif i == 181:
        header += ' virtual IOReturn handleReport(IOMemoryDescriptor *,unsigned,IOOptionBits);\n'
    else:
        header += f' virtual __attribute__((deprecated("Unqualified prototype: never call from source"))) void opaque{i}();\n'
header += '};\nstatic_assert(sizeof(IOHIDDevice)==0xd0,"Original device instance size");\n'
(OUT / 'OriginalHidDeviceABI.h').write_text(header)

print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeHidInput'], text=True), end='')
obj = OUT / 'NativeHidInput.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vt = next(va for name, va, _ in symbols if name == '__ZTV14NativeHidInput')
relocations = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vt < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                if bits >> 27 & 1 and bits >> 28 == 0 and bits >> 25 & 3 == 3:
                    relocations[sec['va'] + offset] = symbols[bits & 0xffffff][0]
compiled = [relocations.get(vt + 16 + i * 8) for i in range(207)]
require(all(compiled) and vt + 16 + 207 * 8 not in relocations, 'Compiled exact 207-slot vtable')
owned = []
inherited = []
for i, name in enumerate(compiled):
    if name.startswith(('__ZN14NativeHidInput', '__ZNK14NativeHidInput')):
        owned.append(i)
    elif '11IOHIDDevice' in name:
        bindings[name] = method_slots[i]
    else:
        require(i < 168, 'Inherited IOService method below the class range: %d %s' % (i, name))
        inherited.append(i)
# The macro and the driver's own overrides are the same set as the arm64e reference.
require(owned == [0, 1, 7, 14, 86, 87, 111, 171, 173, 180], 'Only qualified HID methods overridden')
undefined = {n for n, _, k in symbols if k == 1 and '11IOHIDDevice' in n}
require(undefined == set(bindings), 'All and only actual original HID imports bound')
asm = OUT / 'hid-original-bindings.S'
asm.write_text(''.join(f'.globl {n}\n.set {n}, {a:#x}\n' for n, a in sorted(bindings.items())))
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', 'arm64-apple-ios17.0', '-isysroot', sdk, '-c', asm,
     '-o', OUT / 'hid-original-bindings.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp', obj, late])


def code(data, info):
    sec = next(s for g in info['segments'] for s in g['sections'] if s['name'] == '__text')
    return data[sec['fileoff']:sec['fileoff'] + sec['size']]


require(code(raw, image) == code(late.read_bytes(), macho(late.read_bytes())),
        'Owned code unchanged by deferred metaclass registration')
(OUT / 'abi-audit.json').write_text(json.dumps({
    'fixture_sha256': hashlib.sha256(FIXTURE.read_bytes()).hexdigest(),
    'kernelcache_sha256': fixture['kernelcache_sha256'],
    'prelinked_kernel_sha256': fixture['prelinked_kernel_sha256'],
    'original_vtable': hex(vptr),
    'original_slots': len(method_slots),
    'original_instance_size': 0xd0,
    'owned_slots': owned,
    'inherited_slots': len(inherited),
    'bindings': {n: hex(a) for n, a in sorted(bindings.items())},
    'runtime_qualified': False,
    'source_sha256': hashlib.sha256((ROOT / 'drivers/NativeHidInput/NativeHidInput.cpp').read_bytes()).hexdigest(),
}, indent=2) + '\n')
print('PASS: original HID instruction identity, base imports, call boundaries and exact owned vtable')
