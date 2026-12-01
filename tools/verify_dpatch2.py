"""Verify release PE/PDB pairing and optional ZIP without launching GTA or writing files."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys
import uuid
import zipfile

parser = argparse.ArgumentParser()
parser.add_argument('root')
parser.add_argument('archive', nargs='?')
parser.add_argument('--version', default='0.9.1 + DPatch 2')
parser.add_argument('--protocol', type=int, default=7)
cli = parser.parse_args()
root = Path(cli.root)
asi = root / 'plugins' / 'iv-coop.asi'
pdb = root / 'symbols' / 'iv-coop.pdb'
binary = asi.read_bytes()
symbols = pdb.read_bytes()
pe = struct.unpack_from('<I', binary, 0x3C)[0]
assert binary[:2] == b'MZ' and binary[pe:pe+4] == b'PE\0\0'
machine, sections = struct.unpack_from('<HH', binary, pe + 4)
assert machine == 0x14C, 'Not x86'
assert struct.unpack_from('<H', binary, pe + 22)[0] & 0x2000, 'Not a DLL/ASI'
optional = pe + 24
assert struct.unpack_from('<H', binary, optional)[0] == 0x10B, 'Not PE32'
assert cli.version.encode('ascii') in binary, 'Missing requested version branding'
assert b'seatfix1' not in binary, 'Old build branding found'
section_start = optional + struct.unpack_from('<H', binary, pe + 20)[0]
def rva_offset(rva):
    for i in range(sections):
        size, va, raw_size, raw_at = struct.unpack_from('<IIII', binary, section_start + i*40 + 8)
        if va <= rva < va + max(size, raw_size):
            return raw_at + rva - va
    raise AssertionError('RVA outside PE sections')
debug_rva, debug_size = struct.unpack_from('<II', binary, optional + 96 + 6*8)
debug = rva_offset(debug_rva)
codeview = None
for at in range(debug, debug + debug_size, 28):
    kind, size, _, raw = struct.unpack_from('<IIII', binary, at + 12)
    cv = binary[raw:raw+size]
    if kind == 2 and cv[:4] == b'RSDS':
        codeview = cv
        break
assert codeview is not None, 'No CodeView PDB record'
guid = codeview[4:20]
age = codeview[20:24]
pdb_guid_at = symbols.find(guid)
assert symbols.startswith(b'Microsoft C/C++ MSF 7.00'), 'Not a native PDB'
assert pdb_guid_at >= 4 and symbols[pdb_guid_at-4:pdb_guid_at] == age, 'ASI/PDB signature mismatch'
files = {}
for path in sorted(root.rglob('*')):
    if path.is_file() and path.name != 'SHA256.json':
        files[path.relative_to(root).as_posix()] = {
            'bytes': path.stat().st_size,
            'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
        }
report = {
    'version': cli.version, 'protocol': cli.protocol, 'machine': 'x86 / PE32 DLL',
    'pdb_guid': str(uuid.UUID(bytes_le=guid)), 'pdb_age': struct.unpack('<I', age)[0],
    'pdb_pair_verified': True, 'files': files,
}
manifest = root / 'SHA256.json'
if manifest.exists():
    assert json.loads(manifest.read_text(encoding='utf-8'))['files'] == files, 'Checksum manifest differs from staged files'
    report['manifest_verified'] = True
if cli.archive:
    archive = Path(cli.archive)
    with zipfile.ZipFile(archive) as z:
        assert z.testzip() is None, 'ZIP CRC failure'
        expected = {p.relative_to(root).as_posix() for p in root.rglob('*') if p.is_file()}
        assert {i.filename for i in z.infolist() if not i.is_dir()} == expected, 'Unexpected/missing archive entries'
        for name in expected:
            assert z.read(name) == (root / name).read_bytes(), 'Archive differs from staging: ' + name
    report['archive'] = {'path': str(archive), 'bytes': archive.stat().st_size,
                         'sha256': hashlib.sha256(archive.read_bytes()).hexdigest(), 'verified': True}
print(json.dumps(report, ensure_ascii=False, indent=2))
