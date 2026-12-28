#!/usr/bin/env python3
"""Select the NX729J iOS partition in the original pinned storage provider."""
import os
from pathlib import Path

device = Path(os.environ['UNIXNU_DEVICE']).resolve()
target = device / 'drivers/ShengUfs/RootLayout.h'
text = target.read_text()
original = 'static const char wanted[] = "userdata";'
selected = 'static const char wanted[] = "unixnu";'
if original in text:
    target.write_text(text.replace(original, selected, 1))
elif selected not in text:
    raise SystemExit('NX729J root partition selector does not match the pinned upstream source')
print('NX729J partition resource: unixnu; Android userdata excluded')
