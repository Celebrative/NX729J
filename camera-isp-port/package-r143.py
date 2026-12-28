"""Package r143 camera provider: resolution settings fix (24MP/50MP Flavor 2, full-range bars) on r142 kernel/runtime."""
import hashlib, json, os, re, runpy, shutil, subprocess as sp, sys, tomllib
from pathlib import Path

root=Path(__file__).resolve().parents[4]
out=root/'out'
repo=root/'work/nx729j-r53'
revision='143'
profile='ios-27.0.1-24A446-iphone16pro'
work=out/f'nx729j-ios27-r{revision}-camera'
package=out/f'nx729j-ios27-package-r{revision}'
source=out/'nx729j-ios27-r142-camera'
kernel_src=out/'nx729j-ios27-r142-linked'
provider=out/'nx729j-gn5-host/r143-provider/H6ISP.mediacapture'
tree=out/'nx729j-ios27-r73-build/unixnu/nx729j'/profile/'nx729j_ios27_16k/tree'
uefi=out/'nx729j-ios27-r65-build/uefi-sheng'
assert not package.exists()
assert not work.exists()
assert not (out/f'nx729j-ios27-r{revision}-linked').exists()
os.environ.update(UNIXNU_PAGE_SIZE='16384',UNIXNU_UEFI=str(uefi),
                  UNIXNU_XNU_ARCH='arm64e',UNIXNU_IOS_VERSION='27.0',
                  UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
                  PATH=f'{root}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:'+os.environ['PATH'])

def digest(blob):
    return hashlib.sha256(blob).hexdigest()

work.mkdir(parents=True)
linked=out/f'nx729j-ios27-r{revision}-linked'
linked.mkdir()
for name in ('kernel.macho','kernel.json'):
    shutil.copyfile(kernel_src/name, linked/name)
    shutil.copyfile(kernel_src/name, work/name)
kernel=work/'kernel.macho'
fat=work/'payload.img'
meta=json.loads((source/'payload.json').read_text())
assert meta['data_ramdisk_sha256']=='6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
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
assert 'build-tag=r142' in old_line.split()
line=old_line.replace('build-tag=r142','build-tag=r143')
assert line!=old_line and len(line)<1000 and f'build-tag=r{revision}' in line.split()
cfg=work/'unixnu.toml'
cfg.write_bytes(read('unixnu.toml').replace(b'r142',b'r143').replace(old_line.encode(),line.encode()))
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

# Provider update on the r142 runtime addon/trust; preserve every other entry and trust module.
runtime=runpy.run_path(str(tree/'scripts/build-nx729j-r142-runtime.py')) if False else runpy.run_path(str(tree/'scripts/build-nx729j-runtime.py'))
base_addon_bytes=read('Payloads/kernel.macho.gpuaddon')
base_trust_bytes=read('Payloads/kernel.macho.trustcache')
assert digest(base_addon_bytes)==meta['gpu_addon_sha256']
assert digest(base_trust_bytes)==meta['trust_cache_sha256']
sp.run(['codesign','--verify','--strict',str(provider)],check=True)
sig=sp.check_output(['codesign','-dvvvv',str(provider)],stderr=sp.STDOUT,text=True)
assert 'Page size=16384' in sig
cd=re.search(r'^CDHash=([0-9a-f]{40})$',sig,re.M)[1]
assert cd=='c3efa6f12bc1034a259320833747d2e6e1c6f452'
old=runtime['read_addon'](Path(source/'kernel.macho.gpuaddon'))
new=[]
changed=[]
for name,mode,data in old:
    if name=='mediacapture/H6ISP.mediacapture':
        assert mode==0o755
        body=provider.read_bytes()
        assert body!=data
        changed.append(name)
        new.append((name,mode,body))
    else:
        new.append((name,mode,data))
assert changed==['mediacapture/H6ISP.mediacapture']
addon=work/'kernel.macho.gpuaddon'
trust=work/'kernel.macho.trustcache'
runtime['write_addon'](addon,new)
assert runtime['read_addon'](addon)==new
mods,known=runtime['trust_modules'](base_trust_bytes)
assert cd not in known
sp.run([sys.executable,str(tree/'scripts/trust-append-module.py'),str(source/'kernel.macho.trustcache'),str(trust),cd],check=True)
mods2,known2=runtime['trust_modules'](trust.read_bytes())
assert mods2[:len(mods)]==mods and cd in known2 and len(known2)==len(known)+1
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
(package/'embedded-check.json').write_text(json.dumps(dict(meta,cdhash=cd,
    plugin_sha256=digest(provider.read_bytes()),image_sha256=result['image_sha256']),indent=2)+'\n')
# keep a source snapshot beside the camera work directory for the handoff
snap=work/'camera-isp-port-snapshot'
shutil.copytree(repo/'device/camera-isp-port',snap,ignore=shutil.ignore_patterns('__pycache__'))
print('PACKAGE',image,'IMAGE_SHA',result['image_sha256'],'KERNEL_SHA',meta['kernel_sha256'],
      'PROVIDER_SHA',digest(provider.read_bytes()),'ADDON_SHA',meta['gpu_addon_sha256'],
      'TRUST_SHA',meta['trust_cache_sha256'])
