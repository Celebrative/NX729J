#!/usr/bin/env python3
"""Generate the NX729J SM8550 IPA v5.5 register/endpoint/memory table from pinned Linux mainline sources.

The board DTS declares qcom,ipa-hw-ver = <0x18> (IPA v5.5). QcomBaseband ships a generated IPA v4.2 (SC7180)
table; this derives the v5.5 numeric table for the NX729J board adapter from Linux drivers/net/ipa:

  ipa_reg.h, reg/ipa_reg-v5.5.c, reg.h, gsi_reg.h, reg/gsi_reg-v5.0.c,
  ipa_data.h, data/ipa_data-v5.5.c, ipa_endpoint.h, ipa_mem.h, ipa_version.h

at commit 741be8d29b7ed4f9410ff8e70589e93b816f150a. Usage:

  prepare-nx729j-ipa-v55.py LINUX_TREE OUTPUT_HEADER

LINUX_TREE is a sparse checkout/copy containing drivers/net/ipa at that commit. Nothing is downloaded here.
"""
import hashlib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

COMMIT = '741be8d29b7ed4f9410ff8e70589e93b816f150a'
INPUTS = {
    'drivers/net/ipa/ipa_reg.h': '1f9c76df72fc694b1bdd5f1486fcdc65363aa1a284f8e507f970ae3058451845',
    'drivers/net/ipa/reg/ipa_reg-v5.5.c': '22b1be6e7eb2e06148bc84575b86a9fde90cbdd730efcd1764b4c07af70df538',
    'drivers/net/ipa/reg.h': '83409939a17aea9140fc40ef760c30722e725aaf6aa6891a7f189bf0040c71eb',
    'drivers/net/ipa/gsi_reg.h': '2e51a2fbfbac356d38a4f9ad983f2a6a8d661c567a737c8e44536c8b3927dd47',
    'drivers/net/ipa/reg/gsi_reg-v5.0.c': 'ea5f57de6f3ee01146005b8df6c707b1a3788eb18f89f451716432f9414b0bb1',
    'drivers/net/ipa/ipa_data.h': 'dba9f397cc4bd5a4a1a841657241fe374fb1410c1f08110daa1952ec75ec7ab1',
    'drivers/net/ipa/data/ipa_data-v5.5.c': '388b7406e03de4e59665a45df743acd2e36036aba529d8a2f2eb80ecdc827e37',
    'drivers/net/ipa/ipa_endpoint.h': '69796a596939bd04be3c1a44447061e0d3d0725789ecbcb74169e4d2b60b7e71',
    'drivers/net/ipa/ipa_mem.h': 'bd84821bd4687a736ed4e819f735bea1c66c800ff812b608435d900619a3c020',
    'drivers/net/ipa/ipa_version.h': 'a24217ef5efc7af28550f48be7e981b236f695ceeb2699d0193a4337ed9b1582',
}
STUBS = {
    'linux/types.h': '''#ifndef _STUB_LINUX_TYPES_H
#define _STUB_LINUX_TYPES_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef uint8_t __u8; typedef uint16_t __u16; typedef uint32_t __u32; typedef uint64_t __u64;
typedef u16 __le16; typedef u32 __le32; typedef u64 __le64; typedef u16 __be16; typedef u32 __be32; typedef u64 __be64;
typedef unsigned long ulong; typedef void *dma_addr_t; typedef u64 phys_addr_t;
#endif
''',
    'linux/bits.h': '''#ifndef _STUB_LINUX_BITS_H
#define _STUB_LINUX_BITS_H
#define BIT(nr) (1UL << (nr))
#define BIT_ULL(nr) (1ULL << (nr))
#define GENMASK(h, l) (((~0UL) - (1UL << (l)) + 1) & (~0UL >> (64 - 1 - (h))))
#define GENMASK_ULL(h, l) (((~0ULL) - (1ULL << (l)) + 1) & (~0ULL >> (64 - 1 - (h))))
#endif
''',
    'linux/array_size.h': '#ifndef _STUB_LINUX_ARRAY_SIZE_H\n#define _STUB_LINUX_ARRAY_SIZE_H\n#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))\n#endif\n',
    'linux/bug.h': '''#ifndef _STUB_LINUX_BUG_H
#define _STUB_LINUX_BUG_H
#define BUG_ON(x) ((void)0)
#define WARN_ON(x) (0)
#define WARN_ON_ONCE(x) (0)
#define WARN(condition, format...) (!!(condition))
static inline int __ffs(unsigned long x) { return x ? __builtin_ctzll(x) : 0; }
#endif
''',
    'linux/log2.h': '#ifndef _STUB_LINUX_LOG2_H\n#define _STUB_LINUX_LOG2_H\n#define ilog2(n) (63 - __builtin_clzll((unsigned long long)(n)))\n#endif\n',
    'linux/workqueue.h': '''#ifndef _STUB_LINUX_WORKQUEUE_H
#define _STUB_LINUX_WORKQUEUE_H
#define DECLARE_BITMAP(name, bits) unsigned long name[((bits) + 63) / 64]
struct work_struct { int dummy; };
struct delayed_work { struct work_struct work; };
#endif
''',
}
REG_MACRO = re.compile(r'^\s*REG(_STRIDE)?(_FIELDS)?\((\w+),\s*(\w+),\s*([^,)]+)(?:,\s*([^)]+))?\);', re.M)


def registers(path):
    text = path.read_text()
    fields = {}
    for m in re.finditer(r'static const u32 reg_(\w+)_fmask\[\] = \{(.*?)\n\};', text, re.S):
        fields[m.group(1)] = re.findall(r'\[(\w+)\]\s*=', m.group(2))
    regs = []
    for m in REG_MACRO.finditer(text):
        name, lower, has_fields = m.group(3), m.group(4), bool(m.group(2))
        regs.append((name, fields.get(lower, []) if has_fields else []))
    return regs


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    tree, output = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    for relative, expected in INPUTS.items():
        path = tree / relative
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            sys.exit(f'{relative}: missing or differs from pinned Linux {COMMIT} input')
    ipa = tree / 'drivers/net/ipa'
    ipa_regs, gsi_regs = registers(ipa / 'reg/ipa_reg-v5.5.c'), registers(ipa / 'reg/gsi_reg-v5.0.c')
    prog = ['#include <stdio.h>', '#include "ipa_reg.h"', '#include "gsi_reg.h"', '#include "ipa_data.h"', '#include "ipa_mem.h"',
            'static void reg_out(const char *p, const char *n, const struct regs *rs, unsigned id, unsigned nf, const unsigned *fi, const char *const *fn) {',
            '  const struct reg *r = rs->reg[id];',
            '  if (!r) { printf("/* %s_%s: not on this version */\\n", p, n); return; }',
            '  printf("#define %s_%s 0x%05x\\n", p, n, r->offset);',
            '  if (r->stride) printf("#define %s_%s_STRIDE 0x%x\\n", p, n, r->stride);',
            '  for (unsigned i = 0; i < nf; i++) if (fi[i] < r->fcount && r->fmask[fi[i]]) printf("#define %s_%s_%s 0x%08x\\n", p, n, fn[i], r->fmask[fi[i]]);',
            '}', 'int main(void) {']
    for prefix, regs, table in (('CIPA', ipa_regs, 'ipa_regs_v5_5'), ('CGSI', gsi_regs, 'gsi_regs_v5_0')):
        for name, fields in regs:
            ids = ', '.join(fields) or '0'
            names = ', '.join('"%s"' % f for f in fields) or '""'
            prog.append('  { static const unsigned fi[] = { %s }; static const char *const fn[] = { %s };'
                        ' reg_out("%s", "%s", &%s, %s, %d, fi, fn); }' % (ids, names, prefix, name, table, name, len(fields)))
    prog += [
        '  const struct ipa_data *d = &ipa_data_v5_5;',
        '  printf("\\n#define CIPA_VERSION %u\\n#define CIPA_BACKWARD_COMPAT 0x%x\\n#define CIPA_MODEM_ROUTE_COUNT %u\\n", d->version, d->backward_compat, d->modem_route_count);',
        '  printf("#define CIPA_CORE_CLOCK_RATE %u\\n#define CIPA_SMEM_SIZE 0x%x\\n#define CIPA_IMEM_ADDR 0x%x\\n#define CIPA_IMEM_SIZE 0x%x\\n", d->power_data->core_clock_rate, d->mem_data->smem_size, d->mem_data->imem_addr, d->mem_data->imem_size);',
        '  printf("\\nstatic const struct cipa_qsb cipa_qsb[] = {\\n");',
        '  for (unsigned i = 0; i < d->qsb_count; i++) printf("    { %u, %u, %u },\\n", d->qsb_data[i].max_writes, d->qsb_data[i].max_reads, d->qsb_data[i].max_reads_beats);',
        '  printf("};\\n\\nstatic const struct cipa_endpoint cipa_endpoints[%u] = {\\n", d->endpoint_count);',
        '  for (unsigned i = 0; i < d->endpoint_count; i++) { const struct ipa_gsi_endpoint_data *e = &d->endpoint_data[i];',
        '    const struct ipa_endpoint_config *c = &e->endpoint.config;',
        '    if (!e->channel.tre_count && !e->endpoint_id && !e->channel_id) { printf("    { 0 },\\n"); continue; }',
        '    printf("    { %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, ", e->ee_id, e->channel_id, e->endpoint_id, e->toward_ipa,',
        '      e->channel.tre_count, e->channel.event_count, e->channel.tlv_count, e->endpoint.filter_support, c->resource_group, c->checksum,',
        '      c->qmap, c->aggregation, c->status_enable, c->dma_mode, c->dma_endpoint);',
        '    if (e->toward_ipa) printf("%u, %u, %u, 0, 0, 0, 0, 0, 0 },\\n", c->tx.seq_type, c->tx.seq_rep_type, c->tx.status_endpoint);',
        '    else printf("0, 0, 0, %u, %u, %u, %u, %u, %u },\\n", c->rx.buffer_size, c->rx.pad_align, c->rx.aggr_time_limit, c->rx.aggr_hard_limit,',
        '      c->rx.aggr_close_eof, c->rx.holb_drop); }',
        '  printf("};\\n\\n#define CIPA_RSRC_GROUP_SRC_COUNT %u\\n#define CIPA_RSRC_GROUP_DST_COUNT %u\\n", d->resource_data->rsrc_group_src_count, d->resource_data->rsrc_group_dst_count);',
        '  printf("static const uint32_t cipa_resource_src[][%d][2] = {\\n", IPA_RESOURCE_GROUP_MAX);',
        '  for (unsigned i = 0; i < d->resource_data->resource_src_count; i++) { printf("    {"); for (unsigned g = 0; g < IPA_RESOURCE_GROUP_MAX; g++) printf(" { %u, %u },", d->resource_data->resource_src[i].limits[g].min, d->resource_data->resource_src[i].limits[g].max); printf(" },\\n"); }',
        '  printf("};\\nstatic const uint32_t cipa_resource_dst[][%d][2] = {\\n", IPA_RESOURCE_GROUP_MAX);',
        '  for (unsigned i = 0; i < d->resource_data->resource_dst_count; i++) { printf("    {"); for (unsigned g = 0; g < IPA_RESOURCE_GROUP_MAX; g++) printf(" { %u, %u },", d->resource_data->resource_dst[i].limits[g].min, d->resource_data->resource_dst[i].limits[g].max); printf(" },\\n"); }',
        '  printf("};\\n\\nstatic const struct cipa_mem cipa_mem[] = {\\n");',
        '  for (unsigned i = 0; i < d->mem_data->local_count; i++) { const struct ipa_mem *m = &d->mem_data->local[i]; printf("    { %u, 0x%x, 0x%x, %u },\\n", m->id, m->offset, m->size, m->canary_count); }',
        '  printf("};\\n#define CIPA_MEM_COUNT %u\\n", d->mem_data->local_count);',
        '  printf("#define CIPA_EP_AP_COMMAND_TX %u\\n#define CIPA_EP_AP_LAN_RX %u\\n#define CIPA_EP_AP_MODEM_TX %u\\n#define CIPA_EP_AP_MODEM_RX %u\\n#define CIPA_EP_COUNT %u\\n", IPA_ENDPOINT_AP_COMMAND_TX, IPA_ENDPOINT_AP_LAN_RX, IPA_ENDPOINT_AP_MODEM_TX, IPA_ENDPOINT_AP_MODEM_RX, IPA_ENDPOINT_COUNT);',
        '  return 0; }']
    with tempfile.TemporaryDirectory(prefix='nx729j-ipa-') as td:
        temp = Path(td)
        stubs = temp / 'stubs'
        for name, text in STUBS.items():
            path = stubs / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        (temp / 'dump.c').write_text('\n'.join(prog) + '\n')
        sources = [temp / 'dump.c', ipa / 'reg/ipa_reg-v5.5.c', ipa / 'reg/gsi_reg-v5.0.c', ipa / 'data/ipa_data-v5.5.c']
        result = subprocess.run(['cc', '-std=gnu11', '-w', '-I', str(stubs), '-I', str(ipa), '-I', str(ipa / 'reg'),
                                 *map(str, sources), '-o', str(temp / 'dump')], capture_output=True, text=True)
        if result.returncode:
            sys.exit(result.stderr[-6000:])
        body = subprocess.run([str(temp / 'dump')], check=True, capture_output=True, text=True).stdout
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text('/* SPDX-License-Identifier: BSD-2-Clause */\n'
                      '/* Generated by prepare-nx729j-ipa-v55.py from Linux %s drivers/net/ipa/reg/ipa_reg-v5.5.c, reg/gsi_reg-v5.0.c,\n'
                      '   data/ipa_data-v5.5.c (SM8550 IPA v5.5). Numeric register/field masks and configuration data; do not edit by hand. */\n'
                      '#ifndef NX729J_IPA_V55_H\n#define NX729J_IPA_V55_H\n#include <stdint.h>\n\n'
                      'struct cipa_qsb { uint8_t max_writes, max_reads, max_reads_beats; };\n'
                      'struct cipa_mem { uint32_t id, offset, size, canaries; };\n'
                      'struct cipa_endpoint { uint8_t ee, channel, endpoint, toward_ipa; uint16_t tre_count, event_count; uint8_t tlv_count, filter,\n'
                      '    resource_group, checksum, qmap, aggregation, status_enable, dma_mode, dma_endpoint, tx_seq_type, tx_seq_rep_type,\n'
                      '    tx_status_endpoint; uint32_t rx_buffer_size, rx_pad_align, rx_aggr_time_limit; uint8_t rx_aggr_hard_limit,\n'
                      '    rx_aggr_close_eof, rx_holb_drop; };\n\n%s\n#endif\n' % (COMMIT, body))
    print(f'{output}: {body.count("#define")} defines, {hashlib.sha256(output.read_bytes()).hexdigest()}')


if __name__ == '__main__':
    main()
