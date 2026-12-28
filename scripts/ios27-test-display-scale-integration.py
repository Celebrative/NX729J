#!/usr/bin/env python3
"""Host test for the guarded NX729J iOS 27 display scaling integration.

Covers the integrated CPU BGRA/half-float copy, stride/bounds rejection and
touch mapping logic, checks the guarded source hooks, and with --compile-check
replays the existing board compile recipes into a temporary directory without
modifying the phone, prepared build tree, or running a full image build.
"""
import argparse
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parent
# Isolated migration trees carry core/ directly; legacy fullmerge workspaces used
# the sibling UniXNU-core-sheng-baseline checkout.  Select whichever exists.
# The original scale-integration test validates the preserved pre-merge display
# baseline with the guarded NX scale hooks.  In the migration layout the
# workspace-level baseline checkout is the parent sibling; fall back to core/.
CORE = WORK.parent / 'UniXNU-core-sheng-baseline'
if not (CORE / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp').is_file():
    CORE = WORK / 'UniXNU-core-sheng-baseline'
if not (CORE / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp').is_file():
    CORE = WORK / 'core'
CORE_GOP = CORE / 'drivers/GopFramebuffer'
HELPER_DIR = ROOT / 'scripts'
SCALE_HEADER = CORE_GOP / 'NxIos27DisplayScale.h'
if not SCALE_HEADER.is_file():
    SCALE_HEADER = ROOT / 'package/NxIos27DisplayScale.h'
PREPARED_TREE = CORE / 'out/nx729j/ipados-27.0.1-24A446/nx729j_ipados27/tree'

TEST_CPP = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ios27-nx729j-display-scale.h"
#include "NxIos27DisplayScale.h"

static void check_bgra_frame() {
    assert(nx_ios27::kUiWidth == NX_IOS27_UI_WIDTH);
    assert(nx_ios27::kUiHeight == NX_IOS27_UI_HEIGHT);
    assert(nx_ios27::kPanelWidth == NX_IOS27_PANEL_WIDTH);
    assert(nx_ios27::kPanelHeight == NX_IOS27_PANEL_HEIGHT);
    assert(nx_ios27::kOutY == NX_IOS27_OUT_Y && nx_ios27::kOutHeight == NX_IOS27_OUT_HEIGHT);
    assert(nx_ios27::displayConfigOk(1116, 2480, 32, 0, 4480, 1206, 2622, 3));
    assert(!nx_ios27::displayConfigOk(1116, 2480, 32, 0, 4480, 1206, 2622, 2));
    assert(!nx_ios27::displayConfigOk(1206, 2622, 32, 0, 4864, 1206, 2622, 3));
    assert(!nx_ios27::displayConfigOk(1116, 2480, 32, 1, 4480, 1206, 2622, 3));
    assert(!nx_ios27::displayConfigOk(1116, 2480, 32, 0, 4000, 1206, 2622, 3));

    // Core header mapping must equal the reviewed scripts helper everywhere.
    uint32_t sx = 0, sy = 0, rx = 0, ry = 0;
    for (uint32_t y = 0; y < 2480; y += 3) {
        for (uint32_t x = 0; x < 1116; x += 5) {
            const int a = nx_ios27::srcForDst(x, y, &sx, &sy);
            const int b = nx_ios27_scale_src_for_dst(x, y, &rx, &ry);
            assert(a == b);
            if (a) { assert(sx == rx && sy == ry); assert(sx < 1206 && sy < 2622); }
        }
    }
    for (uint32_t y = 26; y <= 28; ++y)
        for (uint32_t x = 1114; x <= 1117; ++x)
            assert(nx_ios27::srcForDst(x, y, &sx, &sy) == nx_ios27_scale_src_for_dst(x, y, &rx, &ry));

    const uint64_t src_stride = 4864, dst_stride = 4480;
    const size_t src_bytes = (size_t)(src_stride * 2622), dst_bytes = (size_t)(dst_stride * 2480);
    uint32_t *src = nullptr, *dst = nullptr;
    assert(posix_memalign((void **)&src, 16, src_bytes + 64) == 0);
    assert(posix_memalign((void **)&dst, 16, dst_bytes + 128) == 0);
    for (uint32_t row = 0; row < 2622; ++row)
        for (uint32_t col = 0; col < 1206; ++col)
            src[(size_t)row * (src_stride / 4) + col] =
                0xff000000u | ((row & 0xfff) << 12) | (col & 0xfff);
    for (size_t i = 0; i < 8; ++i) src[(src_stride / 4) * 2622 + i] = 0x11223344u;
    memset(dst, 0x5a, dst_bytes + 128);
    assert(nx_ios27::scaleFrame(dst, dst_bytes, dst_stride, src, src_bytes, src_stride));
    for (uint32_t row = 0; row < 2480; ++row) {
        const uint32_t *out = (const uint32_t *)((const uint8_t *)dst + (uint64_t)row * dst_stride);
        for (uint32_t col = 0; col < 1116; ++col) {
            if (row < 27 || row >= 27 + 2426) { assert(out[col] == 0xff000000u); continue; }
            assert(nx_ios27::srcForDst(col, row, &sx, &sy));
            const uint32_t *in = (const uint32_t *)((const uint8_t *)src + (uint64_t)sy * src_stride);
            assert(out[col] == in[sx]);
        }
        for (uint32_t col = 1116; col < 1120; ++col) assert(out[col] == 0x5a5a5a5aU);
    }
    for (size_t i = 0; i < 32; ++i) assert(dst[dst_bytes / 4 + i] == 0x5a5a5a5aU);
    // Non-tight destination stride: row padding and trailing allocation stay untouched.
    const uint64_t pad_stride = 4608;
    const size_t pad_bytes = (size_t)(pad_stride * 2480);
    uint32_t *pad = nullptr;
    assert(posix_memalign((void **)&pad, 16, pad_bytes + 64) == 0);
    memset(pad, 0x33, pad_bytes + 64);
    assert(nx_ios27::scaleFrame(pad, pad_bytes, pad_stride, src, src_bytes, src_stride));
    for (uint32_t row = 0; row < 2480; ++row) {
        const uint32_t *out = (const uint32_t *)((const uint8_t *)pad + (uint64_t)row * pad_stride);
        for (uint32_t col = 1116; col < 1152; ++col) assert(out[col] == 0x33333333U);
        if (row < 27 || row >= 27 + 2426) assert(out[0] == 0xff000000u);
    }
    for (size_t i = 0; i < 16; ++i) assert(pad[pad_bytes / 4 + i] == 0x33333333U);
    // Invalid geometry/pointers must fail without writing.
    assert(!nx_ios27::scaleFrame(dst, dst_bytes, 4000, src, src_bytes, src_stride));
    assert(!nx_ios27::scaleFrame(dst, dst_bytes, dst_stride, src, src_bytes, 4000));
    assert(!nx_ios27::scaleFrame(dst, dst_bytes - 4, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27::scaleFrame(dst, dst_bytes, dst_stride, src, src_bytes - 4, src_stride));
    assert(!nx_ios27::scaleFrame(nullptr, dst_bytes, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27::scaleFrame((uint8_t *)dst + 2, dst_bytes - 2, dst_stride, src, src_bytes, src_stride));
    assert(!nx_ios27::scaleFrame(dst, dst_bytes, dst_stride, nullptr, src_bytes, src_stride));
    free(src); free(dst); free(pad);
}

static uint32_t reference_half(uint64_t pixel, const uint8_t *table) {
    const uint32_t r = uint32_t(pixel) & 0xffffu;
    const uint32_t g = uint32_t(pixel >> 16) & 0xffffu;
    const uint32_t b = uint32_t(pixel >> 32) & 0xffffu;
    const uint32_t rv = (r & 0x8000u) ? 0 : table[r];
    const uint32_t gv = (g & 0x8000u) ? 0 : table[g];
    const uint32_t bv = (b & 0x8000u) ? 0 : table[b];
    return 0xff000000u | (rv << 16) | (gv << 8) | bv;
}

static void check_half_frame() {
    uint8_t table[32768];
    for (uint32_t i = 0; i < 32768; ++i)
        table[i] = (uint8_t)(((i * 37u) >> 5) ^ (i & 0x3f));
    const uint64_t src_stride = 1206 * 8 + 64, dst_stride = 4480;
    const size_t src_bytes = (size_t)(src_stride * 2622), dst_bytes = (size_t)(dst_stride * 2480);
    uint8_t *src = nullptr, *dst = nullptr;
    assert(posix_memalign((void **)&src, 16, src_bytes + 64) == 0);
    assert(posix_memalign((void **)&dst, 16, dst_bytes + 128) == 0);
    for (uint32_t row = 0; row < 2622; ++row) {
        for (uint32_t col = 0; col < 1206; ++col) {
            const uint32_t r = (row * 131u + col * 17u) & 0xffffu;
            const uint32_t g = (row * 29u + col * 7u) & 0xffffu;
            const uint32_t b = (row * 53u + col * 11u) & 0xffffu;
            const uint64_t p = (uint64_t)r | ((uint64_t)g << 16) | ((uint64_t)b << 32) | (0x3c00ull << 48);
            memcpy(src + (uint64_t)row * src_stride + (uint64_t)col * 8, &p, 8);
        }
    }
    memset(dst, 0x5a, dst_bytes + 128);
    assert(nx_ios27::scaleHalfFrame(dst, dst_bytes, dst_stride, src, src_bytes, src_stride, table));
    for (uint32_t row = 0; row < 2480; ++row) {
        const uint32_t *out = (const uint32_t *)((const uint8_t *)dst + (uint64_t)row * dst_stride);
        for (uint32_t col = 0; col < 1116; ++col) {
            if (row < 27 || row >= 27 + 2426) { assert(out[col] == 0xff000000u); continue; }
            uint32_t sx = 0, sy = 0;
            assert(nx_ios27::srcForDst(col, row, &sx, &sy));
            uint64_t p = 0;
            memcpy(&p, src + (uint64_t)sy * src_stride + (uint64_t)sx * 8, 8);
            assert(out[col] == reference_half(p, table));
        }
        for (uint32_t col = 1116; col < 1120; ++col) assert(out[col] == 0x5a5a5a5aU);
    }
    for (size_t i = 0; i < 32; ++i) assert(dst[dst_bytes + i] == 0x5a);
    assert(!nx_ios27::scaleHalfFrame(dst, dst_bytes, dst_stride, src, src_bytes, src_stride, nullptr));
    assert(!nx_ios27::scaleHalfFrame(dst, dst_bytes, 4000, src, src_bytes, src_stride, table));
    assert(!nx_ios27::scaleHalfFrame(dst, dst_bytes - 4, dst_stride, src, src_bytes, src_stride, table));
    assert(!nx_ios27::scaleHalfFrame(dst, dst_bytes, dst_stride, src, src_bytes, 1206 * 8 - 8, table));
    assert(!nx_ios27::scaleHalfFrame(dst, dst_bytes, dst_stride, src, src_bytes - 4, src_stride, table));
    assert(!nx_ios27::scaleHalfFrame(nullptr, dst_bytes, dst_stride, src, src_bytes, src_stride, table));
    assert(!nx_ios27::scaleHalfFrame((uint8_t *)dst + 2, dst_bytes - 2, dst_stride, src, src_bytes, src_stride, table));
    assert(!nx_ios27::scaleHalfFrame(dst, dst_bytes, dst_stride, nullptr, src_bytes, src_stride, table));
    free(src); free(dst);
}

static void check_touch() {
    int ux = -1, uy = -1;
    nx_ios27_touch_map(0, 0, &ux, &uy);
    assert(ux == 0 && uy == 0);
    nx_ios27_touch_map(32767, 32767, &ux, &uy);
    assert(ux == 32767 && uy == 32767);
    // Top/bottom letterbox rows clamp to the logical UI edges.
    for (int n = 0; n <= 350; ++n) {
        nx_ios27_touch_map(n, n, &ux, &uy);
        assert(uy == 0);
    }
    for (int n = 32420; n <= 32767; ++n) {
        nx_ios27_touch_map(n, n, &ux, &uy);
        assert(uy == 32767);
    }
    // Panel row 27 -> UI row 0 and panel row 2452 -> UI row 2621.
    assert(nx_ios27_touch_axis(357, 2480, 27, 2426, 2622) == 0);
    assert(nx_ios27_touch_axis(32410, 2480, 27, 2426, 2622) == 32767);
    assert(nx_ios27_touch_axis(0, 1116, 0, 1116, 1206) == 0);
    assert(nx_ios27_touch_axis(32767, 1116, 0, 1116, 1206) == 32767);
    int lastX = -1, lastY = -1;
    for (int v = 0; v <= 32767; ++v) {
        int mx = 0, my = 0;
        nx_ios27_touch_map(v, v, &mx, &my);
        assert(mx == nx_ios27_touch_axis(v, 1116, 0, 1116, 1206));
        assert(my == nx_ios27_touch_axis(v, 2480, 27, 2426, 2622));
        assert(mx >= lastX && my >= lastY && mx >= 0 && mx <= 32767 && my >= 0 && my <= 32767);
        lastX = mx; lastY = my;
    }
}

int main() {
    check_bgra_frame();
    check_half_frame();
    check_touch();
    puts("PASS: integrated NX729J iOS27 BGRA/half scale, stride/bounds rejection, letterbox and touch mapping");
    return 0;
}
'''

def check_sources():
    driver = (CORE_GOP / 'NativeLegacyDisplay.cpp').read_text()
    probe = (ROOT / 'package/LegacyDisplayProbe.cpp').read_text()
    hid = (ROOT / 'drivers/ShengHidInput/NativeHidInput.cpp').read_text()
    header = SCALE_HEADER.read_text()

    for needle in (
        '#include "NxIos27DisplayScale.h"',
        'PE_parse_boot_argn("nx-ios27-scale"',
        'if(ios27Scale)return;',
        'nx_ios27::scaleFrame(',
        'nx_ios27::scaleHalfFrame(',
        '!ios27Scale && !gpuBypass && native_legacy_gpu_offer(',
        'if(ios27Scale){bw=nx_ios27::kPanelWidth;bh=nx_ios27::kPanelHeight;}',
        'native_legacy_gop_mapping_observed(this,bootMapping,panelWidth,panelHeight)',
        'installBootDimensions(reportWidth,reportHeight)',
    ):
        assert needle in driver, needle
    assert driver.index('if(ios27Scale)return;') < driver.index('PE_parse_boot_argn("sheng-dpu-scanout"')
    assert 'native_legacy_copy_pixels(' in driver and 'convertHalfRows(' in driver
    for needle in (
        'PE_parse_boot_argn("nx-ios27-scale"',
        'if(nativeIos27ScaleEnabled())enabled=3;',
        'if(gpu==1 && !nativeIos27ScaleEnabled())',
    ):
        assert needle in probe, needle
    for needle in (
        '../../scripts/ios27-nx729j-display-scale.h',
        'ios27TouchScaleEnabled()',
        'nx_ios27_touch_map(',
        'if(ios27Scale)ios27TouchMap(x,y);',
    ):
        assert needle in hid, needle
    assert 'static inline int scaleFrame' in header and 'static inline int scaleHalfFrame' in header
    assert 'kOutY = 27u' in header and 'kOutHeight = 2426u' in header

    # The existing NX prepare script must still find every patch anchor exactly once.
    anchors = [
        'static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;',
        '        if(memory)memory->release();\n        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));',
        'for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}',
        'mdp[kCtlFlush/4]=0x3;',
        '(mdp[kCtlFlush/4]&0x3)',
        '        shownSlot=pendingSlot;pendingSlot=-1;',
    ]
    for anchor in anchors:
        assert driver.count(anchor) == 1, anchor


def prepared_driver_source(temp: Path) -> Path:
    """Replay prepare-nx729j-display.py's patches on a temporary driver copy."""
    text = (CORE_GOP / 'NativeLegacyDisplay.cpp').read_text()
    old = 'static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;'
    new = 'static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018;\n    uint32_t kBootIova=0,kBootStride=0,nxPipeMask=0;'
    assert text.count(old) == 1
    text = text.replace(old, new)
    text = '#include "Nx729jDisplayResources.h"\nextern "C" {volatile uint32_t native_nx_display[32];}\n' + text
    needle = """        if(memory)memory->release();
        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));"""
    insert = """        if(memory)memory->release();
        PE_Video nxVideo={};
        volatile uint32_t *nxMdp=mdpMap?reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress()):nullptr;
        native_nx_display[0]=1;
        if(!nxMdp||PE_current_console(&nxVideo)||nxVideo.v_width!=1116||nxVideo.v_height!=2480||nxVideo.v_depth!=32||nxVideo.v_rotate||
           uint64_t(nxVideo.v_baseAddr)>0xffffffffULL||nxVideo.v_baseAddr!=bootMapping->getPhysicalAddress()) {
            native_nx_display[0]=2;OSSafeReleaseNULL(mdpMap);return;
        }
        kBootIova=uint32_t(nxVideo.v_baseAddr);kBootStride=nxVideo.v_rowBytes;
        native_nx_display[2]=kBootIova;native_nx_display[3]=kBootStride;
        NxDisplayPipe nxPipes[2]={};
        for(unsigned i=0;i<2;++i) {
            uint32_t v=kVig[i];nxPipes[i]={nxMdp[v/4],nxMdp[(v+8)/4],nxMdp[(v+0x14)/4],nxMdp[(v+0x24)/4]};
            native_nx_display[4+i*4]=nxPipes[i].size;native_nx_display[5+i*4]=nxPipes[i].xy;
            native_nx_display[6+i*4]=nxPipes[i].address;native_nx_display[7+i*4]=nxPipes[i].stride;
        }
        native_nx_display[12]=nxMdp[0x15000/4];native_nx_display[13]=nxMdp[0x15004/4];
        nxPipeMask=nx_display_pipe_mask(kBootIova,kBootStride,native_nx_display[12],native_nx_display[13],nxPipes);
        native_nx_display[1]=nxPipeMask;
        if(!nxPipeMask){native_nx_display[0]=3;OSSafeReleaseNULL(mdpMap);return;}
        native_nx_display[0]=4;
        const uint32_t nxIntf=0x35000;
        native_nx_display[16]=nxMdp[(nxIntf+0x288)/4];
        native_nx_display[17]=nxMdp[(nxIntf+0x28c)/4];
        native_nx_display[18]=nxMdp[(nxIntf+0x298)/4];
        native_nx_display[19]=nxMdp[(nxIntf+0xac)/4];
        native_nx_display[20]=nxMdp[(nxIntf+0x2b4)/4];
        native_nx_display[23]=nxMdp[(nxIntf+0x284)/4];
        uint32_t nxRefresh=nx_display_autorefresh_every_te(native_nx_display[20]);
        unsigned nxHz=native_legacy_refresh_hz();
        if(nxHz>=60 && native_nx_display[23]==1 && nxRefresh!=native_nx_display[20]) {
            nxMdp[(nxIntf+0x2b4)/4]=nxRefresh;__asm__ volatile("dsb sy" ::: "memory");
            native_nx_display[22]=1;
        }
        native_nx_display[21]=nxMdp[(nxIntf+0x2b4)/4];
        if(native_nx_display[22] && native_nx_display[21]!=nxRefresh) {
            nxMdp[(nxIntf+0x2b4)/4]=native_nx_display[20];__asm__ volatile("dsb sy" ::: "memory");
            native_nx_display[22]=2;
        }
        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));"""
    assert text.count(needle) == 1
    text = text.replace(needle, insert)
    oldloop = 'for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}'
    newloop = 'for(unsigned i=0;i<2;++i)if(nxPipeMask&(1u<<i)){uint32_t vig=kVig[i];mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}'
    assert text.count(oldloop) == 1
    text = text.replace(oldloop, newloop)
    assert text.count('mdp[kCtlFlush/4]=0x3;') == 1
    text = text.replace('mdp[kCtlFlush/4]=0x3;', 'mdp[kCtlFlush/4]=nxPipeMask;')
    assert text.count('(mdp[kCtlFlush/4]&0x3)') == 1
    text = text.replace('(mdp[kCtlFlush/4]&0x3)', '(mdp[kCtlFlush/4]&nxPipeMask)')
    needle = '        shownSlot=pendingSlot;pendingSlot=-1;'
    assert text.count(needle) == 1
    text = text.replace(needle, needle + '\n        native_nx_display[24]=mdp[(0x35000+0x298)/4];\n        native_nx_display[25]=mdp[(0x35000+0xac)/4];\n        native_nx_display[26]=mdp[(0x35000+0x2b4)/4];')
    src_dir = temp / 'src'
    shutil.copytree(CORE_GOP, src_dir, dirs_exist_ok=True, ignore=shutil.ignore_patterns('.git', 'build', '__pycache__'))
    shutil.copy2(SCALE_HEADER, src_dir / 'NxIos27DisplayScale.h')
    shutil.copyfile(ROOT / 'package/Nx729jDisplayResources.h', src_dir / 'Nx729jDisplayResources.h')
    abi = PREPARED_TREE / 'build/native-legacy-display/OriginalLegacyFramebufferABI.h'
    assert abi.is_file(), f'missing generated ABI {abi}'
    shutil.copyfile(abi, src_dir / 'OriginalLegacyFramebufferABI.h')
    out = src_dir / 'NativeLegacyDisplay.cpp'
    out.write_text(text)
    return out


def compile_command_from_recipe(recipe_path: Path, source: Path, output: Path, extra=()):
    record = json.loads(recipe_path.read_text().strip().rstrip(','))
    args = record['arguments']
    cmd, i = [], 0
    while i < len(args):
        value = args[i]
        if value == record['file']:
            cmd.append(str(source))
        elif value == '-o':
            cmd += ['-o', str(output)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier',
            '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
            '-I', str(PREPARED_TREE / '.cache/xnu-work/osfmk'), *extra]
    return cmd, record['directory']


def compile_check():
    if not PREPARED_TREE.is_dir():
        raise SystemExit(f'prepared build tree missing: {PREPARED_TREE}')
    recipe = PREPARED_TREE / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    assert recipe.is_file(), recipe
    with tempfile.TemporaryDirectory(prefix='ios27-scale-compile-') as td:
        temp = Path(td)
        driver = prepared_driver_source(temp)
        cmd, cwd = compile_command_from_recipe(recipe, driver, temp / 'NativeLegacyDisplay.o', ['-I', str(driver.parent)])
        r = subprocess.run(cmd, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if r.returncode: raise SystemExit('NativeLegacyDisplay.cpp compile failed\n' + r.stdout[-5000:])
        print('PASS compile: NativeLegacyDisplay.cpp (with prepare-nx729j-display.py patches, arm64e -Werror)')

        probe = ROOT / 'package/LegacyDisplayProbe.cpp'
        cmd, cwd = compile_command_from_recipe(recipe, probe, temp / 'LegacyDisplayProbe.o')
        r = subprocess.run(cmd, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if r.returncode: raise SystemExit('LegacyDisplayProbe.cpp compile failed\n' + r.stdout[-5000:])
        print('PASS compile: LegacyDisplayProbe.cpp (arm64e -Werror)')

        hid_record = json.loads((PREPARED_TREE / 'build/sheng-source-drivers/NativeHidInput.command.json').read_text())
        # Reuse the stored board source-compile recipe, redirecting output to temp.
        cmd = []
        i = 0
        while i < len(hid_record):
            value = hid_record[i]
            if value == '-o':
                cmd += ['-o', str(temp / 'NativeHidInput.o')]
                i += 2
                continue
            if value.endswith('NativeHidInput.cpp'):
                cmd.append(str(ROOT / 'drivers/ShengHidInput/NativeHidInput.cpp'))
                i += 1
                continue
            cmd.append(value)
            i += 1
        cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier']
        r = subprocess.run(cmd, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if r.returncode: raise SystemExit('NativeHidInput.cpp compile failed\n' + r.stdout[-5000:])
        print('PASS compile: NativeHidInput.cpp (device source API recipe, arm64e -Werror)')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--compile-check', action='store_true', help='also compile changed C++ with prepared board recipes into temp files')
    args = parser.parse_args()
    check_sources()
    with tempfile.TemporaryDirectory(prefix='ios27-scale-host-') as td:
        src = Path(td) / 'check.cpp'
        exe = Path(td) / 'check'
        src.write_text(TEST_CPP)
        subprocess.run(['xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O2',
                        '-I', str(HELPER_DIR), '-I', str(CORE_GOP), str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print('PASS source integration guards and prepare-nx729j-display.py anchors')
    if args.compile_check:
        compile_check()


if __name__ == '__main__':
    main()
