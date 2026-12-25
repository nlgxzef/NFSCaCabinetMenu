"""Extracts the files from the Need for Speed Carbon v1.0 arcade install CDs.

Usage: python ExtractCDs.py <folder with the CD files> <output folder>
           Every file, about 4.1 GB: Carbon (the game), SHELL (the menu), GVR, config and more.
           The installer's own files go to _installer.
       python ExtractCDs.py --menu <folder with the CD files> <menu folder>
           Only the files the cabinet menu needs, about 500 MB, laid out ready to use.

Put the contents of all 5 CDs in one folder first (data1.hdr and data1.cab to data6.cab are used).
Reads InstallShield 6 cabinets. Files that already exist in the output folder are kept.
"""
import hashlib
import os
import re
import struct
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor

SPLIT, COMPRESSED, INVALID = 1, 4, 8

AM_FILES = {n.lower() + '.am' for n in (
    'CARBON_Attract', 'CARBON_Career', 'CARBON_Selection', 'CARBON_TransLobby', 'DongleError', 'Launch_Game', 'Launch_Game_Error',
    'Purchase_Card_Dispense', 'Purchase_Card_Money_Prompt', 'CARBON_Customize_350Z', 'CARBON_Customize_CAMARO', 'CARBON_Customize_CARRERAGT',
    'CARBON_Customize_CHARGER69', 'CARBON_Customize_DB9', 'CARBON_Customize_ECLIPSEGT', 'CARBON_Customize_IMPREZAWRXSTI',
    'CARBON_Customize_MURCIELAGO', 'CARBON_Customize_MUSTANGSHLBYO')}
BIN_FILES = {'akplu3ds.dll', 'akpluamx.dll', 'akplubvs.dll', 'akpluimg.dll', 'akpluwav.dll', 'amplayer.exe', 'asyncflt.ax', 'gvrsound.dll', 'pixomatic.dll'}


def menu_path(path):
    """Where a file from the CDs goes in the menu folder, None if the menu doesn't need it"""
    low = path.lower()
    if low in ('gvr/dlls/msvcp71.dll', 'gvr/dlls/msvcr71.dll'):
        return 'bin/' + path.split('/')[-1]
    if not low.startswith('shell/'):
        return None
    path, low = path[6:], low[6:]
    if low.startswith(('audio/', 'textures/', 'video/')) or low in AM_FILES or low == 'resolutions.dat':
        return path
    if low.startswith('bin/') and low[4:] in BIN_FILES:
        return path
    return None


def read_header(source):
    with open(os.path.join(source, 'data1.hdr'), 'rb') as f:
        h = f.read()

    def get(fmt, offset):
        return struct.unpack_from('<' + fmt, h, offset)

    def text(offset):
        return h[offset:h.index(b'\0', offset)].decode('cp1252')

    signature, version, _, desc, _ = get('5I', 0)
    if signature != 0x28635349 or (version >> 12) & 15 != 6:
        sys.exit('data1.hdr is not an InstallShield 6 header')
    table = desc + get('I', desc + 0xC)[0]
    dir_count, = get('I', desc + 0x1C)
    file_count, file_table = get('II', desc + 0x28)
    dirs = [text(table + get('I', table + 4 * i)[0]) for i in range(dir_count)]
    groups = []
    for i in range(71):
        node, = get('I', desc + 0x3E + 4 * i)
        while node:
            _, group, node = get('III', desc + node)
            name, = get('I', desc + group)
            first, last = get('II', desc + group + 0x16)
            groups.append((first, last, text(desc + name)))
    files = []
    for i in range(file_count):
        p = table + file_table + i * 0x57
        flags, size, packed, offset = get('HQQQ', p)
        name, folder = get('IH', p + 58)
        link, _, link_flags, volume = get('IIBH', p + 76)
        parts = [x for x in re.split(r'[\\/]', dirs[folder] if folder < dir_count else '') if x not in ('', '.', '..')]
        parts.append(text(table + name) if name else '')
        group = next((n for first, last, n in groups if first <= i <= last), 'unknown')
        if group != 'File Group':  # Not the game's: the installer's own files
            parts.insert(0, group)
            parts.insert(0, '_installer')
        files.append(dict(index=i, flags=flags, size=size, packed=packed, offset=offset, md5=h[p + 26:p + 42], link=link, link_flags=link_flags,
                          volume=volume, path='/'.join(re.sub(r'[<>:"|?*\\/]', '_', x) for x in parts)))
    return files


class Reader:
    """Reads a file's stored bytes, which can continue in the next cabinet"""

    def __init__(self, source, file):
        self.source, self.file, self.cab = source, file, None
        self.open(file['volume'])

    def open(self, volume):
        self.close()
        f, packed = self.file, self.file['flags'] & COMPRESSED
        self.cab = open(os.path.join(self.source, 'data%d.cab' % volume), 'rb')
        self.volume, offset, self.left = volume, f['offset'], f['packed'] if packed else f['size']
        if f['flags'] & SPLIT:
            self.cab.seek(28)
            first, last, fo, fs, fp, lo, ls, lp = struct.unpack('<2I6Q', self.cab.read(56))
            if f['index'] == last and lo != 0x7FFFFFFF:
                offset, self.left = lo, lp if packed else ls
            elif f['index'] == first:
                offset, self.left = fo, fp if packed else fs
            else:
                self.left = 0
        self.cab.seek(offset)

    def read(self, count):
        out = b''
        while len(out) < count:
            if not self.left:
                if not self.file['flags'] & SPLIT:
                    raise EOFError
                self.open(self.volume + 1)
                continue
            data = self.cab.read(min(count - len(out), self.left))
            if not data:
                raise EOFError
            self.left -= len(data)
            out += data
        return out

    def close(self):
        if self.cab:
            self.cab.close()


def extract(source, file, target):
    os.makedirs(os.path.dirname(target), exist_ok=True)
    reader, md5, done, part = Reader(source, file), hashlib.md5(), 0, target + '.part'
    try:
        with open(part, 'wb') as out:
            while done < file['size']:
                if file['flags'] & COMPRESSED:
                    size, = struct.unpack('<H', reader.read(2))
                    data = zlib.decompressobj(-15).decompress(reader.read(size))
                else:
                    data = reader.read(min(file['size'] - done, 1 << 20))
                out.write(data)
                md5.update(data)
                done += len(data)
    finally:
        reader.close()
    if done != file['size'] or md5.digest() != file['md5']:
        os.remove(part)
        raise ValueError('checksum mismatch')
    os.replace(part, target)


def job(args):
    source, file, target, name = args
    try:
        extract(source, file, target)
        return name, None
    except (OSError, EOFError, ValueError, zlib.error, struct.error) as e:
        return name, repr(e)


def main():
    args = sys.argv[1:]
    menu = '--menu' in args
    if menu:
        args.remove('--menu')
    if len(args) != 2:
        sys.exit(__doc__)
    source, output = args
    if not os.path.isfile(os.path.join(source, 'data1.hdr')):
        sys.exit('data1.hdr not found in ' + source)
    files = read_header(source)
    jobs, seen, kept = [], set(), 0
    for f in files:
        name = f['path']
        if f['flags'] & INVALID or not name.split('/')[-1]:
            continue
        while f['link_flags'] & 1:  # Same contents as another file
            f = files[f['link']]
        if not f['offset']:  # Not in the cabinets, it's a loose file on the CD (Setup.exe, setup.inx...)
            continue
        if menu:
            name = menu_path(name)
        if not name or name.lower() in seen:
            continue
        seen.add(name.lower())
        target = os.path.join(output, *name.split('/'))
        if os.path.exists(target):
            kept += 1
            continue
        jobs.append((source, f, target, name))
    done = failed = 0
    with ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        for i, (name, error) in enumerate(pool.map(job, jobs, chunksize=8), 1):
            if error:
                failed += 1
                print('FAILED', name, error)
            else:
                done += 1
            if i % 500 == 0:
                print('%d of %d' % (i, len(jobs)))
    print('%d files extracted, %d already there, %d failed' % (done, kept, failed))
    sys.exit(1 if failed or not done + kept else 0)


if __name__ == '__main__':
    main()
