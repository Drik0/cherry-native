"""Unlisted AArch64 dumps use the same survey, pack and split publication from folders and NUP descriptors."""
import hashlib
from importlib.util import find_spec
import os
import signal
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO / d) for d in ('scripts', 'dm/tools', 'dm/games', 'dm/gfx/tools')]
import android_profile
import dmsh_chain
import game
import pack_android
import pack_dump
import split_android
from dm.tools.tests.test_nup import EDITION, SWITCH, VER, npdm, two_bases, write_nup

TITLE = 0x0400ACED00001000


def module(name, imports=(), exports=()):
    """An uncompressed NSO with a MOD0, an ELF dynamic table and the declared symbol names."""
    text, ro, data = bytearray(0x1000), bytearray(0x1000), bytes(0x1000)
    struct.pack_into('<II', text, 0, 0x14000010, 0x20)
    struct.pack_into('<4sI', text, 0x20, b'MOD0', 0x1000 - 0x20)
    struct.pack_into('<I', text, 0x40, 0xd65f03c0)  # ret
    for i, (tag, offset) in enumerate(((4, 0x1100), (5, 0x1400), (6, 0x1200), (0, 0))):
        struct.pack_into('<QQ', ro, 16*i, tag, offset)
    syms = [(s, 0) for s in imports] + [(s, 1) for s in exports]
    struct.pack_into('<II', ro, 0x100, 1, len(syms) + 1)
    strings = bytearray(b'\0')
    for i, (s, defined) in enumerate(syms, 1):
        struct.pack_into('<IBBHQQ', ro, 0x200 + i * 24, len(strings), 0x12, 0, defined, 0x40 if defined else 0, 4)
        strings.extend(s.encode() + b'\0')
    ro[0x400:0x400 + len(strings)] = strings
    h = bytearray(0x100); h[:4] = b'NSO0'
    h[0x40:0x60] = hashlib.sha256(name.encode() + ro).digest()
    for i in range(3):
        struct.pack_into('<III', h, 0x10 + 16*i, 0x100 + i * 0x1000, i * 0x1000, 0x1000)
        struct.pack_into('<I', h, 0x60 + 4*i, 0x1000)
    return h + text + ro + data


class Discovery(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.dump = self.root / 'dump'; self.base = self.dump / 'base'
        self.exe = self.base / 'exefs'; self.exe.mkdir(parents=True)
        self.rom = self.base / 'romfs'; self.rom.mkdir(); (self.rom / 'scene').write_bytes(b'data')
        meta = bytearray(npdm(TITLE)); meta[0xc] = 7; struct.pack_into('<I', meta, 0x14, 0x4000000)
        (self.exe / 'main.npdm').write_bytes(meta)
        for name, imports, exports in [('main', ('nvnBootstrapLoader', 'scene_start'), ()), ('subsdk1', ('scene_io',), ('scene_start',)),
                                      ('subsdk4', (), ('scene_io',)), ('subsdk7', (), ('unused',)), ('rtld', (), ()), ('sdk', (), ())]:
            (self.exe / name).write_bytes(module(name, imports, exports))
        (self.base / 'control').mkdir()
        control = bytearray(0x4000); control[:8] = b'Test App'; control[0x3060:0x3065] = b'1.2.3'
        (self.base / 'control/control.nacp').write_bytes(control)
        self.profiles = self.root / 'profiles'
        self.enterContext(mock.patch.dict(os.environ, {'DM_GAME': f'{TITLE:016X}', 'DM_GAMES_DIR': str(self.profiles), 'DM_PACKER_COMMIT': 'test'}))

    def discover(self, root=None):
        return android_profile.discover(root or self.profiles, TITLE, 0, self.exe, self.rom, [self.base], {}, can_create=True)

    def test_metadata_and_dependencies(self):
        g = self.discover()
        self.assertEqual(g.get('name'), 'Test App')
        self.assertEqual(g.get('graphics'), 'nvn')
        self.assertEqual(g.get('modules'), 'main subsdk1 subsdk4 sdk')
        self.assertEqual(g.int('app_pool'), 9 << 30)
        self.assertEqual(g.int('sys_resource'), 0x4000000)
        self.assertEqual(g.int('mem_alias'), 64 << 30)
        self.assertEqual(g.builds()['v0']['display'], '1.2.3')
        self.assertEqual(len(g.values('source_build')), 6)
        (self.exe / 'subsdk7').write_bytes(module('changed unused subsdk'))
        with self.assertRaisesRegex(ValueError, 'different dump metadata'): self.discover()
        self.assertNotEqual(g.get('survey_key'), self.discover(self.root / 'other-build').get('survey_key'))

    def test_switch_program(self):
        app = 0x0100ACED00001000
        meta = bytearray(npdm(app))
        path = self.exe / 'main.npdm'
        path.write_bytes(meta)
        with self.assertRaisesRegex(ValueError, '32-bit'):
            android_profile.discover(self.profiles, app, 0, self.exe, self.rom, [self.base], {}, can_create=True)
        meta[0xc] = 1
        path.write_bytes(meta)
        g = android_profile.discover(self.profiles, app, 0, self.exe, self.rom, [self.base], {}, can_create=True)
        self.assertEqual((g.title_id, g.int('app_pool'), g.get('graphics')), (app, 0xCD500000, 'nvn'))
        with self.assertRaisesRegex(ValueError, 'automatic preparation'):
            android_profile.discover(self.profiles, 0x0200ACED00001000, 0, self.exe, self.rom, [self.base], {}, can_create=True)

    def test_retry_and_updated_survey_tools(self):
        g = self.discover()
        g.table('split.tsv').write_text('completed split')
        self.assertEqual(self.discover().get('survey_revision'), g.get('survey_revision'))
        self.assertEqual(g.table('split.tsv').read_text(), 'completed split')
        with mock.patch.object(android_profile, 'generator_revision', return_value='updated'):
            with self.assertRaisesRegex(ValueError, 'survey tools changed'):
                android_profile.discover(self.profiles, TITLE, 0, self.exe, self.rom, [self.base], {}, can_create=False)
            self.assertEqual(self.discover().get('survey_revision'), 'updated')
        self.assertFalse(g.table('split.tsv').exists())

    def test_independent_title_and_renderer(self):
        first = self.discover()
        other_id = TITLE + 0x200000
        p = self.exe / 'main.npdm'; b = bytearray(p.read_bytes())
        struct.pack_into('<Q', b, 0x90, other_id); p.write_bytes(b)
        (self.exe / 'main').write_bytes(module('other', ('vkCreateDevice',)))
        other = android_profile.discover(self.profiles, other_id, 32, self.exe, self.rom, [self.base], {}, can_create=True)
        self.assertEqual(other.get('modules'), 'main sdk')
        self.assertEqual(other.get('graphics'), 'vulkan')
        self.assertNotEqual(first.get('survey_key'), other.get('survey_key'))
        self.assertEqual(game.Game(first.dir).get('graphics'), 'nvn')
        args = [self.rom, self.exe / 'main', self.root / 'pkg', *[self.root / n for n in split_android.TABLES]]
        log = self.root / 'unsupported.log'
        rc = pack_android.run_in_process(REPO / 'scripts/split_android.py', args, {'DM_GAME': other.id}, log)
        self.assertNotEqual(rc, 0)
        self.assertIn('uses guest vulkan', log.read_text())
        self.assertFalse(other.table('split.tsv').exists())

    def test_invalid_modules_and_architecture(self):
        p = self.exe / 'main.npdm'; b = bytearray(p.read_bytes()); b[0xc] = 0; p.write_bytes(b)
        with self.assertRaisesRegex(ValueError, '32-bit'): self.discover()
        b[0xc] = 1; p.write_bytes(b)
        (self.exe / 'unexpected').write_bytes(module('unexpected'))
        with self.assertRaisesRegex(ValueError, 'unsupported ExeFS module'): self.discover()
        self.assertFalse(self.profiles.exists())

    def test_fd_paired_program(self):
        if not find_spec('capstone') or not find_spec('lz4'):
            self.skipTest('android-pack dependency group required')
        nup = two_bases(self.root / 'pair', reverse=True, record=SWITCH, make_module=lambda tag: module(tag.decode(), ('nvnBootstrapLoader',)))
        stand = self.root / 'picked' / 'game.nup'; stand.parent.mkdir()
        out, log = self.root / 'pack', self.root / 'pack.log'
        with nup.open('rb') as backing, mock.patch.dict(os.environ, {'DM_NUP_FD': f'{backing.fileno()}:{stand}'}):
            for mode in ('--code-only', '--keep-code'):
                args = [stand, '--out', out, mode, '--in-process', '--no-shaders', '--program', '1', '--version', '0']
                rc = pack_android.run_in_process(REPO / 'scripts/pack_android.py', args, {'DM_GAME': f'{EDITION:016X}'}, log)
                self.assertEqual(rc, 0, log.read_text()[-1500:])
        rows = (out / 'pack.tsv').read_text().splitlines()
        for row in (f'application\t{SWITCH:016X}', 'program\t1', f'title_id\t{EDITION:016X}',
                    f'romfs_program\t0\tgame.nup:update/{VER}/romfs', 'romfs_program\t1\tgame.nup:program/1/romfs',
                    f'aoc\t1\tgame.nup:addon/{SWITCH + 0x1001:016x}/romfs'):
            self.assertIn(row, rows)

    def test_folder_and_fd_two_phase_pack(self):
        try: import capstone, lz4.block
        except ImportError: self.skipTest('android-pack dependency group required')
        nup = write_nup(self.dump, self.root / 'source.nup', '--raw')
        stand = self.root / 'picked' / 'game.nup'; stand.parent.mkdir()
        with nup.open('rb') as backing, mock.patch.dict(os.environ, {'DM_NUP_FD': f'{backing.fileno()}:{stand}'}):
            results = []
            for label, dump in [('folder', self.dump), ('fd', stand)]:
                out = self.root / label; profiles = self.root / f'{label}-profiles'
                log = self.root / 'pack.log'
                def run(mode, dump=dump, out=out, profiles=profiles, log=log):   # this pass's paths, bound now (ruff B023)
                    args = [dump, '--out', out, mode, '--in-process', '--no-shaders']
                    return pack_android.run_in_process(REPO / 'scripts/pack_android.py', args, {'DM_GAMES_DIR': str(profiles)}, log)
                self.assertEqual(run('--code-only'), 0, log.read_text())
                if label == 'fd':
                    key = out / 'main.android.key'
                    current = key.read_bytes()
                    key.write_text('old target=android\n')
                    self.assertEqual(run('--keep-code'), 3, log.read_text())
                    self.assertIn('[RED] main: rewritten code differs', log.read_text())
                    self.assertEqual(run('--code-only'), 0, log.read_text())
                    self.assertEqual(key.read_bytes(), current)
                    g = game.Game(profiles / f'{TITLE:016X}')
                    android_profile.replace_value(g, 'survey_revision', 'obsolete')
                    g.table('split.tsv').write_text('completed split')
                    self.assertIn(current.decode().strip(), pack_android.rewrite_keys(self.exe / 'main', g, out))
                    self.assertEqual(run('--keep-code'), 4, log.read_text())
                    self.assertIn('survey tools changed', log.read_text())
                    self.assertEqual(run('--code-only'), 0, log.read_text())
                    self.assertFalse(g.table('split.tsv').exists())
                    # the launcher's code update after a survey-tools change: its pack step (with shaders) must ask for the split again (exit 4), not stop on the emptied map
                    cache = self.root / 'empty-cache'; cache.mkdir(exist_ok=True)
                    args = [dump, '--out', out, '--keep-code', '--in-process', '--shader-cache', cache]
                    self.assertEqual(pack_android.run_in_process(REPO / 'scripts/pack_android.py', args, {'DM_GAMES_DIR': str(profiles)}, log), 4, log.read_text())
                    self.assertIn('surveyed again since its shader split', log.read_text())
                self.assertEqual(run('--keep-code'), 0, log.read_text())
                profile = (out / 'game.tsv').read_bytes()
                self.assertIn(b'mem_used\t0x4000000', profile)
                self.assertIn(b'provisional\t1', profile)
                pack = (out / 'pack.tsv').read_text().splitlines()
                self.assertEqual(len([l for l in pack if l.startswith('source_build\t')]), 6)
                sources = (out / 'build_src.sha256').read_text()
                self.assertIn('sdk_patches.py', sources); self.assertNotIn('/games/', sources)
                results.append(([l for l in pack if l.startswith(('modules\t', 'source_build\t', 'build\t'))], (out / 'main.patched.bin').read_bytes()))
            self.assertEqual(*results)
            self.assertFalse(stand.exists())

    def test_curated_variant_overrides_inherited_shared_only(self):
        gdir = self.profiles / f'{TITLE:016X}'
        gdir.mkdir(parents=True)
        (gdir / 'game.tsv').write_text('variant\twide\tmain\tWide\n')
        src = self.exe / 'main'
        bid = src.read_bytes()[0x40:0x50].hex()
        (gdir / 'patches.py').write_text(
            f"CUTS = {{'{bid}': [(0x44, '00000000', '1f2003d5', 'base cut')]}}\n"
            f"VARIANT_CUTS = {{'wide': {{'{bid}': [(0x40, 'c0035fd6', '1f2003d5', 'wide cut')]}}}}\n")
        g = game.Game(gdir)
        self.addCleanup(signal.signal, signal.SIGTERM, signal.getsignal(signal.SIGTERM))
        with mock.patch.dict(os.environ, DM_SHARED_PATCHES_ONLY='1', DM_REWRITE_J='1'):
            for embedded in (False, True):
                out = self.root / str(embedded)
                out.mkdir()
                pack_android.rewrite(sys.executable, {'main': src}, out, 1, g, in_process=embedded)
                self.assertIn('base cut', (out / 'main.cuts.tsv').read_text())
                self.assertEqual((out / 'main.patched.bin').read_bytes()[0x40:0x48],
                                 bytes.fromhex('c0035fd6 1f2003d5'))
                pack_android.rewrite_variants(sys.executable, {'main': src}, out, g, in_process=embedded)
                self.assertIn('wide cut', (out / 'wide/main.cuts.tsv').read_text())
                self.assertEqual((out / 'wide/main.patched.bin').read_bytes()[0x40:0x48], bytes.fromhex('1f2003d5 1f2003d5'))
                self.assertEqual((out / 'wide/main.android.key').read_text().strip(), pack_android.rewrite_key(src, g) + ' variant=wide')

    def test_embedded_rewriter_second_pass(self):
        # The first interpreter returns its measured size. Only the second pass sees it.
        test_script = self.root / 'dm/tools/patch_nso.py'
        test_script.parent.mkdir(parents=True)
        test_script.write_text("import os, sys\nassert os.environ['DM_REWRITE_EMBEDDED'] == '1'\n"
                               "if 'DM_PATCH_FRONT' not in os.environ: sys.exit(-0x340000)\n"
                               "assert os.environ['DM_PATCH_FRONT'] == '0x340000'\n")
        with mock.patch.object(pack_android, 'REPO', self.root):
            self.assertEqual(pack_android.rewrite_module_in_process(self.exe / 'main', self.root, 'main', f'{TITLE:016X}', '1', (0, 1000)), 0)
        self.assertNotIn('DM_PATCH_FRONT', os.environ)

    def test_full_split(self):
        try: import lz4.block
        except ImportError: self.skipTest('android-pack dependency group required')
        g = self.discover()
        from dm.gfx.tests.test_bnsh_nvn2 import bnsh
        (self.rom / 'boot.bnsh').write_bytes(bnsh({0: (0, 4), 4: (0, 5)}))
        split = self.root / 'split'; split.mkdir()
        args = [self.rom, self.exe / 'main', split / 'pkg', *[split / n for n in split_android.TABLES]]
        log = self.root / 'split.log'
        result = pack_android.run_in_process(REPO / 'scripts/split_android.py', args, {'J': '1', 'DM_SPLIT_TARGETED': '1'}, log)
        self.assertEqual(result, 0, log.read_text())
        self.assertIn('count\t2\n', g.table('split.tsv').read_text())

    def test_shader_profile_publication(self):
        g = self.discover()
        split = self.root / 'split'; pkg = split / 'pkg'; pkg.mkdir(parents=True)
        key = 'cafeba5e00000001'; (pkg / 'cs_other.bin').write_bytes(b'record')
        tables = [split / n for n in split_android.TABLES]
        tables[0].write_text(f'package\tindex\tstage\tdm_ctl_sha16\tsource\ncs_other.bin\t0\tcompute\t{key}\t/source\n')
        tables[1].write_text(key + '\t{}\n'); tables[2].touch(); tables[3].touch()
        split_android.publish(g, pkg, tables)
        self.assertEqual(dict(r.split('\t') for r in g.table('split.tsv').read_text().splitlines()),
                         {'game': g.id, 'inputs': dmsh_chain.inputs(g), 'count': '1'})
        tables[2].write_text(f'{key}\tbad-key\n')
        with self.assertRaisesRegex(ValueError, 'invalid pair'): split_android.publish(g, pkg, tables)
        self.assertFalse(g.table('split.tsv').exists())
