"""Mac-only isolated GN5 DMA checks. No change to device build inputs."""
import json
import hashlib
import struct
import re
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
device = here.parent
root = device.parent
workspace = next(p for p in here.parents if (p / 'work/ios27-source').is_dir())
ref = workspace / 'work/device-current'
isp = ref / 'camera-isp-port'
sensor = ref / 'camera-gn5-port'
iris = device / 'drivers/QcomIris'
kit = root / 'core/kits/ArmSmmu4K'
build_root = max(workspace.glob('out/nx729j-ios27-r*-build/unixnu'), key=lambda p: int(re.search(r'-r(\d+)-build', str(p)).group(1)))
soc = next((build_root/'feeds').glob('UniXNU-sm8550-common-*/kits/Sm8550Platform'))
includes = ['-I' + str(p) for p in (isp, iris/'include', kit, soc, device/'package')]
units = [here/'Nx729jGn5Dma.c', here/'Nx729jGn5Focus.c', here/'Nx729jGn5LensCci.c', here/'Nx729jGn5Photo.c',
         soc/'Sm8550AppsSmmu.c', iris/'src/IrisMmu.c',
         iris/'src/IrisIova.c', *[kit/('ArmSmmu4K'+s+'.c') for s in ('', 'Live', 'Program', 'Context')],
         isp/'Nx729jCameraIspBridge.c', isp/'Nx729jCameraIsp.c', isp/'Nx729jGn5Rdi.c',
         ref/'package/Nx729jCameraBoard.c', sensor/'Nx729jGn5Tables.c',
         sensor/'Nx729jGn5Capture.c', sensor/'Nx729jGn5Sensor.c']
tree = root / 'core/out/nx729j/ios-27.0.1-24A446-iphone16pro/nx729j_ios27/tree'

dts = (ref/'package/firmware/nx729j.dts').read_text()
apps = dts.split('apps-smmu@15000000 {', 1)[1].split('anoc_1_qtb@', 1)[0]
ife = dts.split('msm_cam_smmu_ife {', 1)[1].split('msm_cam_smmu_jpeg {', 1)[0]
assert 'iommus = <0x3d 0x800 0x20>' in ife and 'phandle = <0x3d>' in apps
assert '#global-interrupts = <0x01>' in apps and '0x800 0x20 0x01' in apps
cells = [int(x, 0) for x in apps.split('\tinterrupts = <')[1].split('>')[0].split()]
source = (here/'Nx729jGn5DmaXnu.cpp').read_text().split('spi[] = {')[1].split('};')[0]
assert set(cells[::3]) == {0} and set(cells[2::3]) == {4}
assert cells[4::3] == [int(x, 0) for x in re.findall(r'0x[0-9a-f]+', source)]

sys.path.insert(0, str(sensor/'tools'))
from gen_gn5_tables import Module
blob = (workspace/'work/research/camera-gn5/vendor-dump/com.qti.sensormodule.nx729j_s5kgn5.bin').read_bytes()
assert hashlib.sha256(blob).hexdigest() == '0bf6745b61cca27c5c8297b1ca819e4aae16b6503d9e1733724e0df0c1d9d5cf'
module = Module(blob)
assert module.raw(15488) == module.raw(15561) == b'nx729j_s5kgn5_dw9800\0'
assert struct.unpack_from('<H', module.raw(4), 28)[0] == 0x18
assert module.u32s(15566)[:3] == [1, 2, 3]
assert module.raw(15514) == b'\xa0\0'
assert struct.unpack_from('<6I', module.raw(3), 126) == (0,26,65535,0,28,65535)
init = module.u32s(15567)
assert [(init[i+2], module.leaf_u32(init[i+4]), module.leaf_u32(init[i+9]))
        for i in range(0,len(init),10)] == [(2,2,0),(6,64,0),(7,122,0)]
actuator = dts.split('qcom,actuator0 {')[1].split('};')[0]
assert 'cci-master = <0x01>' in actuator and 'rgltr-min-voltage = <0x2c4fc0>' in actuator

with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    board = (here/'Gn5Board.inc').read_text()
    run_board = board.split('int runBoard(NxGn5Session &s)', 1)[1]
    assert 'nx_gn5_xnu_pool_open' not in run_board and 'nx_gn5_xnu_pool_run' not in run_board
    assert 'return nx_gn5_irq_run(&s);' in run_board and 's.count=s.bridge->config.buffer_count;' in run_board
    vote = board.split('int vote(', 1)[1].split('\n}\n', 1)[0]
    assert 'stage==NX_GN5_CPAS' in vote and 'openPool()' in vote
    release = board.split('int releaseBoard()', 1)[1].split('\n}\n', 1)[0]
    assert 'gdscOff' not in release and 'rpmh_rails(false' not in release
    assert release.count('branchOff') == 1 and 'if (!p.mclkWasOn) branchOff(p.camcc.va,kBranchMclk2);' in release
    assert 'powerDown(' not in vote.split('if (!enable)', 1)[1].split('int rc=0;', 1)[0]
    camera = (here/'Gn5Camera.cpp').read_text()
    pump = camera.split('int pump(void *, NxCamBridge *)', 1)[1].split('\n}\n', 1)[0]
    assert pump.index('openPool()') < pump.index('nx_gn5_photo_open')
    assert pump.index('openPool()') < pump.index('nx_gn5_dma_acquire')
    # GN_SET_3A and GN_FOCUS carry structs; rejecting them as size 0 broke all
    # provider focus/exposure RPCs with kIOReturnBadArgument (r326).
    command = camera.split('IOReturn command(', 1)[1].split('auto *b=&cam.bridge;', 1)[0]
    assert 'sel==GN_SET_3A ? sizeof(GN3ASettings)' in command
    assert 'sel==GN_FOCUS ? sizeof(GNFocusCommand)' in command
    conn = (here/'Gn5Connection.m').read_text()
    assert 'call(c,GN_SET_3A,s,sizeof *s,NULL,0)' in conn
    assert 'call(c,GN_FOCUS,f,sizeof *f,NULL,0)' in conn
    link_rev = sys.argv[1][8:] if len(sys.argv)==2 and sys.argv[1].startswith('--link-r') else None
    if sys.argv[1:] == ['--kernel'] or link_rev is not None:
        tree=build_root/'nx729j/ios-27.0.1-24A446-iphone16pro/nx729j_ios27_16k/tree'
        camera=device/'drivers/QcomCamera'
        includes += ['-I'+str(p) for p in (camera/'include',sensor,ref/'package')]
        probe=(sensor/'Nx729jGn5Probe.cpp').read_text()
        core,marker,_=probe.partition('void run(void *, wait_result_t)')
        assert marker
        (out/'Gn5ProbeCore.inc').write_text(core+'}\n')
        torch=tree/'kits/sheng/PaganiTorch'
        includes+=['-I'+str(torch)]
        plugin=(torch/'PaganiTorchIos.cpp').read_text()
        hook='extern "C" void pagani_torch_ios_commit(int plugin_visible)\n{'
        assert plugin.count(hook)==1
        patched=plugin.replace(hook,
            'extern "C" void nx_gn5_commit(int mediacapture_visible);\n'+hook+'\n'
            '    static volatile uint32_t nxGn5Committed;\n'
            '    if (!__atomic_exchange_n(&nxGn5Committed, 1u, __ATOMIC_ACQ_REL))\n'
            '        nx_gn5_commit(plugin_visible);')
        assert 'if (plugin_visible) nx_gn5_commit();' not in patched
        assert 'nx_gn5_commit(plugin_visible);' in patched
        (out/'PaganiTorchIos.cpp').write_text(patched)
        for src in [here/'Gn5Camera.cpp',out/'PaganiTorchIos.cpp',camera/'src/QcomCamHw.c',*units, here/'Nx729jGn5DmaXnu.cpp', kit/'ArmSmmu4KMmio.c',
                    isp/'Nx729jGn5Irq.cpp', isp/'Nx729jGn5Session.c', isp/'Nx729jGn5Phy.c']:
            if src.name == 'Nx729jGn5Phy.c':
                (out/'Gn5Phy.inc').write_bytes(subprocess.check_output(
                    ['python3', '-B', isp/'gen_gn5_phy.py']))
            recipe = ('iokit/DEVELOPMENT/IOPlatformExpert.cpo.json' if src.suffix == '.cpp'
                      else 'osfmk/DEVELOPMENT/startup.o.json')
            info = json.loads(next(tree.glob('build/xnu/ios-obj/*/'+recipe)).read_text().strip().rstrip(','))
            args = info['arguments']
            if any(a.startswith(('-MF', '-MJ', '-MD', '-MMD', '-save-temps')) for a in args):
                raise ValueError('Unexpected side outputs')
            args[args.index(info['file'])] = str(src)
            args[args.index('-o')+1] = str(out/(src.stem+'.o'))
            args += includes + ['-I'+tmp, '-I'+str(tree/'.cache/xnu-work/osfmk'), '-Wno-missing-include-dirs']
            if src.suffix=='.cpp': args+=['-mgeneral-regs-only']
            if subprocess.call(args, cwd=info['directory']):
                raise SystemExit('Failed '+src.name)
        objects = list(out.glob('*.o'))
        syms = subprocess.check_output(['nm', '-g', *objects], text=True)
        defined, undefined = set(), set()
        for row in syms.splitlines():
            fields = row.split()
            if len(fields) >= 2:
                (undefined if fields[-2] == 'U' else defined).add(fields[-1])
        missing = [s for s in undefined-defined if s.startswith(('_nx_', '_nx729j_', '_ArmSmmu', '_qcom_iris', '_sm8550_apps_smmu_'))
                   and s not in ('_sm8550_apps_smmu_lock', '_sm8550_apps_smmu_unlock')]
        if missing:
            raise SystemExit(str(missing))
        print('PASS XNU camera + DMA objects and internal symbols:', len(objects), '(SMMU opened only after board power votes)')
        if link_rev is not None:
            from link_gn5 import link
            dest='nx729j-ios27-r80-camera' if link_rev=='80' else f'nx729j-ios27-r{link_rev}-linked'
            link(tree,out,objects,workspace/'out',dest)
    else:
        (out/'Gn5Daylight.inc').write_bytes(subprocess.check_output(
            ['python3', '-B', sensor/'tools/gn5_profile.py',
             workspace/'work/research/camera-gn5/vendor-dump/com.qti.tuned.nx729j_s5kgn5.bin']))
        render = [here/'Nx729jGn5Isp.c', here/'Nx729jGn5Output.m']
        for src in render:
            subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios27.0',
                            '-Wall', '-Wextra', '-Werror', '-Wconversion', '-Wshadow',
                            '-fblocks', '-fobjc-arc', '-I'+tmp, *includes, '-c', src,
                            '-o', out/(src.stem+'.o')], check=True)
        print('PASS arm64e iOS photo renderer and CVPixelBuffer output', flush=True)
        subprocess.run(['clang', '-std=c11', '-g', '-O1', '-fsanitize=address,undefined',
                        '-fblocks', '-fobjc-arc', '-I'+tmp, *render, here/'PhotoTests.m',
                        '-framework', 'Foundation', '-framework', 'CoreMedia', '-framework', 'CoreVideo',
                        '-fno-sanitize-recover=all', *includes, *units, here/'DmaTests.c', here/'FocusTests.c',
                        '-o', out/'dma'], check=True)
        subprocess.run([out/'dma'], check=True)
