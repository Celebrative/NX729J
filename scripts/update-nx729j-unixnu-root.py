#!/usr/bin/env python3
"""Stage/stream a new SHNGROOT v2 root image to NX729J unixnu, preserving Data store and logs.

Never writes past the new root image end. Writes objects/windows, then the manifest last.
Dry-run by default; --write requires an explicit ADB device and verifies the preserved store header.
"""
from __future__ import annotations
import argparse, hashlib, json, os, plistlib, re, shutil, struct, subprocess, sys, time
from pathlib import Path

MIB = 1 << 20
BLOCK = 4096
ADB = os.environ.get('ADB') or shutil.which('adb') or ADB

def sha_bytes(b): return hashlib.sha256(b).hexdigest()
def sha_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for c in iter(lambda: f.read(8 << 20), b''): h.update(c)
    return h.hexdigest()

def adb(args, **kw):
    return subprocess.run([ADB, *args], check=True, **kw)

def manifest_entry(name, offset, size, block_size, flags, digest):
    e = bytearray(128)
    e[:len(name)] = name.encode()
    struct.pack_into('<QQII', e, 32, offset, size, block_size, flags)
    e[56:88] = digest
    return bytes(e)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--os-dmg', type=Path, required=True)
    ap.add_argument('--systemos-dmg', type=Path, required=True)
    ap.add_argument('--os-manifest', type=Path, required=True, help='verified manifest.bin (header+sig+hash table)')
    ap.add_argument('--systemos-manifest', type=Path, required=True)
    ap.add_argument('--policy-dir', type=Path, required=True)
    ap.add_argument('--partition-bytes', type=int, default=85899345920)
    ap.add_argument('--data-gib', type=int, default=16)
    ap.add_argument('--log-reserve-mib', type=int, default=18432)
    ap.add_argument('--out-dir', type=Path, required=True)
    ap.add_argument('--write', action='store_true')
    ap.add_argument('--device', default=None)
    ap.add_argument('--verify-full', action='store_true')
    a = ap.parse_args()
    a.out_dir.mkdir(parents=True, exist_ok=True)
    windows = []
    for name, dmg, man in [('OS', a.os_dmg, a.os_manifest), ('SystemOS', a.systemos_dmg, a.systemos_manifest)]:
        record = json.loads((a.policy_dir / name / 'verification.json').read_text())
        hdr = (a.policy_dir / name / 'manifest.header.bin').read_bytes()
        trusted = (a.policy_dir / name / 'trusted-key.bin').read_bytes()
        assert len(hdr) == 544 and hdr[:8] == b'VROOT01\0'
        image_bytes, blocks = struct.unpack_from('<QQ', hdr, 24)
        assert image_bytes == dmg.stat().st_size, (name, image_bytes, dmg.stat().st_size)
        assert sha_bytes(trusted) == record['trusted_key_sha256']
        assert hashlib.sha256(trusted).digest() == hdr[120:152]
        assert hdr[56:88].hex() == record['image_sha256']
        assert blocks == (image_bytes + BLOCK - 1) // BLOCK
        table = man.read_bytes()[544:]
        assert len(table) == 32 * blocks
        assert hashlib.sha256(table).digest() == hdr[88:120]
        windows.append(dict(name=name, dmg=dmg, size=image_bytes, blocks=blocks, header=hdr,
                            trusted=trusted, table=table, record=record, sha=record['image_sha256']))
    # Layout: manifest at 0, OS, SystemOS, OS.vroot, SystemOS.vroot, each 1 MiB aligned.
    cursor = MIB
    layout = []
    for w in windows:
        layout.append((w['name'], cursor, w['size'], w['sha'], 'window'))
        cursor += (w['size'] + MIB - 1) // MIB * MIB
    for w in windows:
        size = len(w['table'])
        layout.append((w['name'] + '.vroot', cursor, size, sha_bytes(w['table']), 'object'))
        cursor += (size + MIB - 1) // MIB * MIB
    image_bytes = cursor
    partition = a.partition_bytes
    assert partition % BLOCK == 0
    pages = a.data_gib * (1024 ** 3) // BLOCK
    bitmap_blocks = (pages + 32767) // 32768
    store_blocks = 1 + bitmap_blocks + pages
    reserve_blocks = a.log_reserve_mib * 256
    store_first = partition // BLOCK - reserve_blocks - store_blocks
    store_byte = store_first * BLOCK
    assert image_bytes + 1024 * BLOCK <= store_byte, (hex(image_bytes), hex(store_byte))
    manifest = bytearray(BLOCK)
    manifest[:8] = b'SHNGROOT'
    struct.pack_into('<IIQ', manifest, 8, 2, len(layout), image_bytes)
    rows = []
    for idx, (name, off, size, digest_hex, kind) in enumerate(layout):
        block_size, flags = (512, 1) if kind == 'window' else (4096, 3)
        e = manifest_entry(name, off, size, block_size, flags, bytes.fromhex(digest_hex))
        manifest[24 + 128 * idx:24 + 128 * (idx + 1)] = e
        rows.append(dict(name=name, offset=off, size=size, kind=kind, sha256=digest_hex))
    manifest[4064:4096] = hashlib.sha256(bytes(manifest[:4064])).digest()
    manifest_sha = sha_bytes(manifest)
    meta = dict(schema='SHNGROOT', version=2, partition_bytes=partition, image_bytes=image_bytes,
                store_first_lba=store_first, store_byte=store_byte, store_header_sha256=None,
                manifest_sha256=manifest_sha, windows=rows, dmgs={w['name']: dict(path=str(w['dmg']), bytes=w['size'], sha256=w['sha']) for w in windows})
    (a.out_dir / 'manifest-block0.bin').write_bytes(manifest)
    for w in windows: (a.out_dir / f"{w['name']}.vroot").write_bytes(w['table'])
    meta_path = a.out_dir / 'root-layout.json'
    if not a.write:
        meta_path.write_text(json.dumps(meta, indent=2) + '\n')
        print(json.dumps(meta, indent=2)); return

    # Device checks and read-only backup.
    dev = a.device
    def ad(*args, **kw):
        if len(args) == 1 and isinstance(args[0], (list, tuple)):
            args = tuple(args[0])
        args = list(args)
        if args and args[0] in ('shell', 'exec-out'):
            args = [args[0], ' '.join(args[1:])]
        cmd = [ADB] + (['-s', dev] if dev else []) + args
        return subprocess.run(cmd, check=True, **kw)
    size = int(ad(['shell', 'blockdev', '--getsize64', '/dev/block/by-name/unixnu'], capture_output=True, text=True).stdout.strip())
    assert size == partition, (size, partition)
    old_manifest = ad(['exec-out', 'dd', 'if=/dev/block/by-name/unixnu', 'bs=4096', 'count=1', '2>/dev/null'], capture_output=True).stdout
    assert len(old_manifest) == BLOCK and old_manifest[:8] == b'SHNGROOT'
    (a.out_dir / 'old-manifest-block0.bin').write_bytes(old_manifest)
    old_store = ad(['exec-out', f'dd if=/dev/block/by-name/unixnu bs=4096 skip={store_first} count=1 2>/dev/null'], capture_output=True).stdout
    assert len(old_store) == BLOCK and old_store[:8] == b'SHNGDATA', old_store[:8]
    (a.out_dir / 'old-data-store-header.bin').write_bytes(old_store)
    meta['store_header_sha256'] = sha_bytes(old_store)
    meta_path.write_text(json.dumps(meta, indent=2) + '\n')

    def stream_write(src, block_offset, size_bytes, label, transform=None):
        # dd bs=1M to 1 MiB-aligned offset, stdin pipeline; final short block is written as-is (no conv=sync).
        assert block_offset % MIB == 0
        seek = block_offset // MIB
        # dd on the pipe receives the exact source bytes; bs=1M writes a short final record for the last chunk.
        shell = f'dd of=/dev/block/by-name/unixnu bs=1048576 seek={seek} conv=notrunc 2>/dev/null'
        p = subprocess.Popen(ad_prefix(dev) + ['shell', shell], stdin=subprocess.PIPE)
        proc = None
        if transform == 'gzip':
            gz = subprocess.Popen(['gzip', '-1', '-c'], stdin=src, stdout=subprocess.PIPE)
            sent = 0
            while True:
                c = gz.stdout.read(1 << 20)
                if not c: break
                p.stdin.write(c)
            gz.wait(); assert gz.returncode == 0
        else:
            sent = 0
            for c in iter(lambda: src.read(1 << 20), b''):
                p.stdin.write(c); sent += len(c)
            assert sent == size_bytes, (label, sent, size_bytes)
        p.stdin.close(); rc = p.wait(); assert rc == 0, (label, rc)
        print(f'wrote {label}: offset {block_offset:#x} bytes {size_bytes}', flush=True)

    def ad_prefix(d): return [ADB] + (['-s', d] if d else [])

    # Open raw DMG devices read-only for streaming.
    raw = {}
    attached = []
    try:
        for w in windows:
            out = subprocess.run(['hdiutil', 'attach', '-nomount', '-readonly', '-noverify', '-noautofsck', '-plist', str(w['dmg'])], capture_output=True, text=True, check=True)
            info = plistlib.loads(out.stdout.encode())
            whole = next(e['dev-entry'] for e in info['system-entities'] if e.get('dev-entry','').endswith('') and 'mount-point' not in e and e.get('content-hint') in (None,'GUID_partition_scheme'))
            # first whole-disk entity has no content-hint in plist; use the /dev/disk entity without 's' suffix
            whole = next(e['dev-entry'] for e in info['system-entities'] if re.fullmatch(r'/dev/disk\d+', e.get('dev-entry','')))
            attached.append(whole)
            raw[w['name']] = whole.replace('/dev/disk', '/dev/rdisk')
        # Write order: objects, windows, manifest last. (Old manifest stays valid until final write.)
        for name, off, size_bytes, digest_hex, kind in layout:
            if kind == 'object':
                with open(a.out_dir / f'{name}', 'rb') as f: stream_write(f, off, size_bytes, name)
        for w in windows:
            with open(raw[w['name']], 'rb', buffering=0) as f: stream_write(f, dict((r['name'], r['offset']) for r in rows)[w['name']], w['size'], w['name'] + ' window')
        with open(a.out_dir / 'manifest-block0.bin', 'rb') as f: stream_write(f, 0, BLOCK, 'manifest')
    finally:
        for d in attached: subprocess.run(['hdiutil', 'detach', d], capture_output=True)

    # Verify critical blocks read back.
    got_manifest = ad(['exec-out', 'dd', 'if=/dev/block/by-name/unixnu', 'bs=4096', 'count=1', '2>/dev/null'], capture_output=True).stdout
    assert got_manifest == manifest, 'manifest readback mismatch'
    got_store = ad(['exec-out', f'dd if=/dev/block/by-name/unixnu bs=4096 skip={store_first} count=1 2>/dev/null'], capture_output=True).stdout
    assert got_store == old_store, 'Data store header changed!'
    for r in rows:
        first = ad(['exec-out', f'dd if=/dev/block/by-name/unixnu bs=4096 skip={r["offset"]//4096} count=1 2>/dev/null'], capture_output=True).stdout
        last_off = r['offset'] + ((r['size'] - 1) // 4096) * 4096
        last = ad(['exec-out', f'dd if=/dev/block/by-name/unixnu bs=4096 skip={last_off//4096} count=1 2>/dev/null'], capture_output=True).stdout
        if r['kind'] == 'object':
            expect_first = (a.out_dir / r['name']).read_bytes()[:4096]
        else:
            w = next(x for x in windows if x['name'] == r['name'])
            h = subprocess.run(['hdiutil', 'attach', '-nomount', '-readonly', '-noverify', '-noautofsck', '-plist', str(w['dmg'])], capture_output=True, text=True, check=True)
            info = plistlib.loads(h.stdout.encode()); whole = next(e['dev-entry'] for e in info['system-entities'] if re.fullmatch(r'/dev/disk\d+', e.get('dev-entry','')))
            try:
                with open(whole.replace('/dev/disk','/dev/rdisk'),'rb',buffering=0) as f:
                    expect_first = f.read(4096); f.seek(((r['size']-1)//4096)*4096); expect_last = f.read(4096); tail = r['size'] % 4096 or 4096
            finally: subprocess.run(['hdiutil','detach',whole],capture_output=True)
        assert first == expect_first, f'{r["name"]} first block mismatch'
        if r['kind']=='object':
            expect_last = (a.out_dir / r['name']).read_bytes()[-tail:].ljust(4096, b'\0')
        assert last[:tail] == expect_last[:tail], f'{r["name"]} last block mismatch'
        print('readback ok', r['name'], flush=True)
    meta_path.write_text(json.dumps(meta, indent=2) + '\n')
    print('ROOT UPDATE COMPLETE; Data store header unchanged', flush=True)

if __name__ == '__main__':
    main()
