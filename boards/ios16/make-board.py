#!/usr/bin/env python3
"""Turn the working 17.7.11 droidvm board into the iOS 16 one, in place.

    boards/ios16/make-board.py UniXNU-droidvm

Why derive instead of shipping a board.toml: every field this board keeps is a field
that is already known to boot, so the diff against a working board stays visible and
small.  Everything specific to 20H392 is listed below and nothing else is touched.

Values and where they come from (see hy4/ios16/PROGRESS.md):
  [ipsw]                  20F66 / iPhone10,3 / d22ap (board 6, the Qualcomm iPhone X),
                          fetch = KernelCache + DeviceTree + StaticTrustCache +
                          Cryptex1,SystemTrustCache; the last one is the 1.5 KB SystemOS
                          trust cache, not the 2.7 GB volume, so a kernel-only build
                          still pulls ~18 MB
  [ipsw.sha256]           the four members measured 2026-12-08 against 032-85130; keys
                          are basenames because unixnu's ipsw.py looks a member up as
                          Path(name).name
  [kernel] defconfig      ios16_defconfig (ported from whyred_defconfig)
  [kernel] archives       build-droidvm-all.py's REFERENCE_ARCHIVES: no storage,
                          no display, no owner root -- this run only wants a kernel
  [kernel.prelink]        the decompressed 20F66 arm64 slice (e6fa7559…), no AMFI
                          initializer (none measured for this kernelcache; the 20H392
                          one is version bound), and the same 30 roots as 20H392 (no
                          codeless IOHIDEventDriver, which the 17.7.11 board does list)
  [payload.adt]           iPhone10,3 identity read from the IPSW's own device tree
  [payload]/[adt]         identity only; the volume UUID is a seed output, never
                          copied from another board
"""
import sys
import tomllib
from pathlib import Path

IPSW_OLD = '''url = "https://updates.cdn-apple.com/2025SpringFCS/fullrestores/122-77166/DCA6CFE8-90E9-4B92-880D-3DE171798E40/iPad_Pro_HFR_17.7.11_21H461_Restore.ipsw"
product = "iPad7,1"
version = "17.7.11"
build = "21H461"
device_class = "j120ap"
chip_id = 0x8011
board_id = 12
fetch = ["KernelCache", "DeviceTree", "StaticTrustCache", "Cryptex1,SystemTrustCache", "Cryptex1,AppOS", "Cryptex1,AppTrustCache"]'''

IPSW_NEW = '''url = "https://updates.cdn-apple.com/2023SpringFCS/fullrestores/032-85130/6AB0D10A-8AF9-4F6C-8CF5-A1B315CABE88/iPhone10,3,iPhone10,6_16.5_20F66_Restore.ipsw"
product = "iPhone10,3"
version = "16.5"
build = "20F66"
device_class = "d22ap"
chip_id = 0x8015
board_id = 6
# Cryptex1,SystemTrustCache is the SystemOS volume's 1.5 KB trust cache
# (Firmware/096-04666-078.dmg.trustcache), not its 2.7 GB dmg: the volume itself is only
# fetched in the payload step, so a kernel-only build still pulls ~18 MB.
fetch = ["KernelCache", "DeviceTree", "StaticTrustCache", "Cryptex1,SystemTrustCache"]'''

PIN_OLD = '''"044-76040-038.dmg" = "3f99b859c9728379110b66657c7b15285bcb1925ad8b5726542e2cdcf8b1028d"
"044-76034-038.dmg" = "b4908cde41d23e6bc05e6af51a2c9eeb00cf0f863a6a18b1600c96a3fd70414f"'''

PIN_NEW = '''# Measured 2026-12-08 against 032-85130 by streaming the zip members; the whole archive
# hashes to c1091c401f67e3aa7cdfeb2cc19e6c79be3c957aae4e097a019e9ccea07d52f2. Keys are
# basenames, because unixnu's ipsw.py pins with Path(name).name and a full path would match
# nothing, leaving the pin silently ineffective. The last two are the OS and
# Cryptex1,SystemOS trust caches the payload step consumes.
"kernelcache.release.iphone10b" = "f753edf09be3cf2b21f4dead9deb44809d1f7f0efe8fb94c767ff500dc763fc1"
"DeviceTree.d22ap.im4p" = "51e7e42b74fb5e4cf5c7c1eed30b3d79ec829edfe8c0884c2e7839ddf62a4853"
"096-04088-077.dmg.trustcache" = "df0f60fd05b7c312ad0fddb5c85d8adf97b487e8500518337bc4cbde3ca73ea7"
"096-04666-078.dmg.trustcache" = "501fa23c4620e68e48b91bd2ba8d74251d4fbe37147290650cf717bbef619616"'''

ARCHIVES_NEW = '''archives = [
  # Only what this board's defconfig actually links. ios16_defconfig says storage, display,
  # GPU and owner-root are separate (later) steps, so the iOS 17 board's 15-entry list does
  # not apply here. In particular audit-storage-interface-static.py qualifies the Darwin 23
  # original kernelcache (fixed SHA + 190-slot dispatch shape) and needs a prelink plan from
  # a second "reference candidate" kernel -- neither exists for iOS 16. Everything that
  # consumed its output (virtio/ram bindings, verified-root probe, gpu, legacy display) is
  # therefore out too. The one exception is the bare VirtIO block transport itself: it does
  # not consume the audit, it is what the audit would have been an audit *of*. See the note
  # on its entry below.
  #
  # The first six all built successfully once 8796 was taught `-MJ $(@:o=o.json)`
  # (fixup-8796.py writes the per-object compile records the archive builders replay).
  "build-corecrypto-14.py",
  "build-corecrypto-14.py --namespace",
  "build-arm-driver.py ArmDTPlatform",
  "build-arm-driver.py ArmCpu",
  "build-arm-driver.py NativeAES",
  "build-native-aes-bindings.py",
  # Storage. The defconfig turns XNU_NATIVE_VIRTIO_BLOCK on, and the link force-loads
  # build/virtio-mmio-block/libVirtioMmioBlock.a, so that archive has to exist first.
  # Deliberately the bare transport, without --verified-root and without
  # build-native-virtio-bindings.py: the binding step rewrites the driver's vtable into
  # the reference candidate's 190-slot IOStorage dispatch shape, and that candidate is a
  # Darwin 23 artifact (the comment above audit-storage-interface-static.py says why it
  # cannot be produced here). The driver itself only needs standard IOKit headers, and
  # compiling it against this tree's own IOPlatformExpert.cpo.json is what makes its
  # vtable match 8796's IOBlockStorageDevice instead of 10063's.
  #
  # Not "build-arm-driver.py <name>" directly: run62 passed VirtioMmioBlock and the tree's
  # components.toml answered `invalid choice` (its ids are still the legacy Native* names,
  # and its output path is build/native-virtio-block/), while the tree's kernel script asks
  # for build/virtio-mmio-block/. boards/ios16/build-virtio-archive.py resolves the id from
  # that same catalog, builds through that same build-arm-driver.py, and leaves both paths
  # in place, so the entry works whichever snapshot the tree was assembled from.
  "build-virtio-archive.py",
  "build-libpthread-kernel.py",
  # Display. build-native-legacy-display.py is the DroidVM cut of sheng's builder: the GOP
  # framebuffer backend (NativeLegacyDisplay/NativeGOPPresenter), the HID source and the
  # key-store event service. The kernel script force-loads
  # build/native-legacy-display/libNativeLegacyDisplay.a whenever
  # CONFIG_XNU_NATIVE_LEGACY_DISPLAY is on, and that is what gives backboardd an
  # IOFramebuffer to attach to -- without it SpringBoard starts and dies because there is
  # no display server to talk to.
  #
  # OFF IN ROUND 1. Its audit binds the archive to the original IOMobileGraphicsFamily
  # class of a prelinked reference kernel built WITHOUT the display backend (the same
  # chicken-and-egg as audit-storage-interface-static.py above, which is why this board's
  # storage entry is the bare transport), and no 20F66 candidate exists yet. Round 1
  # produces that candidate; round 2 is the commit that restores this line and points
  # DISPLAY_REF_RUN at round 1's kernel artifact.
  # "build-native-legacy-display-ios16.py",
]'''

BOARD_NAME_OLD = 'name = "droidvm"\nsoc = "crosvm-gunyah"\ndescription = "DroidVM guest (crosvm on Gunyah)"'
BOARD_NAME_NEW = 'name = "ios16"\nsoc = "crosvm-gunyah"\ndescription = "DroidVM guest (crosvm on Gunyah), iOS 16.5 (20F66), iPhone X (iPhone10,3 / d22ap)"'


def main():
    device = Path(sys.argv[1] if len(sys.argv) > 1 else 'UniXNU-droidvm')
    path = device / 'board.toml'
    text = path.read_text()

    def sub(old, new):
        nonlocal text
        if old not in text:
            raise SystemExit('board.toml: anchor missing: %r' % old[:70])
        text = text.replace(old, new, 1)

    sub(BOARD_NAME_OLD, BOARD_NAME_NEW)
    sub(IPSW_OLD, IPSW_NEW)
    sub(PIN_OLD, PIN_NEW)
    sub('defconfig = "droidvm_defconfig"', 'defconfig = "ios16_defconfig"')

    # The patch series is the part of a board that cannot be derived: UniXNU's arch profile
    # ships one list written against xnu-10063, and applying that plus whyred's device list
    # stacks two generations of patches on a 8796 tree (that is what kept failing: pmap.c and
    # the firehose headers are only consistent in one of them). N1709's series *is* the arm64
    # list adapted to 8796 -- it replaces the entries that moved and names the four it omits --
    # so this board takes that list alone.
    sub('defconfig = "ios16_defconfig"',
        'defconfig = "ios16_defconfig"\npatch_series = ["device:patches/xnu/series"]')

    # ARTIFACT NAME -- derived from the two makefiles, not inherited from the 17.7.11 board.
    # xnu-10063's MakeInc.kernel links "$(KERNEL_FILE_NAME).unstripped.noctf" (raw, no CTF),
    # copies that to ".unstripped" only after merging CTF, and strips to "$(KERNEL_FILE_NAME)".
    # xnu-8796's MakeInc.kernel links ".unstripped" directly and documents five outputs, none
    # of them .noctf.  So .noctf is 10063's name for the raw kernel and 8796 spells it
    # .unstripped; inherit the 17.7.11 pin and prelink looks for a file this tree never writes
    # (that is what run50 stopped on).  prelink consumes the raw kernel, so on 8796 that is
    # the plain .unstripped file.
    sub('kernel = "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf"',
        'kernel = "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped"')

    start = text.index('archives = [')
    end = text.index('\n]', start)
    text = text[:start] + ARCHIVES_NEW + text[end + 2:]

    # Measured on the 20F66 kernelcache's single arm64 fat slice: that is what ipsw.py writes
    # to kernelcache.decompressed, not the whole fat image (which hashes to 6a6f5001…).
    sub('kernelcache_sha256 = "f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7"',
        'kernelcache_sha256 = "e6fa75598f47b5a9460a60913e2ac8e4cd6cd60eb475bb31da65b68ffbcfdad5"')
    # Left unset on purpose: no address has been measured for the 20F66 kernelcache, and the
    # 20H392 (0xfffffff005703c54) and 17.7.11 (0xfffffff005ab4ae0) values are version bound.
    # emit_prelink skips the pre-lockdown call when it is absent; AMFI still starts through
    # its ordinary routine.
    sub('early_security_init = "com.apple.driver.AppleMobileFileIntegrity=0xfffffff005ab4ae0"',
        '# "early_security_init" = "com.apple.driver.AppleMobileFileIntegrity=<unslid __TEXT_EXEC address>"\n'
        '# Unset: no address measured for the 20F66 kernelcache. See this file\'s header.')
    # 17.7.11 ships 31 roots; S7's real iOS 16 profile ships 30 (no codeless IOHIDEventDriver).
    sub('  "com.apple.iokit.IOHIDEventDriver",\n', '')

    sub('root_match_volume_uuid = "04769D26-2CA0-4825-B443-E2E5F88300F2"   # the original OS volume',
        'root_match_volume_uuid = "TODO"   # seed output; never copy another board value')
    # Identity: keep --ipad-identity. make-droidvm-adt.py refuses --identity-tree without it,
    # and the flag is what makes the ADT carry a real identity instead of "droidvm-first-boot"
    # with no target-type. What changes is where the identity comes from: the target OS's own
    # device tree rather than the iPad7,1 fallback. unixnu runs the tool with cwd=<tree>, so the
    # path is tree-relative; the workflow stages the fetched tree at .cache/firmware/.
    sub('ipad_identity = true',
        'ipad_identity = true   # with --identity-tree below: the ADT tool requires both')
    sub('tool_args = ["--dynamic", "--boot-video-mib", "8", "--reclaim-memory", "--display-gamut", "sRGB"]',
        'tool_args = ["--dynamic", "--boot-video-mib", "8", "--reclaim-memory", "--display-gamut", "sRGB",\n'
        '             # iPhone10,3 (D22AP): model, target-type, board name and /product (product-name,\n'
        '             # artwork-device-idiom/subtype, artwork-scale-factor, product-id) come from the\n'
        '             # IPSW\'s own device tree, not from the iPad7,1 fallback.\n'
        '             "--identity-tree", ".cache/firmware/DeviceTree.d22ap.im4p"]')
    sub('chip_id = "8011"                     # iPad7,1 (A10X), as board [ipsw] chip_id',
        'chip_id = "8015"                     # iPhone10,3 (A11), as board [ipsw] chip_id')

    path.write_text(text)

    board = tomllib.loads(text)
    assert board['kernel']['defconfig'] == 'ios16_defconfig'
    # The one field that must NOT follow the 17.7.11 board: 8796 writes no .noctf file.
    assert board['kernel']['prelink']['kernel'].endswith('.unstripped'), board['kernel']['prelink']['kernel']
    assert len(board['kernel']['prelink']['roots']) == 30, len(board['kernel']['prelink']['roots'])
    assert board['kernel']['prelink']['kernelcache_sha256'].startswith('e6fa7559')
    # Unset, and the absence is the assertion: a value here would be a fabricated address.
    assert 'early_security_init' not in board['kernel']['prelink'], board['kernel']['prelink'].get('early_security_init')
    assert board['ipsw']['build'] == '20F66' and board['ipsw']['device_class'] == 'd22ap'
    assert board['ipsw']['product'] == 'iPhone10,3' and board['ipsw']['board_id'] == 6
    assert board['ipsw']['version'] == '16.5'
    # Every pin key must be a basename, or unixnu's Path(name).name lookup misses it silently.
    assert all('/' not in key for key in board['ipsw']['sha256']), board['ipsw']['sha256']
    # The ADT must take its identity from the target OS's tree, and keep --ipad-identity.
    adt = board['payload']['adt']
    assert adt['ipad_identity'] is True, adt.get('ipad_identity')
    assert '--identity-tree' in adt['tool_args'], adt['tool_args']
    assert adt['tool_args'][adt['tool_args'].index('--identity-tree') + 1].endswith('DeviceTree.d22ap.im4p')
    assert adt['chip_id'] == '8015', adt.get('chip_id')
    print('board %s: %s %s, roots %d, archives %d, fetch %s' % (
        board['board']['name'], board['ipsw']['product'], board['ipsw']['build'],
        len(board['kernel']['prelink']['roots']), len(board['kernel']['archives']),
        board['ipsw']['fetch']))


if __name__ == '__main__':
    main()
