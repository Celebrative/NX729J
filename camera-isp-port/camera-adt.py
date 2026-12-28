"""NX729J camera discovery experiment on the existing r74 payload, host only."""
from pathlib import Path
import hashlib, json, os, shutil, struct, subprocess as sp, sys, tomllib

root=Path(__file__).resolve().parents[4]
out=root/'out'
repo=root/'work/nx729j-r53'
sys.path.insert(0,str(repo/'core/scripts'))
from unixnu.devicetree import platform_node

def parse(blob):
    nodes={}
    def walk(at,parent):
        start=at
        props,count=struct.unpack_from('<II',blob,at)
        at+=8
        values={}
        for _ in range(props):
            key,n=struct.unpack_from('<32sI',blob,at)
            at+=36
            n &= 0xffffff
            values[key.rstrip(b'\0').decode()]=blob[at:at+n]
            at+=(n+3)&~3
        name=values['name'].rstrip(b'\0').decode()
        path=parent+'/'+name if start else ''
        assert path not in nodes
        for _ in range(count):
            at=walk(at,path)
        nodes[path]=(start,at,count,values)
        return at
    assert walk(0,'')==len(blob)
    return nodes

def camera_tree(blob):
    # 24A446 MobileGestalt 1afa21f80 and 1afa295e0 read camera-rear;
    # 1afa2d828 reads camera-ui-version. Use stock values, no Apple driver match.
    stock=parse((root/'work/ios27-source/extracted/DeviceTree.d93ap.dtb').read_bytes())
    old=parse(blob)
    extra={'/arm-io/isp':['camera-rear'],'/product/camera':['camera-ui-version','flash']}
    edits=[]
    for path,keys in extra.items():
        parent,name=path.rsplit('/',1)
        assert path not in old
        offset,end,count,_=old[parent]
        props={key:struct.unpack('<I',stock[path][3][key])[0] for key in keys}
        edits.append((offset,end,count,platform_node(name,{'u32':props})))
    result=bytearray(blob)
    for offset,end,count,node in sorted(edits,reverse=True):
        struct.pack_into('<I',result,offset+4,count+1)
        result[end:end]=node
    new=parse(result)
    assert new.keys()==old.keys()|extra.keys()
    assert all(new[p][3]==old[p][3] for p in old)
    for path,keys in extra.items():
        assert all(new[path][3][k]==stock[path][3][k] for k in keys)
    return bytes(result)

def digest(data):
    return hashlib.sha256(data).hexdigest()

source=out/'nx729j-ios27-r74-camera'
work=out/'nx729j-ios27-r75-camera'
package=out/'nx729j-ios27-package-r75'
assert not package.exists()
work.mkdir(exist_ok=True,mode=0o700)
fat=work/'payload.img'
shutil.copyfile(source/'payload.img',fat)
meta=json.loads((source/'payload.json').read_text())
assert digest(fat.read_bytes())==meta['payload_sha256']=='1d6ab0f75bb62259990147e01b92cc304ddb7387af19283ec381a8db707df38e'
efi='::/EFI/UniXNU/'
def read(name):
    return sp.check_output(['mtype','-i',fat,efi+name])
def write(name,data):
    local=work/Path(name).name
    local.write_bytes(data)
    sp.run(['mcopy','-o','-i',fat,local,efi+name],check=True)
    assert read(name)==data
adt=camera_tree(read('Payloads/kernel.macho.adt'))
write('Payloads/kernel.macho.adt',adt)
cfg=read('unixnu.toml').replace(b'r74',b'r75')
meta['kernel_args']=meta['kernel_args'].replace('build-tag=r74','build-tag=r75')
assert tomllib.loads(cfg.decode())['entry'][0]['args']==meta['kernel_args']
write('unixnu.toml',cfg)
for file,key in [('kernel.macho','payload_kernel'),('scratch-data.img','data_ramdisk'),
                 ('kernel.macho.trustcache','trust_cache'),('kernel.macho.gpuaddon','gpu_addon')]:
    assert digest(read('Payloads/'+file))==meta[key+'_sha256']
meta.update(adt_sha256=digest(adt),payload_sha256=digest(fat.read_bytes()))
manifest=work/'payload.json'
manifest.write_text(json.dumps(meta,indent=2))
profile='ios-27.0.1-24A446-iphone16pro'
tree=out/'nx729j-ios27-r73-build/unixnu/nx729j'/profile/'nx729j_ios27_16k/tree'
os.environ.update(UNIXNU_PAGE_SIZE='16384',UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin',
                  PATH=f'{root}/work/lld-build/bin:/opt/local/libexec/llvm-23/bin:'+os.environ['PATH'])
sp.run([sys.executable,repo/'device-upstream-4c68819/scripts/build-nx729j-embedded-entry.py',
        '--core',repo/'core','--uefi',out/'nx729j-ios27-r65-build/uefi-sheng','--entry',work,
        '--payload',fat,'--manifest',manifest,'--dtb',tree/'build/nx729j/nx729j.dtb',
        '--output',package,'--revision','75','--image-prefix','nx729j-ios27-entry','--os',profile,
        '--fd-sha256','41e18e559cae8a13abed74494570fc56af5d3b6e1b3c4c6fc8fb1d5cd7170eb9'],check=True)
