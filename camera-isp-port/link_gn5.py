"""Incremental NX729J link using the r73 build's recorded XNU inputs."""
import hashlib, json, os, re, shlex, shutil, subprocess as sp, sys
from pathlib import Path

def link(tree,tmp,objects,out,dest=None):
    tree=Path(tree).resolve()
    dest=Path(dest) if dest else out/'nx729j-ios27-r80-camera'
    if not dest.is_absolute():
        dest=out/dest
    dest.mkdir(exist_ok=False,mode=0o700)
    obj=tree/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    base=tree.parent/'kernel'
    rev=int(dest.name.split('-r')[-1].split('-')[0])
    def remap(text):
        return re.sub(r'/(?:[^\s\'\",]*/)?out/nx729j-ios27-r\d+-build/unixnu/nx729j/[^/]+/[^/]+/tree', str(tree), text)
    assert (obj/'.page-size-mode').read_text().strip()=='1'
    env=dict(os.environ,RC_ProjectSourceVersion='12377.121.6',UNIXNU_PAGE_SIZE='16384',
             UNIXNU_LLVM_BIN='/opt/local/libexec/llvm-23/bin')
    def run(*cmd,cwd=tree):
        sp.run(cmd,cwd=cwd,env=env,check=True)
    old=tree/'build/native-legacy-display/libNativeLegacyDisplay.late.a'
    archive=tmp/old.name
    shutil.copyfile(old,archive)
    run('xcrun','ar','d',archive,'PaganiTorchIos.late.o')
    for stem in ('Gn5Camera','PaganiTorchIos'):
        run('/opt/local/libexec/llvm-23/bin/llvm-objcopy','--remove-section=__DATA,__mod_init_func',
            '--globalize-symbol=__GLOBAL__sub_I_'+stem+'.cpp',tmp/(stem+'.o'),tmp/(stem+'.late.o'))
    # QcomCamera and the Adreno ArmSmmu4K implementation are already linked.
    new=[p for p in objects if p.stem not in ('Gn5Camera','PaganiTorchIos','QcomCamHw')
         and not p.stem.startswith('ArmSmmu4K')]+sorted(tmp.glob('*.late.o'))
    run('xcrun','ar','rcs',archive,*new)
    flags=shlex.split(remap((obj/'.LDFLAGS').read_text().strip('\0\n')))
    libs=remap(next(obj.glob('*.link/*.linkarchives')).read_text())
    assert libs.count(str(old))==1 and flags[-1]=='-lcc_kext'
    native=dest/'mach.development.bcm2837.unstripped.noctf'
    filelist=obj/'link.filelist'
    if int(dest.name.split('-r')[-1].split('-')[0])>=105:
        # Use the UniXNU XNU-12377 process filter verbatim. Keep the r73
        # source, object and filelist intact for the unfiltered comparison.
        patch=Path(__file__).resolve().parents[2]/'core/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-vmm-present-proc-filter.patch'
        info=json.loads((obj/'bsd/DEVELOPMENT/hvg_sysctl.o.json').read_text().strip().rstrip(','))
        src=dest/'bsd/kern/hvg_sysctl.c'
        src.parent.mkdir(parents=True)
        shutil.copyfile(info['file'],src)
        run('git','apply','--include=bsd/kern/hvg_sysctl.c',patch,cwd=dest)
        assert 'native_vmm_present_hidden_in_list' in src.read_text()
        args=info['arguments']
        assert not any(a.startswith(('-MF','-MJ','-MD','-MMD','-save-temps')) for a in args)
        args[args.index(info['file'])]=str(src)
        replacement=dest/'hvg_sysctl.o'
        args[args.index('-o')+1]=str(replacement)
        run(*args,cwd=info['directory'])
        original=str(Path(info['directory'])/info['output'])
        files=filelist.read_text()
        assert files.count(original)==1
        filelist=dest/'link.filelist'
        filelist.write_text(files.replace(original,str(replacement)))
    run(*flags[:-1],'-filelist',filelist,'lastkerneldataconst.o','lastkernelconstructor.o',
        'nonlto.o','version.o','-o',native,flags[-1],*shlex.split(libs.replace(str(old),str(archive))),cwd=obj)
    log=(out/f'nx729j-ios27-r{rev}-build-runner.log').read_text()
    cmd=shlex.split(remap(next(l[2:] for l in log.splitlines() if '/emit_prelink.py --kernel ' in l)))
    assert Path(cmd[1]).resolve()==(tree/'kits/XnuPrelink/emit_prelink.py').resolve() and cmd[-2]=='--output'
    cmd[cmd.index('--kernel')+1]=native
    cmd[-1]=dest/'kernel.macho'
    run(sys.executable,*cmd[1:])
    before=json.loads((base/'kernel.json').read_text())
    after=json.loads((dest/'kernel.json').read_text())
    for key in ('missing','stubbed'):
        assert before[key]==after[key],key
    print(f'PASS {dest.name} prelink: exact baseline missing and stubbed sets')
