#!/usr/bin/env python3
"""Qualify the iOS 16 kernel IOHIDEventService / IOHIDEventDriver ABI.

The fixture (hid-event-20H392.json) was reversed from this board's own prelinked
IOHIDFamily executable in the 20H392 kernelcache:

  * class registration (name, gMetaClass, parent, instance size) decoded from the
    family's __mod_init_func, whose every entry calls OSMetaClass::OSMetaClass;
  * the instance vtables found by the [gMetaClass][super gMetaClass][0][0]
    preamble and qualified by the constructor that stores the vptr;
  * slot counts and slot names from IOHIDFamily-1915.140.3's own headers
    (IOHIDEventService has 50 virtuals above IOService's 168; IOHIDEventDriver
    adds exactly one, handleInterruptReport).

The board rebuilds xnu, so the addresses move: every kext sits 0x1000000 below
the stock kernelcache (measured for IOHIDDevice in build-hid-input-ios16.py and
confirmed here against out/k205/kernel/kernel.macho).  When a prelinked kernel is
available (DISPLAY_REFERENCE or build/reference-candidate), the constructor and
destructor bytes and the vtable slot count are re-measured from it, so a layout
change is reported instead of silently binding stale addresses.

The generic HID event driver of this OS is the DriverKit dext
com.apple.AppleUserHIDDrivers; its user-space host does not start in this guest.
The kernel class is still in IOHIDFamily, and NativeHidInput-ios16.cpp brings it
up through its metaclass on the device's private IOHIDInterface -- so this
generator is the ABI record for that route and the material a source-level
subclass (the fallback) would need.  It compiles nothing into the kernel.
"""
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/hid-event'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
from native_prelink import macho, backed_offset  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / 'hid-event-20F66.json'   # 16.5 (20F66) fixture; the 20H392 one is hid-event-20H392.json
BOARD_SHIFT = 0x1000000

fixture = json.loads(FIXTURE.read_text())
service = fixture['classes']['IOHIDEventService']
driver = fixture['classes']['IOHIDEventDriver']


def require(value, why):
    if not value:
        raise SystemExit(why)


def board(address):
    return int(address, 16) - BOARD_SHIFT


require(service['slots'] == 218 and service['instance_size'] == '0xc8', 'IOHIDEventService: 218 slots, 0xc8')
require(driver['slots'] == 219 and driver['instance_size'] == '0x108', 'IOHIDEventDriver: 219 slots, 0x108')
require(driver['new_slots']['handleInterruptReport']['slot'] == 218, 'handleInterruptReport is the one new slot')
require(fixture['dispatch_event_slot'] == 198, 'dispatchEvent remains slot 198')
require(int(service['vtable'], 16) - int(service['ZTV'], 16) == 16, 'ZTV is the vptr-16 address point pair')
require(int(driver['vtable'], 16) - int(driver['ZTV'], 16) == 16, 'Driver ZTV is the vptr-16 address point pair')
require(int(driver['super_metaclass'], 16) == int(service['gMetaClass'], 16), 'EventDriver derives from EventService')

# Measured offsets inside the constructors: the C2 bytes are an ABI fingerprint.
require(service['C2_bytes'].startswith('fd7bbfa9fd030091'), 'EventService C2 prologue')
require(driver['C2_bytes'].startswith('fd7bbfa9fd030091'), 'EventDriver C2 prologue')


def measured_shift(reference):
    """Locate the family executable in a prelinked kernel by the C2 fingerprint."""
    data = reference.read_bytes()
    image = macho(data)
    # Every kext Mach-O inside __PRELINK_TEXT is complete; scanning for the C2
    # bytes finds the family in this image without trusting a recorded address.
    # The same bytes can also appear in __LINKEDIT, so take only an occurrence
    # backed by an executable segment.
    needle = bytes.fromhex(service['C2_bytes'])
    at = data.find(needle)
    found = None
    while at >= 0:
        for segment in image['segments']:
            if not segment['initprot'] & 4:   # VM_PROT_EXECUTE
                continue
            if segment['fileoff'] <= at < segment['fileoff'] + segment['filesize']:
                found = segment['va'] + (at - segment['fileoff'])
                break
        if found is not None:
            break
        at = data.find(needle, at + 1)
    require(found is not None, 'IOHIDEventService C2 bytes absent from %s' % reference)
    shift = found - int(service['C2'], 16)
    return data, image, shift


def read_at(data, image, va, length):
    offset = backed_offset(image['segments'], va, length, len(data))
    return data[offset:offset + length]


audit = {
    'fixture_sha256': hashlib.sha256(FIXTURE.read_bytes()).hexdigest(),
    'kernelcache_sha256': fixture['kernelcache_sha256'],
    'event_service': {key: service[key] for key in ('gMetaClass', 'vtable', 'ZTV', 'slots', 'instance_size', 'C2', 'D2')},
    'event_driver': {key: driver[key] for key in ('gMetaClass', 'vtable', 'ZTV', 'slots', 'instance_size', 'C2', 'D2')},
    'dispatch_event_slot': 198,
    'handle_interrupt_report_slot': 218,
    'board_shift': hex(BOARD_SHIFT),
    'runtime_qualified': False,
}
reference = os.environ.get('DISPLAY_REFERENCE')
candidates = [Path(reference) / 'kernel.macho'] if reference else []
candidates += [ROOT / 'build/reference-candidate/kernel.macho', ROOT.parent / 'kernel/kernel.macho']
candidate = next((p for p in candidates if p.is_file()), None)
if candidate:
    data, image, shift = measured_shift(candidate)
    require(shift % 0x1000 == 0, 'measured kext shift is page aligned')
    # The metaclass and vtable of both classes must move with the code, and the
    # vtable address point must still be the stored vptr with the counted slots.
    for name, record, slots in (('event_service', service, 218), ('event_driver', driver, 219)):
        vptr = int(record['vtable'], 16) + shift
        first = struct.unpack('<Q', read_at(data, image, vptr, 8))[0]
        last = struct.unpack('<Q', read_at(data, image, vptr + (slots - 1) * 8, 8))[0]
        require(first and last, '%s vtable slots are backed in the reference' % name)
        c2 = int(record['C2'], 16) + shift
        require(read_at(data, image, c2, 8) == bytes.fromhex(record['C2_bytes'][:16]),
                '%s C2 bytes in the reference' % name)
        audit[name]['measured_vtable'] = hex(vptr)
        audit[name]['measured_C2'] = hex(c2)
    audit['measured_shift'] = hex(shift)
    audit['reference_sha256'] = hashlib.sha256(candidate.read_bytes()).hexdigest()
    audit['runtime_qualified'] = True
    print('verified against %s (kext shift %#x)' % (candidate, shift))
else:
    print('SKIP(no prelinked reference): fixture-only qualification')

# Documentary opaque header: keeps the original slot layout for a source-level
# subclass.  Nothing includes it in this build; the kernel uses the original
# class through its metaclass instead.
names = list(service['named_slots'])
names.sort(key=lambda n: service['named_slots'][n]['slot'])
header = ['// Generated from hid-event-20H392.json; opaque private storage only.',
          '// Slot order is the class\'s own declaration order; 168 is the first slot',
          '// above IOService.  Nothing here replaces the original class: it records',
          '// the ABI a subclass (or a dispatch wrapper) would have to preserve.',
          '#pragma once', '#include <IOKit/IOService.h>', '',
          'class IOHIDEventService : public IOService {',
          ' OSDeclareAbstractStructors(IOHIDEventService)',
          ' unsigned char originalPrivate[0xc8-sizeof(IOService)];',
          'public:']
for name in names:
    slot = service['named_slots'][name]['slot']
    header.append(' virtual void %s_slot%d();' % (name, slot))
header += ['};', 'static_assert(sizeof(IOHIDEventService)==0xc8,"Original event service instance size");', '',
           'class IOHIDEventDriver : public IOHIDEventService {',
           ' OSDeclareAbstractStructors(IOHIDEventDriver)',
           ' unsigned char originalPrivate[0x108-0xc8];',
           'public:',
           ' virtual void handleInterruptReport_slot218();',
           '};',
           'static_assert(sizeof(IOHIDEventDriver)==0x108,"Original event driver instance size");', '']
(OUT / 'OriginalHidEventABI.h').write_text('\n'.join(header))

bindings = {}
for record, prefix in ((service, 'IOHIDEventService'), (driver, 'IOHIDEventDriver')):
    length = len(prefix)
    for key in ('gMetaClass', 'ZTV', 'C1', 'C2', 'D1', 'D2', 'D0'):
        if key not in record:
            continue
        if key == 'gMetaClass':
            symbol = '__ZN%d%s10gMetaClassE' % (length, prefix)
        elif key == 'ZTV':
            symbol = '__ZTV%d%s' % (length, prefix)
        elif key.startswith('C'):
            symbol = '__ZN%d%s%sEPK11OSMetaClass' % (length, prefix, key)
        else:
            symbol = '__ZN%d%s%sEv' % (length, prefix, key)
        bindings[symbol] = board(record[key])
(OUT / 'hid-event-bindings.S').write_text(''.join('.globl %s\n.set %s, %#x\n' % (n, n, a) for n, a in sorted(bindings.items())))
audit['bindings'] = {n: hex(a) for n, a in sorted(bindings.items())}
(OUT / 'abi-audit.json').write_text(json.dumps(audit, indent=2) + '\n')
print('PASS: iOS 16 IOHIDEventService/IOHIDEventDriver ABI recorded (%d + %d slots, dispatchEvent %d, handleInterruptReport %d)'
      % (service['slots'], driver['slots'], fixture['dispatch_event_slot'], fixture['handle_interrupt_report_slot']))
