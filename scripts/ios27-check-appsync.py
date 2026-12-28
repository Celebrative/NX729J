#!/usr/bin/env python3
"""Host-only verification of the iPhone17,1 iOS 27 AppSync inputs/build/staging.

Reads a mounted OS root read-only, verifies the four profile-pinned arm64e
Mach-O targets (SHA-256, Foundation injection layout, signing identifier,
CodeDirectory hash and full entitlements), optionally compares against the
iPadOS 27 OS root, and checks a built report/output directory.  It can also
audit the staged runtime addon/trust bundle, the kernel mount paths and a
packaged payload's kernel arguments without touching the OS root, the phone or
any runtime output.  Never writes into the OS root or runtime inputs.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import re
import struct
import subprocess
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEVICE = HERE.parent
WORK = HERE.parents[1]
UNIXNU = WORK / 'UniXNU'
sys.path.insert(0, str(UNIXNU / 'scripts/appsync'))
import build  # noqa: E402
from macho import add_dylib  # noqa: E402

IOS_PROFILE = 'ios-27.0.1-24A446-iphone16pro'
MACHO_MAGICS = (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf')
BUNDLES = (build.HELPER, build.SPRINGBOARD)
REQUIRED_FILES = {
    'lib/UniXNUAppSync.dylib',
    'lib/libunixnu-ldid.dylib',
    'libexec/unixnu-appinst',
    'libexec/installd',
    'libexec/backboardd',
    'helper/com.apple.MobileInstallationHelperService',
    'coreservices/SpringBoard.app/SpringBoard',
}
MOUNT_POINTS = {
    'appsync/lib/UniXNUAppSync.dylib': '/private/var/ngpu/appsync/lib',
    'appsync/libexec/unixnu-appinst': '/private/var/ngpu/appsync/libexec',
    'appsync/helper/UniXNUAppSync.runtime': '/private/var/ngpu/appsync/helper',
    'appsync/coreservices/SpringBoard.app/UniXNUAppSync.runtime': '/private/var/ngpu/appsync/coreservices',
}
APPINST_ENTITLEMENTS = {
    'application-identifier': 'org.unixnu.appinst',
    'platform-application': True,
    'com.apple.private.mobileinstall.allowedSPI': ['Install', 'InstallForLaunchServices'],
    'com.apple.security.exception.mach-lookup.global-name': ['com.apple.mobile.installd'],
}


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def jsonable(value):
    if isinstance(value, bytes):
        return {'hex': value.hex()}
    if isinstance(value, dict):
        return {str(k): jsonable(v) for k, v in value.items()}
    if isinstance(value, list):
        return [jsonable(v) for v in value]
    return value


def run_checked(args):
    return subprocess.run([str(a) for a in args], check=True, capture_output=True, text=True)


def macho_entries(root: Path, bundle: str):
    found = []
    for path in sorted((root / bundle).rglob('*')):
        if not path.is_file():
            continue
        with path.open('rb') as stream:
            magic = stream.read(4)
        if magic in MACHO_MAGICS:
            relative = path.relative_to(root / bundle).as_posix()
            found.append({'path': relative, 'file_sha256': sha(path.read_bytes())})
    return found


def inspect_os(root: Path, profile: str):
    spec = build.PROFILES[profile]
    version_file = root / 'System/Library/CoreServices/SystemVersion.plist'
    version = plistlib.loads(version_file.read_bytes()) if version_file.is_file() else {}
    targets = {}
    for source, (dest, pin) in spec['pins'].items():
        path = root / source
        data = path.read_bytes()
        if sha(data) != pin:
            raise SystemExit(f'{source}: SHA-256 does not match profile pin')
        magic, cpu, subtype, kind, count, size = struct.unpack_from('<6I', data)
        patched = add_dylib(data, build.DYLIB, pin)
        details = build.details(path)
        entitlements = build.entitlements(path)
        targets[source] = {
            'path': source,
            'inject_destination': dest,
            'size': len(data),
            'file_sha256': pin,
            'macho': {
                'magic': hex(magic), 'cpu': hex(cpu), 'subtype': hex(subtype),
                'filetype': kind, 'ncmds': count, 'sizeofcmds': size,
                'patched_size': len(patched),
                'foundation_command_replaced': patched.count(build.DYLIB.encode()) == 1,
            },
            'cdhash': details['cdhash'],
            'identifier': details['identifier'],
            'entitlements_sha256': sha(plistlib.dumps(entitlements, fmt=plistlib.FMT_XML, sort_keys=True)),
            'entitlements_count': len(entitlements),
            'entitlements': jsonable(entitlements),
        }
    bundles = {bundle: macho_entries(root, bundle) for bundle in BUNDLES}
    return {
        'root': str(root),
        'system_version': {k: version.get(k) for k in
                           ('ProductName', 'ProductVersion', 'ProductBuildVersion', 'SystemImageID')},
        'profile': profile,
        'product': spec['product'],
        'targets': targets,
        'bundle_machos': bundles,
    }


def entitlements_of(path: Path):
    result = run_checked(['codesign', '-d', '--entitlements', ':-', path])
    return plistlib.loads(result.stdout.encode()) if result.stdout.strip() else {}


def check_appsync_tree(appsync: Path, report: dict):
    """Paths, plists, entitlements and client integration of a built adapter."""
    files = report['files']
    for relative in REQUIRED_FILES:
        if relative not in files:
            raise AssertionError(f'AppSync report lacks required target {relative}')
    for prefix, directory in report['directories'].items():
        if prefix != 'appsync/' + directory or not (appsync / directory).is_dir():
            raise AssertionError(f'AppSync report directory mismatch: {prefix}')
    known = set(files) | {key[len('appsync/'):] for key in report['system_executables']}
    for directory in report['directories'].values():
        for path in (appsync / directory).rglob('*'):
            if not path.is_file():
                continue
            with path.open('rb') as stream:
                magic = stream.read(4)
            if magic in MACHO_MAGICS:
                relative = path.relative_to(appsync).as_posix()
                if relative not in known:
                    raise AssertionError(f'AppSync tree contains unverified Mach-O {relative}')
    helper = appsync / 'helper'
    helper_plist = plistlib.loads((helper / 'Info.plist').read_bytes())
    if (helper_plist.get('CFBundleExecutable') != 'com.apple.MobileInstallationHelperService' or
            helper_plist.get('CFBundleIdentifier') != 'com.apple.MobileInstallationHelperService' or
            helper_plist.get('CFBundlePackageType') != 'XPC!'):
        raise AssertionError('AppSync helper Info.plist does not describe MobileInstallationHelperService')
    if not (helper / helper_plist['CFBundleExecutable']).is_file():
        raise AssertionError('AppSync helper executable named by Info.plist is missing')
    sb = appsync / 'coreservices/SpringBoard.app'
    sb_plist = plistlib.loads((sb / 'Info.plist').read_bytes())
    if (sb_plist.get('CFBundleExecutable') != 'SpringBoard' or
            sb_plist.get('CFBundleIdentifier') != 'com.apple.springboard'):
        raise AssertionError('AppSync SpringBoard Info.plist does not describe SpringBoard')
    if (sb / sb_plist['CFBundleExecutable']).read_bytes() != (appsync / 'coreservices/SpringBoard.app/SpringBoard').read_bytes():
        raise AssertionError('AppSync SpringBoard bundle/executable mismatch')
    marker = (report['build'] + '\n').encode()
    for path in (helper / 'UniXNUAppSync.runtime', sb / 'UniXNUAppSync.runtime'):
        if not path.is_file() or path.read_bytes() != marker:
            raise AssertionError(f'AppSync runtime marker mismatch: {path}')
    for iphone_resource in ('DefaultIconState~iphone.plist', 'DefaultIconState-375w-667h~iphone.plist',
                            'DefaultIconState-414w-736h~iphone.plist'):
        if not (sb / iphone_resource).is_file():
            raise AssertionError(f'AppSync iPhone17,1 SpringBoard resource missing: {iphone_resource}')
    if (sb / 'DefaultIconState~ipad.plist').exists():
        raise AssertionError('AppSync SpringBoard tree is the iPad resource variant')
    # The injected adapter is loaded by every pinned system target through the
    # replaced Foundation dependency, and exports Foundation.
    out = run_checked(['otool', '-D', appsync / 'lib/UniXNUAppSync.dylib']).stdout.splitlines()
    if not any(line.strip() == build.DYLIB for line in out):
        raise AssertionError('AppSync adapter install name is not /usr/lib/UniXNUAppSync.dylib')
    out = run_checked(['otool', '-D', appsync / 'lib/libunixnu-ldid.dylib']).stdout.splitlines()
    if not any(line.strip() == '/usr/lib/libunixnu-ldid.dylib' for line in out):
        raise AssertionError('AppSync signer install name is not /usr/lib/libunixnu-ldid.dylib')
    for dest in ('libexec/installd', 'libexec/backboardd', 'helper/com.apple.MobileInstallationHelperService',
                 'coreservices/SpringBoard.app/SpringBoard'):
        linked = run_checked(['otool', '-L', appsync / dest]).stdout
        if build.DYLIB not in linked:
            raise AssertionError(f'AppSync target {dest} does not load {build.DYLIB}')
    exported = run_checked(['nm', '-gU', '-j', appsync / 'lib/libunixnu-ldid.dylib']).stdout.split()
    if exported != ['_unixnu_ldid_sign_bundle']:
        raise AssertionError('AppSync signer exports differ: ' + ' '.join(exported))
    appinst = appsync / 'libexec/unixnu-appinst'
    if struct.unpack_from('<II', appinst.read_bytes(), 4) != (0x0100000c, 0x80000002):
        raise AssertionError('AppSync unixnu-appinst is not an arm64e Mach-O')
    ents = entitlements_of(appinst)
    for key, expected in APPINST_ENTITLEMENTS.items():
        if ents.get(key) != expected:
            raise AssertionError(f'AppSync unixnu-appinst entitlement {key} differs: {ents.get(key)!r}')
    strings = run_checked(['strings', '-a', appinst]).stdout
    for selector in ('LSApplicationWorkspace', 'defaultWorkspace',
                     'installApplication:withOptions:error:',
                     '/System/Library/Frameworks/CoreServices.framework/CoreServices'):
        if selector not in strings:
            raise AssertionError(f'AppSync install client lacks {selector}')
    for injected in report['files']:
        if injected not in REQUIRED_FILES and not injected.startswith('coreservices/'):
            continue
        if injected.endswith(('/installd', '/backboardd', '/SpringBoard')) or '/helper/' in '/' + injected:
            if (appsync / injected).read_bytes()[:4] not in (b'\xcf\xfa\xed\xfe',):
                raise AssertionError(f'AppSync target is not a thin arm64e Mach-O: {injected}')
    return {
        'helper_executable': helper_plist['CFBundleExecutable'],
        'springboard_executable': sb_plist['CFBundleExecutable'],
        'springboard_product_resources': ['DefaultIconState~iphone.plist', 'DefaultIconState-375w-667h~iphone.plist',
                                          'DefaultIconState-414w-736h~iphone.plist'],
        'appinst_entitlements_verified': APPINST_ENTITLEMENTS,
        'adapter_load_path': build.DYLIB,
        'signer_install_name': '/usr/lib/libunixnu-ldid.dylib',
    }


def check_report(appsync: Path, ios_targets: dict|None):
    report = json.loads((appsync / 'report.json').read_text())
    assert (report['target'], report['build']) == ('ios27', '24A446')
    assert report['profile'] == IOS_PROFILE, report.get('profile')
    assert report['product'] == 'iPhone17,1'
    assert report['scope'] == 'all-user-bundles' and report['dynamic_user_trust'] and report['signature_repair']
    files = {}
    for relative, record in report['files'].items():
        path = appsync / relative
        actual = sha(path.read_bytes())
        assert actual == record['sha256'], relative
        details = build.details(path)
        assert details['identifier'] == record['identifier'], relative
        assert details['cdhash'] == record['cdhash'], relative
        files[relative] = {'sha256': actual, 'cdhash': details['cdhash'],
                           'identifier': details['identifier']}
    injected = {}
    if ios_targets is not None:
        for source, (dest, pin) in build.PROFILES[IOS_PROFILE]['pins'].items():
            target = appsync / dest
            assert sha(target.read_bytes()) == report['files'][dest]['sha256'], dest
            original = ios_targets[source]
            details = build.details(target)
            assert details['identifier'] == original['identifier'], dest
            assert jsonable(build.entitlements(target)) == original['entitlements'], dest
            injected[dest] = {'source': source, 'identifier': details['identifier'],
                              'cdhash': details['cdhash'],
                              'entitlements_preserved': True,
                              'source_entitlements_sha256': original['entitlements_sha256']}
    for relative, expected in report['system_executables'].items():
        name = relative.removeprefix('appsync/')
        actual = sha((appsync / name).read_bytes())
        assert actual == expected, relative
    tree = check_appsync_tree(appsync, report)
    return {
        'appsync': str(appsync),
        'report_profile': report['profile'],
        'report_product': report['product'],
        'report_target': report['target'],
        'report_build': report['build'],
        'files': files,
        'injected_entitlements_verified': injected,
        'system_executables': report['system_executables'],
        'tree_and_client_integration': tree,
    }


def parse_addon(path: Path):
    data = path.read_bytes()
    if data[:8] != b'NGPUADD2' or len(data) < 24:
        raise AssertionError(f'{path}: not an NGPUADD2 addon')
    count = struct.unpack_from('<I', data, 8)[0]
    if struct.unpack_from('<Q', data, 16)[0] != len(data):
        raise AssertionError(f'{path}: bad addon size')
    at, entries = 24, {}
    for _ in range(count):
        length, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        at += (packed + 7) & ~7
        if len(body) != size or name in entries:
            raise AssertionError(f'{path}: bad entry {name}')
        entries[name] = (mode, body)
    if at != len(data):
        raise AssertionError(f'{path}: trailing bytes')
    return entries


def parse_trust(path: Path):
    data = path.read_bytes()
    count = struct.unpack_from('<I', data)[0]
    starts = list(struct.unpack_from(f'<{count}I', data, 4)) + [len(data)]
    modules, hashes, per_module = [], set(), []
    for index in range(count):
        module = data[starts[index]:starts[index + 1]]
        version, _uuid, entries = struct.unpack_from('<I16sI', module)
        stride = {0: 20, 1: 22, 2: 24}[version]
        if len(module) != 24 + entries * stride:
            raise AssertionError(f'{path}: malformed trust module {index}')
        module_hashes = [module[24 + i * stride:44 + i * stride].hex() for i in range(entries)]
        hashes.update(module_hashes)
        per_module.append(module_hashes)
        modules.append(module)
    return modules, hashes, per_module


def check_runtime_staged(runtime: Path, appsync: Path, report: dict, ios_targets: dict|None):
    """Staged addon/trust path, mode, profile and kernel-mount integration."""
    runtime = runtime.resolve()
    addon = parse_addon(runtime / 'gpuaddon.bin')
    expected = {}
    for directory in report['directories'].values():
        base = appsync / directory
        for path in sorted(p for p in base.rglob('*') if p.is_file()):
            name = 'appsync/' + path.relative_to(appsync).as_posix()
            mode = 0o755 if os.access(path, os.X_OK) else 0o644
            expected[name] = (mode, path.read_bytes())
    staged_appsync = {name: (mode, body) for name, (mode, body) in addon.items() if name.startswith('appsync/')}
    if staged_appsync != expected:
        missing = sorted(set(expected) - set(staged_appsync))
        extra = sorted(set(staged_appsync) - set(expected))
        raise AssertionError(f'AppSync staged addon differs from build: missing={missing} extra={extra}')
    missing_required = sorted(REQUIRED_FILES - {name[len('appsync/'):] for name in staged_appsync})
    if missing_required:
        raise AssertionError(f'AppSync staged addon lacks {missing_required}')
    integration_path = runtime / 'appsync-integration.json'
    if not integration_path.is_file():
        integration_path = runtime / 'steps/04-appsync/integration.json'
    integration = json.loads(integration_path.read_text())
    original_count = integration['original_trust_modules']
    appended = integration['appended_cdhashes']
    modules, trust_hashes, per_module = parse_trust(runtime / 'owner-trust.bundle')
    if len(modules) != original_count + (1 if appended else 0):
        raise AssertionError('AppSync staged trust module count does not match integration record')
    if appended and sorted(per_module[-1]) != sorted(appended):
        raise AssertionError('AppSync appended trust module entries differ from integration record')
    original_modules = None
    base_trust = runtime / 'steps/03-audio/owner-trust.bundle'
    if base_trust.is_file():
        original_modules, _, _ = parse_trust(base_trust)
        if len(original_modules) != original_count or modules[:original_count] != original_modules:
            raise AssertionError('AppSync staging did not preserve original trust modules')
    for name, (_mode, body) in staged_appsync.items():
        if body[:4] in MACHO_MAGICS:
            source = appsync / name[len('appsync/'):]
            cdhash = build.details(source)['cdhash']
            if cdhash not in trust_hashes:
                raise AssertionError(f'AppSync staged code not in owner trust: {name} ({cdhash})')
    # Kernel runtime mount patch and boot-arg contract.
    mount_patch = (DEVICE / 'patches/xnu/sheng-ipados27/sheng-appsync-runtime.patch').read_text()
    for needle in ('/private/var/ngpu/appsync/lib', '/private/var/ngpu/appsync/libexec',
                   '/private/var/ngpu/appsync/helper', '/private/var/ngpu/appsync/coreservices',
                   '"/usr/lib/UniXNUAppSync.dylib"', '"/usr/libexec/unixnu-appinst"',
                   '"/usr/lib/dyld"', '"/usr/libexec/launchd_cache_loader"',
                   'com.apple.MobileInstallationHelperService.xpc/Info.plist',
                   'com.apple.MobileInstallationHelperService.xpc/UniXNUAppSync.runtime',
                   '"/System/Library/CoreServices/SystemVersion.plist"',
                   '"/System/Library/CoreServices/SpringBoard.app/UniXNUAppSync.runtime"'):
        if needle not in mount_patch:
            raise AssertionError(f'AppSync kernel runtime patch lacks {needle}')
    trust_patch = (DEVICE / 'patches/xnu/sheng-ipados27/sheng-appsync-user-trust.patch').read_text()
    for needle in ('appsync_trust_user_code', 'appsync_trust_user_code(path, tmp_blob.csb_cdhash',
                   'cs_hash_type(tmp_blob.csb_hashtype)', 'appsync=1'):
        if needle not in trust_patch:
            raise AssertionError(f'AppSync kernel user-trust patch lacks {needle}')
    inputs = json.loads((runtime / 'inputs.json').read_text()) if (runtime / 'inputs.json').is_file() else {}
    if inputs:
        if 'appsync' not in inputs.get('steps', []):
            raise AssertionError('AppSync missing from runtime-staging steps')
        missing_named = sorted(set(staged_appsync) - set(inputs.get('staged_addon_entries', [])))
        if missing_named:
            raise AssertionError('AppSync missing from runtime-staging entries: ' + ', '.join(missing_named[:4]))
    return {
        'runtime': str(runtime),
        'staged_appsync_files': len(staged_appsync),
        'required_paths_present': sorted(REQUIRED_FILES),
        'original_trust_modules': original_count,
        'original_trust_modules_equal_base': original_modules is not None,
        'appended_cdhashes': appended,
        'all_staged_code_in_trust': True,
        'mount_sources': sorted(MOUNT_POINTS.values()),
        'kernel_mount_patch_checked': True,
        'kernel_trust_patch_checked': True,
        'staging_steps': inputs.get('steps'),
    }


def check_payload_json(path: Path):
    payload = json.loads(path.read_text())
    args = payload.get('kernel_args', '')
    if isinstance(args, list):
        args = ' '.join(str(a) for a in args)
    tokens = str(args).split()
    if tokens.count('appsync=1') != 1 or any(token.startswith('appsync=') and token != 'appsync=1' for token in tokens):
        raise AssertionError('payload kernel_args must contain exactly appsync=1')
    return {
        'payload_json': str(path),
        'appsync_boot_arg': 'appsync=1',
        'launch_constraints_disabled': 'sheng-no-lc=1' in tokens,
        'kernel_args_bytes': len(str(args).encode()) + 1,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--os-root', type=Path, help='mounted iPhone17,1 iOS 27 OS root')
    parser.add_argument('--compare-os-root', type=Path, help='optional mounted iPadOS 27 OS root')
    parser.add_argument('--profile', default=IOS_PROFILE)
    parser.add_argument('--appsync', type=Path, help='built AppSync output directory with report.json')
    parser.add_argument('--runtime-staged', type=Path, help='staged runtime directory with gpuaddon.bin and owner-trust.bundle')
    parser.add_argument('--payload-json', type=Path, help='packaged payload.json for kernel_args verification')
    parser.add_argument('--output', type=Path, help='optional evidence JSON file')
    args = parser.parse_args()
    if not args.os_root and not args.appsync and not args.runtime_staged:
        parser.error('provide --os-root, --appsync or --runtime-staged')
    if args.runtime_staged and not args.appsync:
        parser.error('--runtime-staged requires --appsync')
    result = {
        'schema': 'nx729j-ios27-appsync-host-check-v1',
        'hardware_qualified': False,
        'phone_touched': False,
    }
    if args.os_root:
        result['ios'] = inspect_os(args.os_root.resolve(), args.profile)
    if args.compare_os_root:
        if not args.os_root:
            parser.error('--compare-os-root requires --os-root')
        ipados = inspect_os(args.compare_os_root.resolve(), build.DEFAULT_PROFILE)
        comparisons = {}
        for source in build.PROFILES[args.profile]['pins']:
            a, b = result['ios']['targets'][source], ipados['targets'][source]
            comparisons[source] = {
                'file_sha256_equal': a['file_sha256'] == b['file_sha256'],
                'identifier_equal': a['identifier'] == b['identifier'],
                'entitlements_equal': a['entitlements'] == b['entitlements'],
                'macho_equal': all(a['macho'][k] == b['macho'][k] for k in
                                   ('magic', 'cpu', 'subtype', 'filetype', 'ncmds', 'sizeofcmds')),
            }
        tree_differences = {}
        for bundle in BUNDLES:
            ios_tree = {p.relative_to(args.os_root / bundle).as_posix()
                        for p in (args.os_root / bundle).rglob('*') if p.is_file()}
            ipad_tree = {p.relative_to(args.compare_os_root / bundle).as_posix()
                         for p in (args.compare_os_root / bundle).rglob('*') if p.is_file()}
            tree_differences[bundle] = {
                'only_ios': sorted(ios_tree - ipad_tree),
                'only_ipados': sorted(ipad_tree - ios_tree),
                'common_file_bytes_equal': all(
                    (args.os_root / bundle / rel).read_bytes() == (args.compare_os_root / bundle / rel).read_bytes()
                    for rel in sorted(ios_tree & ipad_tree)),
            }
        result['ipados_comparison'] = {'targets': comparisons, 'bundle_tree_differences': tree_differences}
    ios_targets = result['ios']['targets'] if args.os_root else None
    report = None
    if args.appsync:
        report = json.loads((args.appsync / 'report.json').read_text())
        result['build'] = check_report(args.appsync.resolve(), ios_targets)
    if args.runtime_staged:
        result['runtime_staged'] = check_runtime_staged(args.runtime_staged.resolve(), args.appsync.resolve(),
                                                         report, ios_targets)
    if args.payload_json:
        result['payload'] = check_payload_json(args.payload_json.resolve())
    text = json.dumps(result, indent=2) + '\n'
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text)
    summary = {
        'passed': True,
        'profile': args.profile,
        'os_root_checked': bool(args.os_root),
        'targets': {k: {'file_sha256': v['file_sha256'], 'cdhash': v['cdhash'],
                        'identifier': v['identifier'],
                        'entitlements_sha256': v['entitlements_sha256'],
                        'entitlements_count': v['entitlements_count']}
                    for k, v in result.get('ios', {}).get('targets', {}).items()},
        'build': result.get('build', {}).get('report_profile'),
        'runtime_staged': bool(result.get('runtime_staged')),
        'payload_appsync_boot_arg': result.get('payload', {}).get('appsync_boot_arg'),
        'comparison': result.get('ipados_comparison', {}).get('targets'),
        'phone_touched': False,
    }
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
