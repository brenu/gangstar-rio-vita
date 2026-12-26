#!/usr/bin/env python3
"""Read-only save/config snapshots for a matched hardware comparison."""
import argparse
import hashlib
import json
from pathlib import Path
from spawn_fps import DATA, ftp_get

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--host', default='192.168.3.79')
p.add_argument('--label', required=True)
a = p.parse_args()
if not a.label.replace('-', '').replace('_', '').isalnum():
    p.error('label must contain only letters, digits, hyphens or underscores')
folder = Path(__file__).resolve().parents[1] / 'work/hardware/session-20261226/near-mips-save-state' / a.label
folder.mkdir(parents=True, exist_ok=False)
manifest = {}
for relative in ('saves/Gangstar3.sav', 'saves/Missions.sav', 'saves/Gangstar3.preferences', 'installation-id.txt', 'perf.cfg'):
    data = ftp_get(a.host, DATA + relative)
    target = folder / relative
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)
    manifest[relative] = {'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}
(folder / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
print(json.dumps(manifest, indent=2))
