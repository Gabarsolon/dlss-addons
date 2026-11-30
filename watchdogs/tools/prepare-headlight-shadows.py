"""Prepare a reversible Windy City II headlight-shadow switch (game closed).

Only the installed game's data is read/written; no game assets are distributed.
FCB/FAT layout reference: Gibbed.Disrupt by Rick (gibbed), zlib licensed.
This is an independent, deliberately restricted implementation for FAT v8/FCB v3.
"""
import argparse
import hashlib
import os
from pathlib import Path
import struct
import xml.etree.ElementTree as ET
import zlib


def fnv(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value


class Fcb:
    def __init__(self, data):
        self.data, self.pos, self.nodes = data, 16, []
        if data[:8] != b'nbCF\x03\0\0\0':
            raise ValueError('Expected unflagged FCB v3')
        self.root = self.node()
        if self.pos != len(data):
            raise ValueError('Trailing FCB data')

    def read(self, length):
        result = self.data[self.pos:self.pos + length]
        if len(result) != length:
            raise ValueError('Truncated FCB')
        self.pos += length
        return result

    def u32(self):
        return struct.unpack('<I', self.read(4))[0]

    def count(self):
        value = self.read(1)[0]
        return (self.u32(), value == 0xfe) if value >= 0xfe else (value, False)

    def node(self):
        count, reference = self.count()
        if reference:
            return self.nodes[count]
        result = [self.u32(), {}, []]
        self.nodes.append(result)
        fields, reference = self.count()
        if reference:
            raise ValueError('Unsupported field-count reference')
        for _ in range(fields):
            key = self.u32()
            start = self.pos
            size, reference = self.count()
            if reference:
                end = self.pos
                self.pos = start - size
                size, reference = self.count()
                if reference:
                    raise ValueError('Unsupported chained value reference')
                value = self.read(size)
                self.pos = end
            else:
                value = self.read(size)
            if key in result[1]:
                raise ValueError('Duplicate field')
            result[1][key] = value
        result[2].extend(self.node() for _ in range(count))
        return result


def serialize(root):
    result = bytearray(16)
    objects = fields = 0

    def count(value):
        result.extend(bytes([value]) if value < 254 else b'\xff' + struct.pack('<I', value))

    def node(item):
        nonlocal objects, fields
        name, values, children = item
        objects += len(children)
        fields += len(values)
        count(len(children))
        result.extend(struct.pack('<I', name))
        count(len(values))
        for key, value in values.items():
            result.extend(struct.pack('<I', key))
            count(len(value))
            result.extend(value)
        for child in children:
            node(child)

    node(root)
    struct.pack_into('<4sHHII', result, 0, b'nbCF', 3, 0, objects, fields)
    return bytes(result)


def restore_shadows(root):
    shadow_key = zlib.crc32(b'bCastShadow')
    changed = []
    visited = set()

    def node(item):
        if id(item) in visited:
            return
        visited.add(id(item))
        values = item[1]
        names = [v.rstrip(b'\0').decode('ascii', errors='replace') for v in values.values()
                 if v.startswith(b'Vehicle.Vehicle_Headlight')]
        # Auxiliary GI lights and cinematic presets must retain their settings.
        if names and not names[0].startswith('Vehicle.Vehicle_HeadlightGI') and '.' not in names[0][8:]:
            if shadow_key not in values or values[shadow_key] != b'':
                raise ValueError(f'Unexpected original shadow value: {names[0]}')
            values[shadow_key] = b'\x01'
            changed.append(names[0])
        for child in item[2]:
            node(child)

    node(root)
    if len(changed) != 10:
        raise ValueError(f'Expected 10 normal headlight presets, found {len(changed)}')
    return changed


def prepare(mod, enable=False):
    fat_path, dat_path = mod / 'tfowc2.fat', mod / 'tfowc2.dat'
    manifest = mod / 'wddlss-headlights.bin'
    if manifest.exists():
        raise ValueError('Already prepared; use the add-on checkbox to switch it')
    fat = fat_path.read_bytes()
    magic, version, flags, count = struct.unpack_from('<4I', fat)
    if magic != 0x46415433 or version != 8 or len(fat) != 20 + 16 * count:
        raise ValueError('Expected a complete FAT v8 archive without localizations')
    files = ET.parse(mod / 'tfowc2.nfo').getroot().iter('File')
    entry = next(x for x in files if x.get('Path') == r'generated\databases\generic\dynamiclightprefab.lib')
    name_hash = int(entry.get('Crc'))
    matches = [i for i in range(16, 16 + count * 16, 16)
               if struct.unpack_from('<I', fat, i)[0] == name_hash]
    if len(matches) != 1:
        raise ValueError('Ambiguous dynamiclightprefab entry')
    location = matches[0]
    original = fat[location:location + 16]
    _, size_scheme, packed_size, packed_offset = struct.unpack('<4I', original)
    offset = (packed_offset << 3) | (packed_size >> 29)
    size = packed_size & 0x1fffffff
    if size_scheme != 0 or offset != int(entry.get('FilePosition')) or size != int(entry.get('FileSize')):
        raise ValueError('Expected the original, uncompressed database entry')
    with dat_path.open('rb') as stream:
        stream.seek(offset)
        source = stream.read(size)
    before = Fcb(source)
    # A separate parse makes it possible to compare every original field below.
    after = Fcb(source)
    changed = restore_shadows(after.root)
    replacement = serialize(after.root)
    decoded = Fcb(replacement)
    if decoded.root != after.root:
        raise ValueError('Serialized database failed round-trip validation')
    differences = []

    def compare(a, b, path=()):
        if a[0] != b[0] or a[1].keys() != b[1].keys() or len(a[2]) != len(b[2]):
            raise ValueError('Database structure changed')
        differences.extend((path, k, a[1][k], b[1][k]) for k in a[1] if a[1][k] != b[1][k])
        for i, (ca, cb) in enumerate(zip(a[2], b[2])):
            compare(ca, cb, path + (i,))

    compare(before.root, decoded.root)
    if len(differences) != 10 or any(x[1:] != (zlib.crc32(b'bCastShadow'), b'', b'\x01') for x in differences):
        raise ValueError('Unexpected changes outside the 10 headlight shadow flags')
    backup = mod / 'tfowc2.fat.wddlss-original'
    if backup.exists() and backup.read_bytes() != fat:
        raise ValueError('An existing backup belongs to a different archive')
    if not backup.exists():
        with backup.open('xb') as stream:
            stream.write(fat)
    with dat_path.open('ab') as stream:
        # Original bytes remain intact. Only this new database is appended.
        new_offset = stream.tell()
        padding = (-new_offset) % 8
        stream.write(b'\0' * padding)
        new_offset += padding
        stream.write(replacement)
        stream.flush()
        os.fsync(stream.fileno())
    new_entry = struct.pack('<4I', name_hash, 0,
                            len(replacement) | ((new_offset & 7) << 29), new_offset >> 3)
    masked = fat[:location] + bytes(16) + fat[location + 16:]
    data = struct.pack('<5I', 0x31484c57, 1, len(fat), fnv(masked), location)
    data += original + new_entry
    data += struct.pack('<QII', new_offset, len(replacement), fnv(replacement))
    with manifest.open('xb') as stream:
        stream.write(data)
    if enable:
        patched = fat[:location] + new_entry + fat[location + 16:]
        temporary = mod / 'tfowc2.fat.wddlss-tmp'
        temporary.write_bytes(patched)
        os.replace(temporary, fat_path)
    print(f'Prepared {len(changed)} headlight presets; appended {len(replacement)} bytes.')
    print('Enabled for next launch.' if enable else 'Use the add-on checkbox; changes apply at the next launch.')
    print('Backup:', backup)
    print('Original database SHA256:', hashlib.sha256(source).hexdigest())
    return changed


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mod_folder', type=Path)
    parser.add_argument('--enable', action='store_true')
    args = parser.parse_args()
    prepare(args.mod_folder, args.enable)
