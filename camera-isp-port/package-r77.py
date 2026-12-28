"""Package the instrumented GN5 pair with the r75 camera ADT and data seed."""
import hashlib, json, os, re, runpy, shutil, subprocess as sp, sys, tomllib
from pathlib import Path

root=Path(__file__).resolve().parents[4]
out=root/'out'
repo=root/'work/nx729j-r53'
source=out/'nx729j-ios27-r75-camera'
revision='77' if not sys.argv[1:] else (sys.argv[1][3:] if len(sys.argv)==2 and re.fullmatch(r'--r\d+',sys.argv[1]) else None)
assert revision and revision.isdigit()
natural=revision in ('79','81','82','83','84','85')
if int(revision)>=86 and not natural:
    linked=f'nx729j-ios27-r{revision}-linked'
else:
    linked=None
work=out/f'nx729j-ios27-r{revision}-camera'
package=out/f'nx729j-ios27-package-r{revision}'
profile='ios-27.0.1-24A446-iphone16pro'
tree=out/'nx729j-ios27-r73-build/unixnu/nx729j'/profile/'nx729j_ios27_16k/tree'
uefi=out/'nx729j-ios27-r65-build/uefi-sheng'
assert not package.exists()
os.environ.update(UNIXNU_PAGE_SIZE='16384',UNIXNU_UEFI=str(uefi),
                  UNIXNU_XNU_ARCH='arm64e',UNIXNU_IOS_VERSION='27.0',
                  UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
                  PATH=f'{root}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:'+os.environ['PATH'])

def digest(blob):
    return hashlib.sha256(blob).hexdigest()

if revision in ('79','81','82','83','84','85') or linked:
    previous=out/(linked if linked else 'nx729j-ios27-r78-camera')
    if not linked:
        assert digest((previous/'kernel.macho').read_bytes())=='134a32a55e5ae5007a2544949dcd6efae3c45f050a1662ee4410efdc090069ad'
    work.mkdir(exist_ok=True)
    for name in ('kernel.macho','kernel.json'):
        shutil.copyfile(previous/name,work/name)
fat=work/'payload.img'
meta=json.loads((source/'payload.json').read_text())
assert meta['data_ramdisk_sha256']=='6817da93431a0945a7104122206ed4bdf03764b47d849aea4da7ea311691ff32'
shutil.copyfile(source/'payload.img',fat)
assert digest(fat.read_bytes())==meta['payload_sha256']=='66778f4042e2f8e8cf621e2bb979630b53e857708af336cbc3446282e2ba1126'
efi='::/EFI/UniXNU/'
def read(name):
    return sp.check_output(['mtype','-i',fat,efi+name])
def install(local,name):
    sp.run(['mcopy','-o','-i',fat,local,efi+name],check=True)
    assert read(name)==local.read_bytes()

policies=read('Payloads/kernel.macho.vroot')
cfg=work/'unixnu.toml'
cfg.write_bytes(read('unixnu.toml').replace(b'r75',f'r{revision}'.encode()))
line=meta['kernel_args'].replace('build-tag=r75',f'build-tag=r{revision}')
if int(revision)>=105:
    # 24A446 FigCaptureExternalCameraReplacesBuiltIn reads kern.hv_vmm_present.
    # Trade optional logging arguments for the two camera process names.
    new=line.replace('boot-ui-focus=Preferences','vmm-hide=cameracaptured,Camera').replace('log-power=1 ','')
    assert 'vmm-hide=cameracaptured,Camera' in new.split()
    cfg.write_bytes(cfg.read_bytes().replace(line.encode(),new.encode()))
    line=new
assert len(line)<1000 and f'build-tag=r{revision}' in line.split() and 'cam=1' not in line.split()
config=tomllib.loads(cfg.read_text())
assert config['boot']['default']==config['entry'][0]['id']=='xnu'
assert config['entry'][0]['args']==line
assert {'storage-probe=1','data-persist=2','log-reserve=18432','nx-gpu-prealloc=1'}<=set(line.split())
install(cfg,'unixnu.toml')
kernel=work/'kernel.macho'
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
for name,key in [('kernel.macho.adt','adt'),('scratch-data.img','data_ramdisk'),
                 ('kernel.macho.trustcache','trust_cache'),('kernel.macho.gpuaddon','gpu_addon')]:
    assert digest(read('Payloads/'+name))==meta[key+'_sha256']
assert read('Payloads/kernel.macho.vroot')==policies
runtime=runpy.run_path(str(tree/'scripts/build-nx729j-runtime.py'))
plugin=out/f'nx729j-gn5-host/r{revision}-provider/H6ISP.mediacapture'
sp.run(['codesign','--verify','--strict',plugin],check=True)
sig=sp.check_output(['codesign','-dvvvv',plugin],stderr=sp.STDOUT,text=True)
assert 'Page size=16384' in sig
cd=re.search(r'^CDHash=([0-9a-f]{40})$',sig,re.M)[1]
addon=work/'kernel.macho.gpuaddon'
trust=work/'kernel.macho.trustcache'
addon.write_bytes(read('Payloads/'+addon.name))
before=runtime['read_addon'](addon)
key=runtime['TORCH_ADDON']
after=[(name,mode,plugin.read_bytes() if name==key else data) for name,mode,data in before]
assert [a[0] for a,b in zip(before,after) if a!=b]==[key]
runtime['write_addon'](addon,after)
assert runtime['read_addon'](addon)==after
original=tree.parent/'runtime/nx729j-owner-trust.bundle'
old,known=runtime['trust_modules'](original.read_bytes())
previous,allowed=runtime['trust_modules'](read('Payloads/'+trust.name))
assert previous[:len(old)]==old and len(allowed-known)==1
sp.run([sys.executable,tree/'scripts/trust-append-module.py',original,trust,cd],check=True)
new,updated=runtime['trust_modules'](trust.read_bytes())
assert new[:len(old)]==old and updated==known|{cd}
for f,key in [(addon,'gpu_addon'),(trust,'trust_cache')]:
    install(f,'Payloads/'+f.name)
    meta[key+'_sha256']=digest(f.read_bytes())
meta.update(kernel_sha256=digest(kernel.read_bytes()),payload_kernel_sha256=digest(blob),
            payload_sha256=digest(fat.read_bytes()),kernel_args=line)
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
assert result['payload_sha256']==meta['payload_sha256']
assert result['kernel_sha256']==meta['kernel_sha256']
(package/'embedded-check.json').write_text(json.dumps(dict(meta,cdhash=cd,
    plugin_sha256=digest(plugin.read_bytes()),image_sha256=result['image_sha256']),indent=2))
