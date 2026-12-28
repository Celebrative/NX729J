#!/usr/bin/env python3
"""Stage SHA-pinned NX vendor GPU resources for the unmodified Sheng GPU recipes."""
import hashlib,json,os
from pathlib import Path
root=Path(__file__).resolve().parents[1]
device=Path(os.environ['UNIXNU_DEVICE']).resolve()
manifest=json.loads((device/'scripts/data/nx729j-gpu-firmware.json').read_text())
source=device/'.cache/firmware/nx729j-gpu'
pinfile=root/'scripts/data/adreno-inputs.json'
pins=json.loads(pinfile.read_text())
original=pins['firmware']
selected={}
# Verify every file before replacing any resolved-tree input. Private dump bytes
# stay local; the board manifest carries only hashes/provenance.
for alias,item in manifest['files'].items():
 data=(source/item['source']).read_bytes()
 if len(data)!=item['bytes'] or hashlib.sha256(data).hexdigest()!=item['sha256']:
  raise SystemExit('NX GPU input hash/size mismatch: '+item['source'])
 selected[alias]=data
for alias,data in selected.items():
 path=root/'.cache/firmware/sheng-gpu'/alias
 path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(data)
# Original fetch/build recipes still check length, SHA256 and Git-blob identity.
# The fetch recipe sees all local inputs preinstalled; it need not retrieve them.
pins['firmware']={'repository':source.as_uri(),'origin':manifest['origin'],
 'tree_sha':original.get('tree_sha',''),
 'files':{k:{a:v[a] for a in ('bytes','sha256','git_blob_sha1')} for k,v in manifest['files'].items()}}
pinfile.write_text(json.dumps(pins,indent=2)+'\n')
report=root/'build/nx729j/gpu-firmware-provenance.json';report.parent.mkdir(parents=True,exist_ok=True)
report.write_text(json.dumps({'selected':manifest,'reference_before_selection':original},indent=2)+'\n')
print('NX GPU inputs verified/staged; original GMU/SQE/ZAP builder and secure authentication unchanged')
