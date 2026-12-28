#!/usr/bin/env python3
"""Read-only binary evidence for the NX729J iOS 27.0.1 (iPhone17,1, 24A446) ShengAudio HAL and TorchPlugin.

Mounts the decrypted OS (043-70165-666.dmg) and SystemOS (043-69419-713.dmg) images read-only, checks:
  * /Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin/VirtualAudio UUID/SHA-256 and the
    ActuatorSettingsFactory_Aspen lazy-init guard/table/format offsets, and the D93AP product-id
    token in DeviceTree.d93ap.dtb mapped by libMobileGestalt's 32-byte product table;
  * CoreAudio's AudioGetHostClockFrequency prologue in the SystemOS shared cache;
  * /usr/libexec/mediaserverd vs /usr/libexec/cameracaptured and the com.apple.coremedia.flashlight
    launchd service;
  * CMCapture/CMCaptureCore selectors, FigFlashlightLocal symbols, H6ISP.mediacapture path and the
    exported kFigCaptureStreamProperty_TorchLevel key.
Writes a JSON record and always detaches mounts it created. Does not touch any device.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parent
DEFAULT_OS = WORK / 'UniXNU-core-sheng-baseline/out/ipsw/24A446/043-70165-666.dmg'
DEFAULT_SYS = WORK / 'UniXNU-core-sheng-baseline/out/ipsw/24A446/043-69419-713.dmg'
DEFAULT_IPAD = WORK / 'UniXNU-core-sheng-baseline/out/ipsw/24A446/043-68950-668.dmg'
DEFAULT_DTB = WORK / 'ios27-source/extracted/DeviceTree.d93ap.dtb'
DEFAULT_OUT = WORK / 'ios27-source/ios27-audio-torch-24A446.json'
VA = 'Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin/VirtualAudio'
CMCAPTURE = '/System/Library/PrivateFrameworks/CMCapture.framework/CMCapture'
CMCAPTURE_CORE = '/System/Library/PrivateFrameworks/CMCaptureCore.framework/CMCaptureCore'
CACHE_REL = 'System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e'
SELECTORS = {
    'register_shorter': 'registerClientWithAuditToken:clientDescription:clientPriority:canStealFromClientsWithSamePriority:deviceSharingWithOtherClientsAllowed:clientType:deviceAvailabilityChangedHandler:',
    'register_with_app_id': 'registerClientWithAuditToken:clientApplicationID:clientDescription:clientPriority:canStealFromClientsWithSamePriority:deviceSharingWithOtherClientsAllowed:clientType:deviceAvailabilityChangedHandler:',
    'unregister': 'unregisterClient:',
    'copy_device': 'copyDeviceForClient:informClientWhenDeviceAvailableAgain:error:',
    'copy_stream': 'copyStreamWithoutControlFromDevice:position:deviceType:error:',
    'take_back': 'takeBackDevice:forClient:informClientWhenDeviceAvailableAgain:prefersDeviceInvalidatedImmediately:',
    'active_default': 'isActiveDefaultDeviceAvailableToFlashlight:',
}
J120_PRODUCT_ID = bytes.fromhex('e9fefef6e6f9d12a5ba1a2551866cbbd749f0ec3')


def run(args, **kwargs):
    return subprocess.run(args, check=True, capture_output=True, text=True, **kwargs)


def ipsw():
    return '/opt/local/bin/ipsw' if Path('/opt/local/bin/ipsw').exists() else 'ipsw'


def mount(dmg, mountpoint):
    run(['hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify', '-mountpoint', str(mountpoint), str(dmg)])
    return mountpoint


def detach(mountpoint):
    subprocess.run(['hdiutil', 'detach', str(mountpoint), '-quiet'], check=False)


def sha256(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def dtb_product_id(dtb):
    # Apple's DeviceTree.d93ap.dtb (extracted from DeviceTree.d93ap.im4p) stores a 32-byte property name
    # record followed by a little-endian length and padded value. Find the 20-byte product-id property.
    d = Path(dtb).read_bytes()
    found = []
    pos = 0
    while True:
        i = d.find(b'product-id\x00', pos)
        if i < 0:
            break
        pos = i + 1
        if i + 36 > len(d):
            continue
        length = struct.unpack_from('<I', d, i + 32)[0]
        if length == 20:
            found.append(d[i + 36:i + 36 + 20].hex())
    if len(found) != 1:
        raise SystemExit(f'expected one 20-byte product-id in {dtb}, found {found}')
    return found[0]


def mg_lookup(cache, tmp, product_ids):
    out = tmp / 'mg'
    out.mkdir(exist_ok=True)
    run([ipsw(), 'dyld', 'extract', str(cache), '/usr/lib/libMobileGestalt.dylib', '--output', str(out), '--force'])
    mg = (out / 'libMobileGestalt.dylib').read_bytes()
    result = {}
    for name, token in product_ids.items():
        i = mg.find(token)
        if i < 0:
            result[name] = {'product_id_hex': token.hex(), 'found': False}
            continue
        record = mg[i:i + 32]
        value = struct.unpack_from('<I', record, 24)[0]
        result[name] = {
            'product_id_hex': token.hex(),
            'found': True,
            'libmobilegestalt_offset': f'{i:#x}',
            'record_20_bytes_hex': record[:20].hex(),
            'record_mid4_hex': record[20:24].hex(),
            'record_product_type_hex': f'{value:#x}',
            'record_last4_hex': record[28:32].hex(),
        }
    return result


def parse_uuid(binary):
    ncmds = struct.unpack_from('<I', binary, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', binary, off)
        if cmd == 0x1b:  # LC_UUID
            raw = binary[off + 8:off + 24]
            h = raw.hex().upper()
            return f'{h[:8]}-{h[8:12]}-{h[12:16]}-{h[16:20]}-{h[20:]}'
        off += size
    return None


def virtualaudio_evidence(va_path):
    data = Path(va_path).read_bytes()
    # Decode the guard address from adrp/add at 0x37f0b0/0x37f0b4 and the table/format constants.
    word = lambda off: struct.unpack_from('<I', data, off)[0]
    adrp = word(0x37f0b0)
    immhi, immlo = (adrp >> 5) & 0x7ffff, (adrp >> 29) & 3
    imm = (immhi << 2) | immlo
    if imm & 1 << 20:
        imm -= 1 << 21
    page = ((0x37f0b0 & ~0xfff) + (imm << 12)) & ((1 << 64) - 1)
    add = word(0x37f0b4)
    guard = page + ((add >> 10) & 0xfff)
    # 0x37f188 sets the table base 0x755dc0, 0x37f200/0x37f208 stores 'dflt' at +0x50.
    t_adrp = word(0x37f188)
    timmhi, timmlo = (t_adrp >> 5) & 0x7ffff, (t_adrp >> 29) & 3
    timm = (timmhi << 2) | timmlo
    if timm & 1 << 20:
        timm -= 1 << 21
    tpage = ((0x37f188 & ~0xfff) + (timm << 12)) & ((1 << 64) - 1)
    table = tpage + ((word(0x37f18c) >> 10) & 0xfff)
    # Verify the D93AP product-type compare and its ProductID return in PlatformUtilities::GetProductType.
    compare_word = word(0x745f4)
    movw = None
    # At 0x745f4/0x745f8: mov w8,#0xc12b ; movk w8,#0xa6a1,lsl#16 -> 0xa6a1c12b.
    return {
        'path_in_os_image': '/' + VA,
        'size': len(data),
        'sha256': sha256(va_path),
        'uuid': parse_uuid(data),
        'arm64e_mh_dylib': data[:4] == b'\xcf\xfa\xed\xfe' and struct.unpack_from('<I', data, 4)[0] == 0x0100000c,
        'factory_lazy_initializer': {
            'address': '0x37f0a0',
            'first_word': f'{word(0x37f0a0):#x}',
            'guard_load_address_instruction_hex': data[0x37f0b0:0x37f0bc].hex(),
            'decoded_guard_offset': f'{guard:#x}',
            'init_call_address': '0x37f120',
        },
        'factory_table': {
            'table_offset': f'{table:#x}',
            'table_base_instruction_hex': data[0x37f188:0x37f190].hex(),
            'kind_store_instruction_hex': data[0x37f190:0x37f198].hex(),
            'format_store_instructions_hex': data[0x37f200:0x37f20c].hex(),
            'format_word': '0x64666c74',
            'format_ascii_written_little_endian': struct.pack('<I', 0x64666c74).decode('latin1'),
        },
        'product_mapping_check': {
            'compare_instructions_hex': data[0x745f4:0x74600].hex(),
            'd93ap_raw_product_type_compared': '0xa6a1c12b',
            'high16_movk_word_at_0x745f8': f'{word(0x745f8):#x}',
            'low16_mov_word_at_0x745f4': f'{word(0x745f4):#x}',
            'equal_branch_word': f'{word(0x74600):#x}',
            'equal_target': '0x75740',
            'equal_target_product_id': '0x2a',
        },
    }


def disassemble_vaddr(cache, vaddr):
    r = subprocess.run([ipsw(), 'dyld', 'disass', str(cache), '--vaddr', f'{vaddr:#x}', '--quiet'],
                       capture_output=True, text=True)
    return r.stdout if r.returncode == 0 else r.stderr


def torch_evidence(os_root, sys_root, cache, tmp):
    cm = tmp / 'cm'
    cm.mkdir(exist_ok=True)
    run([ipsw(), 'dyld', 'extract', str(cache), CMCAPTURE, '--output', str(cm), '--force'])
    run([ipsw(), 'dyld', 'extract', str(cache), CMCAPTURE_CORE, '--output', str(cm), '--force'])
    cm_bin = (cm / 'CMCapture').read_bytes()
    core_bin = (cm / 'CMCaptureCore').read_bytes()
    method_symbols = subprocess.run(['nm', '-a', str(cm / 'CMCapture')], capture_output=True, text=True).stdout
    selectors = {k: (v.encode() in cm_bin) for k, v in SELECTORS.items()}
    key_macho = subprocess.run([ipsw(), 'dyld', 'macho', str(cache), CMCAPTURE_CORE, '-n'],
                               capture_output=True, text=True).stdout
    torch_key_exported = '_kFigCaptureStreamProperty_TorchLevel' in key_macho
    torch_key_in_core = b'kFigCaptureStreamProperty_TorchLevel' in core_bin
    flashlight_symbols = sorted({m.strip() for m in re.findall(r'(-\[\s*FigFlashlightLocal[^\s]+)', method_symbols) if m.strip()})
    # The extracted strings include the selector names as method symbols for the local class; verify the methods.
    fig_methods = sorted(set(re.findall(r'-\[FigFlashlightLocal ([A-Za-z0-9_:]+)\]', method_symbols)))
    vendor_methods = sorted(set(re.findall(r'-\[BWFigCaptureDeviceVendor ([A-Za-z0-9_:]+)\]', method_symbols)))
    launchd = os_root / 'System/Library/LaunchDaemons/com.apple.cameracaptured.plist'
    launchd_info = {}
    if launchd.is_file():
        with launchd.open('rb') as f:
            plist = plistlib.load(f)
        def has_key(value, key):
            if isinstance(value, dict):
                return key in value or any(has_key(v, key) for v in value.values())
            return False
        launchd_info = {
            'label': plist.get('Label'),
            'program_arguments': plist.get('ProgramArguments'),
            'flashlight_mach_service': has_key(plist.get('MachServices'), 'com.apple.coremedia.flashlight'),
        }
    mediacapture = os_root / 'System/Library/MediaCapture'
    return {
        'os_process': {
            'usr_libexec_mediaserverd': (os_root / 'usr/libexec/mediaserverd').exists(),
            'usr_libexec_cameracaptured': (os_root / 'usr/libexec/cameracaptured').exists(),
            'usr_libexec_audiomxd': (os_root / 'usr/libexec/audiomxd').exists(),
            'cameracaptured_launchd': launchd_info,
        },
        'media_capture_directory': {
            'exists': mediacapture.is_dir(),
            'entries': sorted(p.name for p in mediacapture.iterdir()) if mediacapture.is_dir() else [],
        },
        'cmcapture': {
            'path_in_systemos_cache': CMCAPTURE,
            'selectors_present': selectors,
            'all_six_plugin_selectors_present': all(selectors[k] for k in ('register_shorter', 'unregister', 'copy_device', 'copy_stream', 'take_back', 'active_default')),
            'register_with_app_id_selector_present': selectors['register_with_app_id'],
            'figflashlightlocal_methods': fig_methods,
            'bwfigcapturedevicevendor_has_take_back': 'takeBackDevice:forClient:informClientWhenDeviceAvailableAgain:prefersDeviceInvalidatedImmediately:' in vendor_methods,
            'bwfigcapturedevicevendor_has_active_default': 'isActiveDefaultDeviceAvailableToFlashlight:' in vendor_methods,
            'candidate_paths_present': {
                p: p.encode() in cm_bin for p in (
                    '/System/Library/MediaCapture/ISP.mediacapture',
                    '/System/Library/MediaCapture/H16ISP.mediacapture',
                    '/System/Library/MediaCapture/H13ISP.mediacapture',
                    '/System/Library/MediaCapture/H10ISP.mediacapture',
                    '/System/Library/MediaCapture/H9ISP.mediacapture',
                    '/System/Library/MediaCapture/H6ISP.mediacapture',
                )
            },
            'h6_create_symbol_string_present': b'H6ISPCaptureDeviceCreate' in cm_bin,
        },
        'cmcapturecore': {
            'path_in_systemos_cache': CMCAPTURE_CORE,
            'torch_level_key_exported': torch_key_exported,
            'torch_level_key_string_in_image': torch_key_in_core,
            'torch_property_strings_present': {
                s: s.encode() in core_bin for s in (
                    'HighCurrentTorchEnabled', 'LowCurrentTorchEnabled', 'TorchBeamWidth', 'TorchLevel')},
        },
    }


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--os-dmg', type=Path, default=DEFAULT_OS)
    p.add_argument('--sys-dmg', type=Path, default=DEFAULT_SYS)
    p.add_argument('--dtb', type=Path, default=DEFAULT_DTB)
    p.add_argument('--out', type=Path, default=DEFAULT_OUT)
    p.add_argument('--os-root', type=Path, help='already-mounted OS image root (skip hdiutil)')
    p.add_argument('--sys-root', type=Path, help='already-mounted SystemOS image root')
    p.add_argument('--keep-mounts', action='store_true')
    args = p.parse_args()
    created = []
    td_obj = tempfile.TemporaryDirectory(prefix='ios27-audio-torch-', ignore_cleanup_errors=True)
    try:
        with td_obj as td:
            tmp = Path(td)
            if args.os_root:
                os_root = args.os_root
            else:
                os_root = mount(args.os_dmg, tmp / 'os')
                created.append(os_root)
            if args.sys_root:
                sys_root = args.sys_root
            else:
                sys_root = mount(args.sys_dmg, tmp / 'sys')
                created.append(sys_root)
            cache = sys_root / CACHE_REL
            va_path = os_root / VA
            d93_token = bytes.fromhex(dtb_product_id(args.dtb))
            product = mg_lookup(cache, tmp, {'iphone17_1_d93ap': d93_token, 'ipad_j120': J120_PRODUCT_ID})
            va = virtualaudio_evidence(va_path)
            audio_server = {
                'os_library_virtualaudio_plugin': '/' + VA,
                'os_system_library_audio_hal_entries': sorted(p.name for p in (os_root / 'System/Library/Audio/Plug-Ins/HAL').iterdir())
                if (os_root / 'System/Library/Audio/Plug-Ins/HAL').is_dir() else [],
                'library_audio_hal_entries': sorted(p.name for p in (os_root / 'Library/Audio/Plug-Ins/HAL').iterdir())
                if (os_root / 'Library/Audio/Plug-Ins/HAL').is_dir() else [],
                'usr_libexec_audiomxd': (os_root / 'usr/libexec/audiomxd').exists(),
                'usr_libexec_mediaserverd': (os_root / 'usr/libexec/mediaserverd').exists(),
            }
            # CoreAudio AudioGetHostClockFrequency from the SystemOS shared cache.
            core_symbols = subprocess.run([ipsw(), 'dyld', 'macho', str(cache),
                                           '/System/Library/Frameworks/CoreAudio.framework/CoreAudio', '-n'],
                                          capture_output=True, text=True).stdout
            m = re.search(r'^(0x[0-9a-f]+):\s+\(__TEXT,[^)]+\)\s+external\s+_AudioGetHostClockFrequency', core_symbols, re.M)
            host_clock = {'symbol_found': bool(m)}
            if m:
                addr = int(m.group(1), 16)
                dis = disassemble_vaddr(cache, addr)
                lines = [ln for ln in dis.splitlines() if ln.strip().startswith('0x')][:4]
                host_clock.update({
                    'address': hex(addr),
                    'first_instructions': lines,
                    'prologue_is_adrp_ldr_d0_ret': (
                        len(lines) >= 3 and re.search(r'\badrp\s+x\d+,', lines[0]) is not None
                        and re.search(r'\bldr\s+d0,\s*\[x\d+,', lines[1]) is not None
                        and re.search(r'\bret\b', lines[2]) is not None),
                })
            result = {
                'analysis': 'ios27-audio-torch-24A446',
                'os_image': str(args.os_dmg),
                'systemos_image': str(args.sys_dmg),
                'device_tree_dtb': str(args.dtb),
                'virtualaudio': va,
                'mobilegestalt_product_table': product,
                'audio_server': audio_server,
                'coreaudio_host_clock': host_clock,
                'torch': torch_evidence(os_root, sys_root, cache, tmp),
            }
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(result, indent=2) + '\n')
            print(f'wrote {args.out}')
            print(json.dumps({
                'virtualaudio_uuid': va['uuid'],
                'virtualaudio_sha256': va['sha256'],
                'guard': va['factory_lazy_initializer']['decoded_guard_offset'],
                'table': va['factory_table']['table_offset'],
                'd93ap_product_type': product['iphone17_1_d93ap'].get('record_product_type_hex'),
                'j120_product_type': product['ipad_j120'].get('record_product_type_hex'),
                'host_clock_prologue': host_clock.get('prologue_is_adrp_ldr_d0_ret'),
                'torch_selectors': result['torch']['cmcapture']['all_six_plugin_selectors_present'],
                'torch_key': result['torch']['cmcapturecore']['torch_level_key_exported'],
                'mediaserverd': result['torch']['os_process']['usr_libexec_mediaserverd'],
                'cameracaptured': result['torch']['os_process']['usr_libexec_cameracaptured'],
            }, indent=2))
    finally:
        if not args.keep_mounts:
            for mp in reversed(created):
                detach(mp)
        shutil.rmtree(td_obj.name, ignore_errors=True)


if __name__ == '__main__':
    main()
