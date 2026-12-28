"""Package r148 camera fixes on the r147 kernel:
- advertise HighResStillImageDimensions in provider stream formats so client
  AVCaptureDeviceFormat/AVCapturePhotoOutput accept and request 8064x6048
- gate QuartzCore CA_FORCE_YCBCR_SHADER_FALLBACK per surface (YCbCr only) so
  camera colours are restored without touching BGRA UI/wallpaper
"""
import hashlib, json, os, re, runpy, shutil, subprocess as sp, sys, tomllib
from pathlib import Path

root=Path(__file__).resolve().parents[4]
out=root/'out'
repo=root/'work/nx729j-r53'
revision='148'
profile='ios-27.0.1-24A446-iphone16pro'
work=out/f'nx729j-ios27-r{revision}-camera'
package=out/f'nx729j-ios27-package-r{revision}'
source=out/'nx729j-ios27-r145-audio'
kernel_src=out/'nx729j-ios27-r147-linked'
provider=out/'nx729j-gn5-host/r148-provider/H6ISP.mediacapture'
metal=out/'nx729j-ios27-r148-metal/NativeAdrenoMetal.bundle'
tree=out/'nx729j-ios27-r73-build/unixnu/nx729j'/profile/'nx729j_ios27_16k/tree'
uefi=out/'nx729j-ios27-r65-build/uefi-sheng'
assert not package.exists()
assert not work.exists()
assert provider.is_file() and (metal/'NativeAdrenoMetal').is_file()
os.environ.update(UNIXNU_PAGE_SIZE='16384',UNIXNU_UEFI=str(uefi),
                  UNIXNU_XNU_ARCH='arm64e',UNIXNU_IOS_VERSION='27.0',
                  UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
                  PATH=f'{root}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:'+os.environ['PATH'])

def digest(blob):
    return hashlib.sha256(blob).hexdigest()

def codesign_detail(path):
    sig=sp.check_output(['codesign','-dvvvv',str(path)],stderr=sp.STDOUT,text=True)
    assert 'Page size=16384' in sig, sig[-500:]
    cd=re.search(r'^CDHash=([0-9a-f]{40})$',sig,re.M)
    assert cd, sig[-500:]
    return cd[1]

work.mkdir(parents=True)
linked=out/f'nx729j-ios27-r{revision}-linked'
if linked.resolve()!=kernel_src.resolve():
    linked.mkdir()
    for name in ('kernel.macho','kernel.json'):
        shutil.copyfile(kernel_src/name, linked/name)
for name in ('kernel.macho','kernel.json'):
    shutil.copyfile(kernel_src/name, work/name)
kernel=work/'kernel.macho'
assert digest(kernel.read_bytes())=='a60a118b1140a1155c730440135f493146279c0e38e22792b47e2e4a4581e770'
fat=work/'payload.img'
meta=json.loads((source/'payload.json').read_text())
assert meta['data_ramdisk_sha256']=='6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
assert meta['gpu_addon_sha256']=='f1bf601d181297dff21ae09d0355e0e905e4881ae525d907d4ad6c759c4a7b01'
assert meta['trust_cache_sha256']=='ee638fc37f4877ed916fd78171cfe3bc5c81c255e9734da7fe318da8175a0008'
shutil.copyfile(source/'payload.img',fat)
efi='::/EFI/UniXNU/'
def read(name):
    return sp.check_output(['mtype','-i',fat,efi+name])
def install(local,name):
    sp.run(['mcopy','-o','-i',fat,local,efi+name],check=True)
    assert read(name)==local.read_bytes()

# immutable base checks
assert digest(read('Payloads/kernel.macho.adt'))==meta['adt_sha256']
assert digest(read('Payloads/scratch-data.img'))==meta['data_ramdisk_sha256']
assert digest(read('Payloads/kernel.macho.vroot'))==digest((tree/'build/sheng-source-storage/root-policies.bin').read_bytes())

old_line=meta['kernel_args']
assert 'build-tag=r145' in old_line.split()
line=old_line.replace('build-tag=r145','build-tag=r148')
assert line!=old_line and len(line)<1000 and f'build-tag=r{revision}' in line.split()
cfg=work/'unixnu.toml'
cfg.write_bytes(read('unixnu.toml').replace(b'r145',b'r148').replace(old_line.encode(),line.encode()))
config=tomllib.loads(cfg.read_text())
assert config['boot']['default']==config['entry'][0]['id']=='xnu'
assert config['entry'][0]['args']==line
assert {'storage-probe=1','data-persist=2','log-reserve=18432','nx-gpu-prealloc=1'}<=set(line.split())
install(cfg,'unixnu.toml')

report=json.loads((work/'kernel.json').read_text())
baseline=json.loads((tree.parent/'kernel/kernel.json').read_text())
for name in ('missing','stubbed','page_size'):
    assert report[name]==baseline[name],name
assert report['page_size']==16384
staged=work/'stage/kernel.macho'
staged.parent.mkdir(exist_ok=True)
shutil.copyfile(kernel,staged)
for script,args in [('patch-xnu-entry-probe',['--panic-screen','--no-reset']),
                    ('seal-source-crypto-kernel',['--kernel-args',line+' data-reset=1 data-reset=2'])]:
    sp.run([sys.executable,tree/'scripts'/(script+'.py'),staged,*args],cwd=tree,check=True)
blob=staged.read_bytes()
for marker in (b'Nx729jGn5Camera',b'Nx729jGn5Client',b'[gn5] first settled RAW10',b'PaganiTorch',
               b'[gn5] first DMA',b'[gn5] provider',b'[gn5] sensor='):
    assert marker in blob,marker
install(staged,'Payloads/kernel.macho')
install(staged.with_suffix('.macho.crypto-hmac.json'),'Payloads/kernel.macho.crypto-hmac.json')

# Verify signed provider/plugin identities before touching the payload.
sp.run(['codesign','--verify','--strict',str(provider)],check=True)
provider_cd=codesign_detail(provider)
assert provider_cd=='91068189e103e96ab37f9bb42766d48041bc6423',provider_cd
assert digest(provider.read_bytes())=='2f36546f946ca735bf8f24a1cd9cb71b367313f126c918d9837f3756bbee76ac'
sp.run(['codesign','--verify','--strict',str(metal)],check=True)
metal_cd=codesign_detail(metal/'NativeAdrenoMetal')
assert metal_cd=='8fc84633769c860b708ac7519d454d1873f21dde',metal_cd
assert digest((metal/'NativeAdrenoMetal').read_bytes())=='40e5442c65f95b2f250689a4e139211678b93798fd440ea29b507a9bd28e66fb'
metal_receipt=json.loads((metal/'gpu-build.json').read_text())
assert metal_receipt['target']=='ios27' and metal_receipt['backend']=='native_adreno740'
assert metal_receipt['driver_rev']=='e9c7818a858ad019435fb80a7040045f063f6459'

# Runtime addon/trust update on the preserved r145 runtime.
runtime=runpy.run_path(str(tree/'scripts/build-nx729j-r145-runtime.py')) if False else runpy.run_path(str(tree/'scripts/build-nx729j-runtime.py'))
base_addon_bytes=read('Payloads/kernel.macho.gpuaddon')
base_trust_bytes=read('Payloads/kernel.macho.trustcache')
assert digest(base_addon_bytes)==meta['gpu_addon_sha256']
assert digest(base_trust_bytes)==meta['trust_cache_sha256']
# Decode the existing addon entries from the extracted payload entry.
base_addon_file=work/'base-gpuaddon.bin'; base_addon_file.write_bytes(base_addon_bytes)
old=runtime['read_addon'](base_addon_file)
repl={
    'addons/NativeAdrenoMetal.bundle/NativeAdrenoMetal': (metal/'NativeAdrenoMetal').read_bytes(),
    'addons/NativeAdrenoMetal.bundle/_CodeSignature/CodeResources': (metal/'_CodeSignature/CodeResources').read_bytes(),
    'addons/NativeAdrenoMetal.bundle/gpu-build.json': (metal/'gpu-build.json').read_bytes(),
    'mediacapture/H6ISP.mediacapture': provider.read_bytes(),
}
new=[]; changed=[]
for name,mode,data in old:
    if name in repl:
        body=repl[name]
        assert body!=data,(name,'unchanged')
        if name=='mediacapture/H6ISP.mediacapture': assert mode==0o755,(name,oct(mode))
        if name.endswith('/NativeAdrenoMetal'): assert mode==0o755,(name,oct(mode))
        changed.append(name)
        new.append((name,mode,body))
    else:
        new.append((name,mode,data))
assert sorted(changed)==sorted(repl),changed
addon=work/'kernel.macho.gpuaddon'
trust=work/'kernel.macho.trustcache'
runtime['write_addon'](addon,new)
assert runtime['read_addon'](addon)==new
mods,known=runtime['trust_modules'](base_trust_bytes)
# r148 adds the format-gated YCbCr fallback to the NativeMetal plugin, so both
# the provider and the plugin CDHashes must be appended to the trust cache.
assert metal_cd not in known,(metal_cd,'unexpectedly already trusted')
assert provider_cd not in known,(provider_cd,'already trusted')
# trust-append-module expects a file; materialize the base owner trust bundle.
base_trust_file=work/'base-trust.bin'; base_trust_file.write_bytes(base_trust_bytes)
sp.run([sys.executable,str(tree/'scripts/trust-append-module.py'),
        str(base_trust_file),str(trust),provider_cd,metal_cd],check=True)
mods2,known2=runtime['trust_modules'](trust.read_bytes())
assert mods2[:len(mods)]==mods and provider_cd in known2 and metal_cd in known2 and len(known2)==len(known)+2
install(addon,'Payloads/kernel.macho.gpuaddon')
install(trust,'Payloads/kernel.macho.trustcache')

for name,key in [('kernel.macho.adt','adt_sha256'),('scratch-data.img','data_ramdisk_sha256')]:
    assert digest(read('Payloads/'+name))==meta[key],key
meta.update(gpu_addon_sha256=digest(addon.read_bytes()),trust_cache_sha256=digest(trust.read_bytes()),
            kernel_sha256=digest(kernel.read_bytes()),payload_kernel_sha256=digest(blob),
            payload_sha256=digest(fat.read_bytes()),kernel_args=line,payload_bytes=fat.stat().st_size)
manifest=work/'payload.json'
manifest.write_text(json.dumps(meta,indent=2))
sp.run([sys.executable,repo/'device-upstream-4c68819/scripts/build-nx729j-embedded-entry.py',
        '--core',repo/'core','--uefi',uefi,'--entry',work,'--payload',fat,'--manifest',manifest,
        '--dtb',tree/'build/nx729j/nx729j.dtb','--output',package,'--revision',revision,
        '--image-prefix','nx729j-ios27-entry','--os',profile,
        '--fd-sha256','41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9'],check=True)
result=json.loads((package/'manifest.json').read_text())
image=package/f'nx729j-ios27-entry-{revision}.img'
assert digest(image.read_bytes())==result['image_sha256'] and image.stat().st_size<=96*1024*1024
assert result['payload_sha256']==meta['payload_sha256'] and result['kernel_sha256']==meta['kernel_sha256']
(package/'embedded-check.json').write_text(json.dumps(dict(meta,cdhash=provider_cd,
    plugin_sha256=digest(provider.read_bytes()),image_sha256=result['image_sha256'],
    metal_plugin_cdhash=metal_cd,metal_plugin_sha256=digest((metal/'NativeAdrenoMetal').read_bytes()),
    native_metal_glue_sha256=digest((repo/'device/package/Nx729jNativeMetalIos27Glue.mm').read_bytes())),indent=2)+'\n')
# keep a source snapshot beside the camera work directory for the handoff
snap=work/'camera-isp-port-snapshot'
shutil.copytree(repo/'device/camera-isp-port',snap,ignore=shutil.ignore_patterns('__pycache__'))
shutil.copyfile(repo/'device/package/Nx729jNativeMetalIos27Glue.mm',work/'Nx729jNativeMetalIos27Glue.mm')
shutil.copyfile(repo/'device/scripts/check-nx729j-ycbcr-gate.py',work/'check-nx729j-ycbcr-gate.py')
print('PACKAGE',image,'IMAGE_SHA',result['image_sha256'],'KERNEL_SHA',meta['kernel_sha256'],
      'PROVIDER_SHA',digest(provider.read_bytes()),'ADDON_SHA',meta['gpu_addon_sha256'],
      'TRUST_SHA',meta['trust_cache_sha256'],'METAL_CDHASH',metal_cd)
