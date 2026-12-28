#!/usr/bin/env python3
"""Encode NX vendor RM692H0 mode-switch packets; never invent panel commands.

The NX vendor DTS carries two BF068/RM692H0 panel nodes that share the same
60Hz and 120Hz timing-switch DCS commands but differ by one PHY timing byte:
  * variant 0 "1116p": clk_post 0x0c (matches the live ENTRY-106 PHY readback)
  * variant 1 "magic": clk_post 0x0d
The runtime selects the variant matching the firmware's live 60Hz PHY and
programs the matching 120Hz PHY table; only the vendor tables are emitted.
"""
import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DTS = ROOT / 'package/firmware/nx729j.dts'
HEADER = ROOT / 'package/Nx729jPanelModes.h'
DOC = ROOT / 'docs/reference/panel/nx729j-mode-switch.json'
# Variant 0 first: it is the table observed on this NX729J's live firmware.
VARIANTS = [
    ('1116p', 'qcom,mdss_dsi_bf068_rm692h0_6p97_1116p_dsc_cmd'),
    ('magic', 'qcom,mdss_dsi_bf068_rm692h0_6p97_magic_dsc_cmd'),
]


def block_after(text, start):
    """Return the body of the first brace block opening at or after start."""
    i = text.index('{', start) + 1
    depth = 1
    j = i
    while depth:
        if text[j] == '{':
            depth += 1
        elif text[j] == '}':
            depth -= 1
        j += 1
    return text[i:j - 1]


def panel_node(text, name):
    m = re.search(r'(?m)^\s*' + re.escape(name) + r'\s*\{', text)
    assert m, name
    return block_after(text, m.end() - 1)


def first_display_timings(node):
    m = re.search(r'qcom,mdss-dsi-display-timings\s*\{', node)
    assert m, 'missing display-timings'
    return block_after(node, m.end() - 1)


def parse_timings(node):
    timings = first_display_timings(node)
    out = {}
    for m in re.finditer(r'timing@(\d+)\s*\{', timings):
        body = block_after(timings, m.end() - 1)
        fr = re.search(r'qcom,mdss-dsi-panel-framerate\s*=\s*<(0x[0-9a-f]+)>', body)
        assert fr, m.group(0)
        hz = int(fr.group(1), 16)
        assert hz not in out, f'duplicate {hz}Hz timing in first display-timings block'
        phy = re.search(r'qcom,mdss-dsi-panel-phy-timings\s*=\s*\[([^\]]+)\]', body)
        assert phy, f'{hz}Hz phy-timings'
        phy_bytes = bytes(int(x, 16) for x in phy.group(1).split())
        assert len(phy_bytes) == 14
        sw = re.search(r'qcom,mdss-dsi-timing-switch-command\s*=\s*(\[[^\]]+\]|<[^>]+>)', body)
        assert sw, f'{hz}Hz timing-switch-command'
        val = sw.group(1)
        raw = bytes.fromhex(val[1:-1]) if val[0] == '[' else \
            b''.join(struct.pack('>I', int(x, 16)) for x in val[1:-1].split())
        mdp = re.search(r'qcom,mdss-mdp-transfer-time-us\s*=\s*<(0x[0-9a-f]+)>', body)
        out[hz] = {'raw': raw, 'phy': phy_bytes,
                   'transfer_us': int(mdp.group(1), 16) if mdp else None}
    return out


def encode_packets(raw):
    packets = []
    at = 0
    while at < len(raw):
        assert at + 7 <= len(raw)
        typ, last, vc, flags, delay = raw[at:at + 5]
        n = int.from_bytes(raw[at + 5:at + 7], 'big')
        at += 7
        assert typ == 0x39 and vc == 0 and n > 0 and n <= 32 and at + n <= len(raw)
        payload = raw[at:at + n]
        at += n
        # Host FIFO headers use LAST|LONG and the exact DCS payload, padded to words.
        packet = struct.pack('<I', 0xc0390000 | n) + payload
        packet += b'\xff' * ((-len(packet)) % 4)
        words = struct.unpack('<' + 'I' * (len(packet) // 4), packet)
        packets.append((words, delay, payload.hex()))
    assert packets[-1][2] == 'fe00'
    return packets


def build():
    text = DTS.read_text()
    parsed = {}
    for tag, name in VARIANTS:
        timings = parse_timings(panel_node(text, name))
        assert 60 in timings and 120 in timings, (tag, sorted(timings))
        parsed[tag] = timings
    base = VARIANTS[0][0]
    packets = {}
    for hz in (60, 120):
        p0 = encode_packets(parsed[base][hz]['raw'])
        for tag, _ in VARIANTS[1:]:
            p = encode_packets(parsed[tag][hz]['raw'])
            assert p == p0, f'{tag} {hz}Hz switch commands differ from {base}'
        packets[hz] = p0
        for tag, _ in VARIANTS:
            t = parsed[tag][hz]['transfer_us']
            assert t is None or t == 6235, (tag, hz, t)
    phy60 = [parsed[tag][60]['phy'] for tag, _ in VARIANTS]
    phy120 = [parsed[tag][120]['phy'] for tag, _ in VARIANTS]
    # The two vendor nodes must agree everywhere except the clk_post byte.
    for a, b in ((phy60[0], phy60[1]), (phy120[0], phy120[1])):
        diff = [i for i in range(14) if a[i] != b[i]]
        assert diff == [13] and {a[13], b[13]} == {0x0c, 0x0d}, (a.hex(), b.hex())
    assert phy60[0][13] == phy120[0][13] == 0x0c
    assert phy60[1][13] == phy120[1][13] == 0x0d

    headers = ['// SPDX-License-Identifier: BSD-2-Clause-Patent',
               '// Generated from NX vendor DTS by prepare-nx729j-panel-modes.py.',
               '#pragma once', '#include <stdint.h>', '#define NX_PANEL_PHY_VARIANTS 2',
               '// Variant 0 = 1116p node (clk_post 0x0c, live ENTRY-106 readback); variant 1 = magic node (0x0d).',
               '// Both nodes share identical vendor 60/120 timing-switch commands and differ only in clk_post.',
               'struct NxPanelPacket {uint8_t words,delay;uint32_t data[9];};']

    def emit_packets(hz):
        lines = [f'static const NxPanelPacket nx_panel_{hz}[]={{']
        for words, delay, _ in packets[hz]:
            lines.append(' {' + str(len(words)) + ',' + str(delay) + ',{' +
                         ','.join(hex(x) + 'u' for x in words) + '}},')
        lines.append('};')
        return lines

    headers += emit_packets(60)
    headers += emit_packets(120)

    def emit_phy(name, tables):
        rows = ['{'+','.join(hex(x) for x in table)+'}' for table in tables]
        return [f'static const uint8_t {name}[NX_PANEL_PHY_VARIANTS][14]={{'+','.join(rows)+'};']

    headers += emit_phy('nx_panel_phy_60', phy60)
    headers += emit_phy('nx_panel_phy_120', phy120)
    header_text = '\n'.join(headers) + '\n'

    record = {
        'variants': [{'index': i, 'tag': tag, 'node': name, 'phy_60': phy60[i].hex(), 'phy_120': phy120[i].hex()}
                     for i, (tag, name) in enumerate(VARIANTS)],
        'live_baseline_evidence': {
            'source': 'out/nx729j-ipados27-entry-106/log-capture/recovery-a/decoded/untagged-3ca91f4b',
            'live_phy_60': '001e080718220808080204001a0c',
            'matched_variant': 0,
            'only_difference_from_magic_node': 'byte 13 clk_post: live/variant0 0x0c, magic 0x0d',
        },
    }
    for hz in (60, 120):
        raw = parsed[base][hz]['raw']
        record[str(hz)] = {
            'packets': len(packets[hz]),
            'command_sha256': hashlib.sha256(raw).hexdigest(),
            'phy': phy60[0].hex() if hz == 60 else phy120[0].hex(),
            'phy_variants': [t.hex() for t in (phy60 if hz == 60 else phy120)],
            'dcs_payloads': [p for _, _, p in packets[hz]],
            'transfer_us': parsed[base][hz]['transfer_us'],
        }
    doc_text = json.dumps(record, indent=2) + '\n'
    return header_text, doc_text, record


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true', help='verify generated files are current without writing')
    args = parser.parse_args()
    header_text, doc_text, record = build()
    if args.check:
        if not HEADER.is_file() or HEADER.read_text() != header_text:
            raise SystemExit(f'{HEADER} is stale; run {Path(__file__).name}')
        if not DOC.is_file() or DOC.read_text() != doc_text:
            raise SystemExit(f'{DOC} is stale; run {Path(__file__).name}')
        print('Panel mode header/document current: ' + str({k: record[k]['packets'] for k in ('60', '120')}))
        return
    HEADER.write_text(header_text)
    DOC.write_text(doc_text)
    print('Encoded exact vendor60/120Hz switch packets (variants 0/1: clk_post 0x0c/0x0d): ' +
          str({k: record[k]['packets'] for k in ('60', '120')}))


if __name__ == '__main__':
    main()
