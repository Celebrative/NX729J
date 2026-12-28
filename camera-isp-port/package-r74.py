"""Repackage the verified r73 FAT with the GN5 provider and matching owner entry."""
from pathlib import Path
import hashlib, json, os, re, runpy, shutil, subprocess as sp, sys, tomllib

root=Path(__file__).resolve().parents[4]
out=root/'out'
repo=root/'work/nx729j-r53'
profile='ios-27.0.1-24A446-iphone16pro'
base=out/'nx729j-ios27-r73-build/unixnu/nx729j'/profile/'nx729j_ios27_16k'
tree=base/'tree'
work=out/'nx729j-ios27-r74-camera'
package=out/'nx729j-ios27-package-r74'
plugin=out/'nx729j-gn5-host/r73-provider/H6ISP.mediacapture'
assert not package.exists()
work.mkdir(mode=0o700,exist_ok=True)
os.environ.update(UNIXNU_PAGE_SIZE='16384',UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
                  PATH=f'{root}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:'+os.environ['PATH'])
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def run(*args):
    sp.run(args,check=True)

runtime=runpy.run_path(str(tree/'scripts/build-nx729j-runtime.py'))
fat=work/'payload.img'
meta=json.loads((base/'payload/payload.json').read_text())
shutil.copyfile(base/'payload/payload.img',fat)
assert sha(fat)==meta['payload_sha256']=='2f8e4aa0ee1033b35caa0b24d42a671e81b4559b88851feade7be0dfb7040675'
run('codesign','--verify','--strict',plugin)
sig=sp.check_output(['codesign','-dvvvv',plugin],stderr=sp.STDOUT,text=True)
assert 'Page size=16384' in sig
cd=re.search(r'^CDHash=([0-9a-f]{40})$',sig,re.M)[1]
addon=work/'kernel.macho.gpuaddon'
trust=work/'kernel.macho.trustcache'
original=base/'runtime/nx729j-owner-trust.bundle'
assert sha(original)==meta['trust_cache_sha256']
before=runtime['read_addon'](base/'runtime/nx729j-gpuaddon.bin')
key=runtime['TORCH_ADDON']
after=[(name,mode,plugin.read_bytes() if name==key else data) for name,mode,data in before]
assert [a[0] for a,b in zip(before,after) if a!=b]==[key]
runtime['write_addon'](addon,after)
assert runtime['read_addon'](addon)==after
run(sys.executable,tree/'scripts/trust-append-module.py',original,trust,cd)
old,known=runtime['trust_modules'](original.read_bytes())
new,updated=runtime['trust_modules'](trust.read_bytes())
assert new[:len(old)]==old and updated==known|{cd}
meta.update(gpu_addon_sha256=sha(addon),trust_cache_sha256=sha(trust))
efi='::/EFI/UniXNU/'
cfg=work/'unixnu.toml'
def extract(name):
    return sp.check_output(['mtype','-i',fat,efi+name])
cfg.write_bytes(extract(cfg.name).replace(b'r73',b'r74'))
meta['kernel_args']=meta['kernel_args'].replace('build-tag=r73','build-tag=r74')
t=tomllib.loads(cfg.read_text())
assert t['boot']['default']=='xnu' and t['entry'][0]['args']==meta['kernel_args']
assert 'build-tag=r74' in meta['kernel_args'] and len(meta['kernel_args'])<1000
for f in (cfg,addon,trust):
    name=('' if f==cfg else 'Payloads/')+f.name
    run('mcopy','-o','-i',fat,f,efi+name)
    assert extract(name)==f.read_bytes()
for file,field in [('kernel.macho','payload_kernel'),('scratch-data.img','data_ramdisk'),('kernel.macho.adt','adt')]:
    assert hashlib.sha256(extract('Payloads/'+file)).hexdigest()==meta[field+'_sha256']
meta['payload_sha256']=sha(fat)
manifest=work/'payload.json'
manifest.write_text(json.dumps(meta,indent=2))
fd='41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9'
run(sys.executable,repo/'device-upstream-4c68819/scripts/build-nx729j-embedded-entry.py',
    '--core',repo/'core','--uefi',out/'nx729j-ios27-r65-build/uefi-sheng','--entry',work,
    '--payload',fat,'--manifest',manifest,'--dtb',tree/'build/nx729j/nx729j.dtb',
    '--output',package,'--revision','74','--image-prefix','nx729j-ios27-entry','--os',profile,'--fd-sha256',fd)
result=json.loads((package/'manifest.json').read_text())
image=package/'nx729j-ios27-entry-74.img'
assert sha(image)==result['image_sha256'] and image.stat().st_size<=96*1024*1024
assert result['payload_sha256']==sha(fat) and result['fd_sha256']==fd
assert result['kernel_sha256']==meta['kernel_sha256']
(package/'embedded-check.json').write_text(json.dumps(dict(meta,cdhash=cd,plugin_sha256=sha(plugin),
    image_sha256=sha(image)),indent=2))
