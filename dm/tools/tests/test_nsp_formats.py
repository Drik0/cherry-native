"""Construct cartridge, compressed, sparse and patch archives; compare the phone importer's standalone NUPs."""
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import unittest

from dm.tools.tests import test_nsp as fx
from encrypted_nsp_fixture import Fixture, aes, xts_header


def entries(archive):
    count, strings = struct.unpack_from('<II', archive, 4)
    pool = 16 + 24 * count
    data = pool + strings
    result = []
    for i in range(count):
        off, size, name = struct.unpack_from('<QQI', archive, 16 + 24 * i)
        result.append((archive[pool + name:archive.index(0, pool + name)].decode(), archive[data + off:data + off + size]))
    return result


def hfs(items):
    names = bytearray()
    rows = bytearray()
    data = bytearray()
    for name, payload in items:
        hashed = min(len(payload), 512)
        rows += struct.pack('<QQIIQ', len(data), len(payload), len(names), hashed, 0)
        rows += hashlib.sha256(payload[:hashed]).digest()
        names += name.encode() + b'\0'
        data += payload
    names += bytes(-(16 + len(rows) + len(names)) % 512)
    return struct.pack('<4sIII', b'HFS0', len(items), len(names), 0) + rows + names + data


def xci(items):
    header = bytearray(0x1000)
    header[0x100:0x104] = b'HEAD'
    struct.pack_into('<QQ', header, 0x130, len(header), 512)
    return header + hfs([('normal', b'not game data'), ('secure', hfs(items))])


def table(rows, end):
    data = bytearray(0x8000)
    struct.pack_into('<IIQ', data, 0, 0, 1, end)
    struct.pack_into('<IIQ', data, 0x4000, 0, len(rows), end)
    data[0x4010:0x4010 + sum(map(len, rows))] = b''.join(rows)
    return data


def descriptor(header, at, position, count):
    struct.pack_into('<QQ4sIII', header, at, position, 0x8000, b'BKTR', 1, count, 0)


def rom_header(size):
    head, _ = fx.section(0, bytes(size))
    return bytearray(head)


def lz4_section(payload, bad=False):
    # Copy the prefix literally and encode a long overlapping match of 'A's.
    first = payload.index(b'A' * 32) + 1
    end = first
    while end < len(payload) and payload[end] == ord('A'):
        end += 1
    def length(n):
        return bytes([255]) * (n // 255) + bytes([n % 255])
    tail = payload[end:]
    encoded = (b'\xff' + length(first - 15) + payload[:first] + (b'\0\0' if bad else b'\1\0')
               + length(end - first - 4 - 15) + bytes([min(len(tail), 15) << 4])
               + (length(len(tail) - 15) if len(tail) >= 15 else b'') + tail)
    physical = fx.align(len(encoded), 16)
    row = struct.pack('<QQB3xI', 0, 0, 3, len(encoded))
    layer = encoded.ljust(physical, b'\0') + table([row], len(payload))
    head = rom_header(len(layer))
    descriptor(head, 0x178, physical, 1)
    return bytes(head), bytes(512) + layer + bytes(-len(layer) % 512)


def archive(program, patch=False, version=0):
    digest = hashlib.sha256(program).digest()
    tid = fx.TID + (0x800 if patch else 0)
    ext = struct.pack('<QII', fx.TID if patch else fx.TID + 0x800, 0, 0)
    meta = fx.cnmt(tid, version, 0x81 if patch else 0x80, [(digest, program, 1)], ext)
    meta = fx.nca([fx.section(1, fx.pfs0([('program.cnmt', meta)]))], tid, 1)
    return [(digest[:16].hex() + '.nca', program), (hashlib.sha256(meta).hexdigest()[:32] + '.cnmt.nca', meta)]


def exefs(main):
    return fx.section(1, fx.pfs0([('main', main), ('main.npdm', fx.npdm(fx.TID))]))


def sparse_program(ex, tree, bad=False):
    header, data = fx.section(0, tree)
    gap = data.index(b'Z' * 64) + 64
    # The hole replaces actual zero bytes in the logical image. Move the second run before the first physically.
    gap_end = gap + 2048
    assert data[gap:gap_end] == bytes(2048)
    second = data[gap_end:]
    physical = second + data[:gap]
    start = 0xc00 + len(ex[1])
    rows = [struct.pack('<QQI', 0, len(second), 0), struct.pack('<QQI', gap, 0, 1),
            struct.pack('<QQI', gap_end, len(physical) if bad else 0, 0)]
    physical_offset = start + 512
    head = bytearray(header)
    head[4] = 3
    prefix = b'SPARSE00'
    head[0x140:0x148] = prefix[::-1]
    descriptor(head, 0x148, len(physical), len(rows))
    struct.pack_into('<QH', head, 0x168, physical_offset, 2)
    key = Fixture.section
    encrypted = aes('ctr', key, data, prefix + (start // 16).to_bytes(8, 'big'))
    encrypted_table = aes('ctr', key, table(rows, len(data)), prefix[:4] + b'\0\2\0\0'
                          + ((physical_offset + len(physical)) // 16).to_bytes(8, 'big'))
    body = bytes(512) + encrypted[gap_end:] + encrypted[:gap] + encrypted_table
    program = bytearray(fx.nca([ex, (head, body.ljust(fx.align(len(body), 512), b'\0'))], fx.TID, 0))
    struct.pack_into('<I', program, 0x254, (start + len(data)) // 512)
    program[0x300:0x340] = aes('ecb', Fixture.area, bytes(32) + key + bytes(16))
    return bytes(program)


def patch_program(ex, base_section, updated, bad=False):
    head, logical = fx.section(0, updated)
    marker = logical.index(b'unchanged from base')
    base_marker = base_section.index(b'unchanged from base')
    reused = 8192
    assert logical[marker:marker + reused] == base_section[base_marker:base_marker + reused]
    stored = logical[:marker] + logical[marker + reused:]
    stored = stored.ljust(fx.align(len(stored), 16), b'\0')
    rows = [struct.pack('<QQI', 0, 0, 1), struct.pack('<QQI', marker, len(base_section) if bad else base_marker, 0),
            struct.pack('<QQI', marker + reused, marker, 1)]
    sub = [struct.pack('<QII', 0, 0, 9), struct.pack('<QII', 48, 0, 14)]
    head = bytearray(head)
    head[4] = 4
    iv = b'PATCHCTR'
    head[0x140:0x148] = iv[::-1]
    descriptor(head, 0x100, len(stored), len(rows))
    descriptor(head, 0x120, len(stored) + 0x8000, len(sub))
    start = 0xc00 + (len(ex[1]) if ex else 0)
    def encrypt(data, prefix, offset):
        return aes('ctr', Fixture.section, data, prefix + ((start + offset) // 16).to_bytes(8, 'big'))
    body = encrypt(stored[:48], iv[:4] + struct.pack('>I', 9), 0)
    body += encrypt(stored[48:], iv[:4] + struct.pack('>I', 14), 48)
    body += encrypt(table(rows, len(logical)) + table(sub, len(stored)), iv, len(stored))
    sections = ([ex] if ex else []) + [(head, body.ljust(fx.align(len(body), 512), b'\0'))]
    program = bytearray(fx.nca(sections, fx.TID + 0x800, 0))
    program[0x300:0x340] = aes('ecb', Fixture.area, bytes(32) + Fixture.section + bytes(16))
    program[:0xc00] = xts_header(program[:0xc00], Fixture.header)
    return bytes(program)


def ncz(original, blocks):
    # The first 16 KiB is verbatim, the encoded body is the section plaintext.
    start = 0x4000
    iv = bytes.fromhex('0102030405060708')
    body = aes('ctr', Fixture.section, original[start:], iv + (start // 16).to_bytes(8, 'big'))
    header = (original[:start] + struct.pack('<8sQ', b'NCZSECTN', 1)
              + struct.pack('<4Q', start, len(body), 3, 0) + Fixture.section + iv + bytes(8))
    def zstd(chunk):
        return subprocess.run(['zstd', '-q', '-c'], input=chunk, capture_output=True, check=True).stdout
    if not blocks:
        return header + zstd(body)
    pieces = []
    for i in range(0, len(body), 0x4000):
        chunk = body[i:i + 0x4000]
        packed = zstd(chunk)
        pieces.append(packed if len(packed) < len(chunk) and i != 0 else chunk)
    return (header + struct.pack('<8s4BIQ', b'NCZBLOCK', 2, 1, 0, 14, len(pieces), len(body))
            + b''.join(struct.pack('<I', len(p)) for p in pieces) + b''.join(pieces))


def converted_card():
    fixture = Fixture()
    downloads = {}

    def encode(plain):
        header = bytearray(plain)
        header[0x204] = 1
        original = fixture.encrypt(header)
        downloads[original] = fixture.encrypt(plain)
        return original

    game = {'blob': b'0123456789abcdef' * 19000}
    original = fx.build('game', fx.TID, 0, game, encode=encode)
    return original, [(name, downloads[blob]) for name, blob in entries(original)]


@unittest.skipUnless(shutil.which('javac') and shutil.which('openssl'), 'JDK and OpenSSL required')
class Formats(fx.Base):
    @classmethod
    def setUpClass(cls):
        cls.temp = fx.tempfile.TemporaryDirectory()
        root = Path(cls.temp.name)
        compiler = fx.Launcher()
        compiler.dir = root
        compiler.compile_launcher()
        cls.java = ['java', '-Xmx256m', '-Djava.library.path=' + str(root), '-cp', str(root / 'classes'),
                    'dev.nxnative.android.NspJvmTest']
        if shutil.which('zstd'):
            java_home = Path(subprocess.check_output(['/usr/libexec/java_home'], text=True).strip()) if sys.platform == 'darwin' else Path(shutil.which('javac')).resolve().parents[1]
            platform = 'darwin' if sys.platform == 'darwin' else 'linux'
            lib = root / ('libnximport_zstd.dylib' if platform == 'darwin' else 'libnximport_zstd.so')
            subprocess.run(['cc', '-O2', '-fPIC', '-shared', '-I' + str(java_home / 'include'), '-I' + str(java_home / 'include' / platform),
                            '-I' + str(fx.REPO / 'dm/third_party/zstd-zbic/lib'), str(fx.REPO / 'android/app/src/main/cpp/nsp_zstd.c'),
                            str(fx.REPO / 'dm/third_party/zstd/zstddeclib.c'), '-o', str(lib)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def convert(self, source, error=None, base=None, title=None):
        keys = self.write('prod.keys', Fixture().keys().encode())
        output = self.dir / 'output.nup'
        output.unlink(missing_ok=True)
        proc = subprocess.run(self.java + ['import', str(source), str(keys), str(title or '-'), str(base or '-'), str(output)],
                              capture_output=True, text=True)
        if error:
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn(error, proc.stderr)
            self.assertFalse(output.exists())
        else:
            self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertFalse(list(self.dir.glob('*.part')))
        return output

    def test_cartridge(self):
        original = fx.build('game', fx.TID, 0, fx.GAME0, encode=Fixture().encrypt)
        expected = self.convert(self.write('source.nsp', original)).read_bytes()
        cartridge = xci(entries(original))
        self.assertEqual(self.convert(self.write('game.xci', cartridge)).read_bytes(), expected)
        # A member of secure extends into bytes after that partition but still inside the outer file.
        cut = bytearray(cartridge + bytes(4096))
        length, = struct.unpack_from('<Q', cut, 0x1000 + 16 + 64 + 8)
        struct.pack_into('<Q', cut, 0x1000 + 16 + 64 + 8, length - 512)
        self.convert(self.write('cut.xci', cut), 'outside')

    def test_converted_card(self):
        original, converted = converted_card()
        expected = self.convert(self.write('original.nsp', original)).read_bytes()
        output = self.convert(self.write('converted.nsp', fx.pfs0(converted)))
        self.assertEqual(output.read_bytes(), expected)
        for i, (name, payload) in enumerate(converted):
            with self.subTest(entry=name):
                damaged = converted.copy()
                damaged[i] = (name, payload[:-1] + bytes([payload[-1] ^ 1]))
                self.convert(self.write('damaged.nsp', fx.pfs0(damaged)), 'SHA-256')

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_converted_card_ncz(self):
        original, converted = converted_card()
        expected = self.convert(self.write('original.nsp', original)).read_bytes()
        name, program = converted[0]
        for corrupt in (False, True):
            payload = program[:-1] + bytes([program[-1] ^ int(corrupt)])
            compressed = [(name[:-1] + 'z', ncz(payload, True))] + converted[1:]
            source = self.write('converted.nsz', fx.pfs0(compressed))
            if corrupt:
                self.convert(source, 'reconstructed NCA content ID mismatch')
            else:
                self.assertEqual(self.convert(source).read_bytes(), expected)

    def test_root_header_length(self):
        cartridge = xci(entries(fx.build('game', fx.TID, 0, fx.GAME0)))
        for size in (0, 16 + 2 * 64 - 1, 511):
            with self.subTest(size=size):
                struct.pack_into('<Q', cartridge, 0x138, size)
                self.convert(self.write('short-header.xci', cartridge), 'XCI root')

    def test_update_npdm_checked_with_valid_base(self):
        rom = fx.section(0, fx.romfs(fx.GAME0))
        base = archive(fx.nca([exefs(b'base'), rom], fx.TID, 0))
        for metadata, error in ((b'META', 'not an NPDM'), (b'META' + bytes(124), 'no ACI0'),
                                (fx.npdm(fx.TID).ljust((4 << 20) + 1, b'\0'), 'maximum metadata size')):
            with self.subTest(error=error):
                ex = fx.section(1, fx.pfs0([('main', b'update'), ('main.npdm', metadata)]))
                patch = archive(fx.nca([ex, rom], fx.TID + 0x800, 0), True, 65536)
                self.convert(self.write('combined.nsp', fx.pfs0(base + patch)), error)

    def test_lz4(self):
        tree = fx.romfs({'a': b'A' * 3200 + b'END!!'})
        ex = exefs(b'NSO0')
        expected = self.convert(self.write('plain.nsp', fx.pfs0(archive(fx.nca([ex, fx.section(0, tree)], fx.TID, 0))))).read_bytes()
        for bad in (False, True):
            image = fx.nca([ex, lz4_section(tree, bad)], fx.TID, 0)
            output = self.convert(self.write('compressed.nsp', fx.pfs0(archive(image))), 'LZ4' if bad else None)
            if not bad:
                self.assertEqual(output.read_bytes(), expected)

    def test_sparse(self):
        tree = fx.romfs({'run': b'Z' * 64 + bytes(2048) + b'hello' * 1000})
        for bad in (False, True):
            program = sparse_program(exefs(b'NSO0'), tree, bad)
            output = self.convert(self.write('sparse.nsp', fx.pfs0(archive(program))), 'Sparse extent' if bad else None)
            if not bad:
                package = fx.nup.open_nup(output)
                self.assertEqual(package.read(package.node('base/romfs/run')), b'Z' * 64 + bytes(2048) + b'hello' * 1000)

    def test_update(self):
        common = b'unchanged from base'.ljust(8192, b'!')
        before = fx.section(0, fx.romfs({'kept': common, 'old': b'old'}))
        after = fx.romfs({'extra': b'new', 'kept': common, 'last': b'changed'})
        base = archive(fx.nca([exefs(b'old main'), before], fx.TID, 0))
        basefile = self.write('base.nsp', fx.pfs0(base))
        for bad in (False, True):
            patch = archive(patch_program(exefs(b'updated main'), before[1], after, bad), True, 65536)
            updatefile = self.write('update.nsp', fx.pfs0(patch))
            if bad:
                self.convert(updatefile, 'BKTR extent', base=basefile)
                continue
            self.convert(updatefile, 'original base dump')
            for source, original in [(updatefile, basefile), (self.write('both.nsp', fx.pfs0(patch + base)), None)]:
                package = fx.nup.open_nup(self.convert(source, base=original))
                for path, contents in [('exefs/main', b'updated main'), ('romfs/extra', b'new'), ('romfs/kept', common), ('romfs/last', b'changed')]:
                    self.assertEqual(package.read(package.node('update/65536/' + path)), contents)

    def test_update_inherits_exefs(self):
        common = b'unchanged from base'.ljust(8192, b'!')
        before = fx.section(0, fx.romfs({'kept': common, 'last': b'v0'}))
        after = fx.romfs({'kept': common, 'last': b'v1'})
        base = archive(fx.nca([exefs(b'base main'), before], fx.TID, 0))
        update = archive(patch_program(None, before[1], after), True, 65536)
        source = self.write('update.nsp', fx.pfs0(update))
        original = self.write('base.nsp', fx.pfs0(base))
        keys = self.write('prod.keys', Fixture().keys().encode())
        file = self.dir / 'updated.nup'
        subprocess.run(self.java + ['installed-update', str(original), str(source), str(keys),
                                    str(self.dir / 'installed.nup'), str(file)], check=True)
        game = fx.nup.open_nup(file)
        self.assertEqual(game.read(game.node('update/65536/exefs/main')), b'base main')
        self.assertEqual(game.read(game.node('update/65536/romfs/last')), b'v1')

    @unittest.skipUnless(shutil.which('zstd'), 'zstd fixture encoder required')
    def test_ncz(self):
        game = {'blob': b'0123456789abcdef' * 19000}
        original = fx.build('game', fx.TID, 0, game, encode=Fixture().encrypt)
        expected = self.convert(self.write('game.nsp', original)).read_bytes()
        items = entries(original)
        for blocks in (False, True):
            compressed = ncz(items[0][1], blocks)
            def wrap(payload):
                return [(items[0][0][:-1] + 'z', payload)] + items[1:]
            self.assertEqual(self.convert(self.write('game.nsz', fx.pfs0(wrap(compressed)))).read_bytes(), expected)
            self.assertEqual(self.convert(self.write('game.xcz', xci(wrap(compressed)))).read_bytes(), expected)
            self.convert(self.write('cut.nsz', fx.pfs0(wrap(compressed[:-1]))), 'NCZ')
            if blocks:
                # Damage a raw block. The framing and lengths remain valid.
                corrupt = bytearray(compressed)
                count, = struct.unpack_from('<I', corrupt, 0x4050 + 12)
                corrupt[0x4050 + 24 + 4 * count] ^= 1
                self.convert(self.write('corrupt.nsz', fx.pfs0(wrap(corrupt))), 'content ID mismatch')
            wrong = bytearray(compressed)
            struct.pack_into('<Q', wrong, 0x4018, 2**64-1)
            self.convert(self.write('bad.nsz', fx.pfs0(wrap(wrong))), 'extent')

    def test_title_keys(self):
        blob = fx.build('dlc', fx.DLC, 0, fx.DLCT, encode=Fixture().encrypt)
        source = self.write('dlc.nsp', blob)
        self.convert(source, 'No matching ticket')
        wrapped = aes('ecb', Fixture.titlekek, Fixture.section).hex()
        for value in ('invalid', wrapped):
            keys = self.write('title.keys', (Fixture.rights(fx.DLC).hex() + ' = ' + value).encode())
            output = self.convert(source, 'Invalid length' if value == 'invalid' else None, title=keys)
            if value == wrapped:
                package = fx.nup.open_nup(output)
                self.assertEqual(package.read(package.node(f'addon/{fx.DLC:016x}/romfs/dlc.bin')), fx.DLCT['dlc.bin'])

        valid = keys.read_bytes() + b'\n  ; comment\r\n\t# another\n \t\n'
        self.convert(source, title=self.write('title.keys', valid))
        self.convert(source, 'Invalid title.keys entry', title=self.write('title.keys', valid + b'missing delimiter # comment'))


if __name__ == '__main__':
    unittest.main()
