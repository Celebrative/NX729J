"""Build an isolated r73 camera candidate; never stage it in the runtime."""
from pathlib import Path
import subprocess as sp
import tempfile
import os
import hashlib
import struct
import sys

here = Path(__file__).resolve().parent
root = here.parents[1]
device = here.parent
workspace = next(p for p in here.parents if (p / 'work/ios27-source').is_dir())
ref = workspace/'work/device-current'
import re as _re
_build_root = max(workspace.glob('out/nx729j-ios27-r*-build/unixnu'), key=lambda p: int(_re.search(r'-r(\d+)-build', str(p)).group(1)))
soc = next((_build_root/'feeds').glob('UniXNU-sm8550-common-*/kits/Sm8550Platform'))
isp = ref/'camera-isp-port'
sensor = ref/'camera-gn5-port'
torch = device/'package/PaganiTorch/ios/TorchPlugin.m'
source_mode = os.environ.get('NX729J_GN5_SOURCE', 'real')
if source_mode not in ('real', 'synthetic'):
    raise SystemExit('NX729J_GN5_SOURCE must be real or synthetic')
provider_dir = os.environ.get('NX729J_GN5_PROVIDER_DIR', 'r149-provider')
out = workspace/'out/nx729j-gn5-host'/provider_dir
out.mkdir(parents=True, exist_ok=True)
target = out/'H6ISP.mediacapture'
camera=device/'drivers/QcomCamera'
inputs = [camera/'src/QcomCamIsp.c',here/'Gn5Provider.m', here/'Gn5Connection.m',
          here/'Nx729jGn5Metadata.m', here/'Nx729jGn5Output.m',
          here/'Nx729jGn5Isp.c', isp/'Nx729jCameraIspBridge.c', ref/'package/Nx729jCameraBoard.c',
          *[sensor/('Nx729jGn5'+n+'.c') for n in ('Capture','Tables','Sensor')]]
libs = ['-framework', 'Foundation', '-framework', 'CoreFoundation', '-framework', 'CoreMedia',
        '-framework', 'CoreVideo','-framework','Accelerate']

def run(*args):
    sp.run(args, check=True)

def check_iphone_tables():
    image = (workspace/'work/research/camera-isp/ios-extract/H16ISP.mediacapture').read_bytes()
    assert hashlib.sha256(image).hexdigest() == 'bfd7be4decc7cecc6d4ccb701df9e4021cc6457633646d5f6475f6211cd36c21'
    offset = 32
    for _ in range(struct.unpack_from('<I',image,16)[0]):
        cmd,length = struct.unpack_from('<II',image,offset)
        if cmd == 25:
            va,_,pos,size = struct.unpack_from('<QQQQ',image,offset+24)
            if va <= 0x275eaa5c0 and va+size >= 0x275eaa888:
                def words(addr,n):
                    return struct.unpack_from(f'<{n}Q',image,pos+addr-va)
                assert words(0x275eaa5c0,3)==(0,0x275eaa6e0,0x275eaa740)
                assert words(0x275eaa7e0,3)==(0,0x275eaa7f8,0x275eaa858)
                assert words(0x275eaa6e0,8)==(1,328,0,0x24eae8c30,0x24eaef910,0,0x24ea4c6a8,0x24ea4d63c)
                assert words(0x275eaa7f8,8)==(1,0xe368,0,0,0x24eaef954,0,0x24ea4ccac,0x24ea5346c)
                assert words(0x275eaa740,4)==(3,0x24eb10cfc,0x24ea51c0c,0x24eae8394)
                assert words(0x275eaa858,4)==(2,0x24eabf738,0x24eae00c4,0x24eab76b4)
                print('PASS iPhone17,1 24A446 H16ISP device and stream ABI offsets',flush=True)
                return
        offset += length
    raise ValueError('H16ISP class segment missing')

check_iphone_tables()
with tempfile.TemporaryDirectory() as tmp:
    build = Path(tmp)
    (build/'Gn5Daylight.inc').write_bytes(sp.check_output([
        'python3','-B',sensor/'tools/gn5_profile.py',
        workspace/'work/research/camera-gn5/vendor-dump/com.qti.tuned.nx729j_s5kgn5.bin']))
    inc = ['-I'+str(p) for p in (isp,build,camera/'include',device/'drivers/QcomIris/include',
           root/'core/kits/ArmSmmu4K',soc,ref/'package')]
    flags = ['-O2','-fvisibility=hidden','-Wall','-Werror','-fblocks','-fobjc-arc',*inc]
    ios = ['xcrun','--sdk','iphoneos','clang','-target','arm64e-apple-ios27.0']
    run(*ios,'-O2','-fvisibility=hidden','-fno-objc-arc','-c',torch,'-o',build/'torch.o')
    if source_mode == 'real':
        # Production camera: physical GN5 capture, minimal qualified outputs.
        # Synthetic bars remain available only with NX729J_GN5_SOURCE=synthetic
        # for isolated Camera-pipeline diagnostics.
        device_flags=['-DGN_SYNTHETIC_FRAME_SOURCE=0','-DGN_FULL_CAPABILITIES=0',
                      '-DGN_GRAPH_DIAGNOSTICS=1','-DGN_NATIVE_METAL_RECOVERY=1',
                      '-DGN_HARDWARE_PROBE=0','-DGN_METADATA_PROPAGATION=1']
    else:
        device_flags=['-DGN_SYNTHETIC_FRAME_SOURCE=1','-DGN_FULL_CAPABILITIES=0',
                      '-DGN_GRAPH_DIAGNOSTICS=1','-DGN_NATIVE_METAL_RECOVERY=1',
                      '-DGN_HARDWARE_PROBE=0','-DGN_METADATA_PROPAGATION=1']
    print(f'PASS provider source mode: {source_mode}',flush=True)
    run(*ios,*flags,*device_flags,'-fno-objc-arc','-c',here/'Gn5Selection.m','-o',build/'selection.o')
    run(*ios,*flags,*device_flags,'-dynamiclib','-install_name','/System/Library/MediaCapture/'+target.name,
        '-Wl,-no_warn_inits','-Wl,-exported_symbol,_H6ISPCaptureDeviceCreate',
        *inputs,build/'torch.o',build/'selection.o',*libs,'-framework','IOKit','-o',target)
    run('codesign','--force','--sign','-','--pagesize','16384','--identifier','org.unixnu.nx729j.gn5',target)
    run('codesign','--verify','--strict',target)
    assert 'arm64e' in sp.check_output(['file',target],text=True)
    version=sp.check_output(['xcrun','vtool','-show-build',target],text=True)
    assert 'platform IOS' in version and 'minos 27.0' in version
    assert 'Page size=16384' in sp.check_output(['codesign','-dvvvv',target],stderr=sp.STDOUT,text=True)
    assert sp.check_output(['nm','-gU',target],text=True).split()[-1]=='_H6ISPCaptureDeviceCreate'
    assert 'FigFlashlight' in sp.check_output(['strings',target],text=True)
    print('PASS signed arm64e 16K H6ISP factory with r73 flashlight:',target, f'({source_mode})')
    if '--host-test' in sys.argv:
        run('clang',*flags,'-DGN_HOST_TEST','-fno-objc-arc','-c',here/'Gn5Selection.m','-o',build/'host-selection.o')
        variants=([['-DGN_SYNTHETIC_FRAME_SOURCE=0','-DGN_FULL_CAPABILITIES=0'],
                   ['-DGN_SYNTHETIC_FRAME_SOURCE=0','-DGN_FULL_CAPABILITIES=1'],
                   ['-DGN_SYNTHETIC_FRAME_SOURCE=1','-DGN_FULL_CAPABILITIES=1','-DGN_HARDWARE_PROBE=1'],
                   ['-DGN_SYNTHETIC_FRAME_SOURCE=1','-DGN_FULL_CAPABILITIES=0']])
        for variant in variants:
            run('clang',*flags,*variant,'-DGN_HOST_TEST','-fsanitize=address,undefined','-fno-sanitize-recover=all',
                *inputs,here/'ProviderTests.m',build/'host-selection.o',*libs,'-o',build/'test')
            sp.run([build/'test'],check=True,timeout=45,
                   env={**os.environ,'ASAN_OPTIONS':'max_allocation_size_mb=128:hard_rss_limit_mb=1024'})
