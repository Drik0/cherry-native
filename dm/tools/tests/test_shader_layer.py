#!/usr/bin/env python3
"""dm/gfx/tools/shader_layer.py without a build: requests (control + code files the host dumps) become a package and a profile folder the build tool reads: the records hash to
their keys, a bad file is a problem (removed once it is old enough), the temporary profile is the game's own with a map of the requests and the game's pairs plus theirs, and the
game's manifest is left out; a run takes the requests in the order asked, programs whole, at most a batch of new ones; lib/v-<V>/built.tsv records each key's status and tools
version, one file per version; the last run's results (also of a run that was killed) are carried over to the new request tables' digest unless a vertex shader's pairs changed;
the quota, which counts only this version's folder and the requests, stops a build."""
import ast
import collections
import hashlib
import heapq
import json
import os
import struct
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/gfx/tools')); sys.path.insert(0, str(REPO / 'dm/games'))
GAME = '0400A3A01EE4C000'
with patch.dict(os.environ, DM_GAME=GAME):
    import shader_layer as L   # shader_split reads the profile on import


def nvn2(stage_byte, seed):
    ctl = bytearray(0xd8); ctl[:4] = bytes.fromhex('34127698'); ctl[4:8] = b'\xc9\0\0\0'; ctl[0x56] = stage_byte; ctl[0x60] = seed
    code = bytes([seed]) * 64
    struct.pack_into('<I', ctl, 0x44, len(code))
    return bytes(ctl), code


class Layer(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.TemporaryDirectory(); self.d = Path(self.t.name)
        self.game = L.G.load(GAME)
        self.req = self.d / 'req'; self.req.mkdir()

    def tearDown(self): self.t.cleanup()

    def put(self, stage_byte, seed, name=None):
        ctl, code = nvn2(stage_byte, seed)
        L.S.KEY_SKIP = (0, 0)
        key = L.S.skey(ctl, code)
        (self.req / f'{name or key}.ctl').write_bytes(ctl); (self.req / f'{name or key}.code').write_bytes(code)
        return key

    def test_requests_package_profile(self):
        a = self.put(5, 1); self.put(5, 2, name='0123456789abcdef')   # the second is not its bytes' hash
        reqs, bad, pairs = L.read_requests(self.req, self.game)
        self.assertEqual(list(reqs), [a]); self.assertEqual(len(bad), 1); self.assertIn('0123456789abcdef', bad[0])
        self.assertEqual(reqs[a][2], 'cs')
        (self.req / 'pairs.tsv').write_text(f'{a}\t{a}\nffffffffffffffff\t{a}\n')
        reqs, bad, pairs = L.read_requests(self.req, self.game)
        self.assertEqual(pairs, [(a, a)])   # a pair needs both keys among the requests
        pkg, profs = L.make_inputs(self.game, reqs, pairs, self.d / 'work')
        rec = (pkg / 'cs_req.bin').read_bytes()
        self.assertEqual(rec[:8], b'BTCDBTCD'); self.assertEqual(struct.unpack_from('<2I', rec, 0x28), (0xd8, 64))
        prof = profs / GAME
        rows = (prof / 'shader_map.tsv').read_text().splitlines()
        self.assertEqual(rows[1].split('\t'), ['cs_req.bin', '0', 'compute', a, 'requested at run time'])
        self.assertTrue((prof / 'game.tsv').is_file()); self.assertFalse((prof / 'vk_delta.tsv').exists()); self.assertFalse((prof / 'shader_seen.tsv').exists())
        self.assertIn(f'{a}\t{a}', (prof / 'shader_pairs.tsv').read_text())
        self.assertGreater(len((prof / 'shader_pairs.tsv').read_text().splitlines()), 17000)   # the game's own pairs stay

    def test_maxwell_requests(self):
        profile = self.d / '0100000000010000'
        profile.mkdir()
        (profile / 'game.tsv').write_text('shader_key_skip\t0x770+4\n')
        game = L.G.Game(profile)
        stages = []
        for size, magic, sph in ((0x848, 0x12345678, 0x61), (0x880, 0x12345678, 5 << 10),
                                 (0x850, 0x12345679, 0), (0x838, 0, 0)):
            ctl, code = bytearray(size), bytearray(0x120)
            struct.pack_into('<2I', ctl, 0, 0x98761234, 1)
            struct.pack_into('<I', ctl, 0x20, 0x88c if size == 0x880 else size)
            struct.pack_into('<2I', ctl, 0x700, 0x100, len(code))
            ctl[0x770:0x774] = b'abcd'
            ctl[0x56] = 7    # this byte has no NVN2 stage meaning here
            struct.pack_into('<I', code, 0, magic)
            if magic == 0x12345678: struct.pack_into('<I', code, 0x30, sph)
            else: struct.pack_into('<4I', ctl, 0x748, 8, 4, 2, 17)
            key = hashlib.sha256(ctl[:0x770] + bytes(4) + ctl[0x774:] + code).hexdigest()[:16]
            (self.req / f'{key}.ctl').write_bytes(ctl)
            (self.req / f'{key}.code').write_bytes(code)
            stages.append((key, bytes(ctl), bytes(code)))
        vs, ps, cs, bare = (s[0] for s in stages)
        (self.req / 'pairs.tsv').write_text(f'{vs}\t{ps}\n')
        source_facts = f'{cs}\t{{"img":{{"0":"2D"}},"shared":64}}\n'
        game.table('shader_facts.tsv').write_text(source_facts)
        requests, bad, pairs = L.read_requests(self.req, game)
        self.assertEqual(bad, [])
        self.assertEqual(pairs, [(vs, ps)])
        self.assertEqual([requests[k][2] for k, _, _ in stages], ['vs', 'ps', 'cs', 'cs'])
        pkg, profiles = L.make_inputs(game, requests, pairs, self.d / 'work')
        for key, ctl, code in stages:
            rec = L.S.package_record(ctl, code)
            self.assertIn(bytes(rec), (pkg / f'{requests[key][2]}_req.bin').read_bytes())
        facts = dict(l.split('\t') for l in (profiles / game.id / 'shader_facts.tsv').read_text().splitlines())
        self.assertEqual(json.loads(facts[bare]), {'local': [8, 4, 2], 'shared': 32})
        self.assertEqual(json.loads(facts[cs]), {'local': [8, 4, 2], 'shared': 64, 'img': {'0': '2D'}})
        self.assertEqual(game.table('shader_facts.tsv').read_text(), source_facts)

    def test_built_tsv(self):
        a = self.put(5, 1); b = self.put(5, 3)
        reqs, _, _ = L.read_requests(self.req, self.game)
        root = self.d / 'layer'; (root / 'lib' / 'v-x').mkdir(parents=True)
        (root / 'lib' / 'v-x' / '_vk_build.json').write_text('[{"key": "%s", "st": "ok", "err": ""}]' % a)
        L.write_built(root, reqs, 'x')
        own = root / 'lib' / 'v-x' / 'built.tsv'
        self.assertEqual(own.read_text(), ''.join(f'{k}\t{"ok" if k == a else "fail"}\tx\n' for k in sorted(reqs)))   # a request the build did not report is settled as a failure
        self.assertFalse((root / 'built.tsv').exists())   # each version has its own list
        # a later run of b alone keeps a's row; a row of a key no longer requested goes
        (root / 'lib' / 'v-x' / '_vk_build.json').write_text('[{"key": "%s", "st": "ok", "err": ""}]' % b)
        (root / 'req').mkdir(); (root / 'req' / f'{a}.ctl').write_bytes(b'x'); (root / 'req' / f'{b}.ctl').write_bytes(b'x')
        with open(own, 'a') as f: f.write('ffffffffffffffff\tok\tx\n')
        L.write_built(root, [b], 'x')
        self.assertEqual(L.read_built(root, 'x'), {a: ('ok', 'x'), b: ('ok', 'x')})
        # another version (the other app sharing the pack folder) has its own list: x's rows settle nothing for it, and its run leaves x's alone
        self.assertEqual(L.read_built(root, 'y'), {})
        (root / 'lib' / 'v-y').mkdir(); (root / 'lib' / 'v-y' / '_vk_build.json').write_text('[{"key": "%s", "st": "ok", "err": ""}]' % a)
        L.write_built(root, [a], 'y')
        self.assertEqual(L.read_built(root, 'y'), {a: ('ok', 'y')}); self.assertEqual(L.read_built(root, 'x'), {a: ('ok', 'x'), b: ('ok', 'x')})
        # the older shared list at the folder's top: only its rows of the version asked count, until that version has its own
        (root / 'built.tsv').write_text(f'{a}\tok\tz\n{b}\tok\tw\n')
        self.assertEqual(L.read_built(root, 'z'), {a: ('ok', 'z')}); self.assertEqual(L.read_built(root, 'x'), {a: ('ok', 'x'), b: ('ok', 'x')})

    def test_order_and_bad_pairs(self):
        a = self.put(5, 1); b = self.put(5, 2); c = self.put(5, 3)
        now = 1_000_000
        for k, t in ((a, 30), (b, 10), (c, 20)): os.utime(self.req / f'{k}.ctl', (now - t, now - t))
        (self.req / 'dead000000000000.ctl').write_bytes(b'cut'); (self.req / 'dead000000000000.code').write_bytes(b'x'); os.utime(self.req / 'dead000000000000.ctl', (now - 5, now - 5))
        (self.req / 'old0000000000000.ctl').write_bytes(b'cut'); os.utime(self.req / 'old0000000000000.ctl', (now - 600, now - 600))
        reqs, bad, _ = L.read_requests(self.req, self.game, now=now)
        self.assertEqual(list(reqs), [a, c, b])   # the order the game asked for them
        self.assertEqual(len(bad), 2)
        self.assertTrue((self.req / 'dead000000000000.ctl').exists())   # young: may be being written
        self.assertFalse((self.req / 'old0000000000000.ctl').exists())   # old: removed, the host asks again

    def test_pick(self):
        reqs = {k: None for k in ('k1', 'k2', 'k3', 'k4', 'k5', 'k6')}   # in the order asked
        pairs = [('k5', 'k2')]
        built = {'k1': ('ok', 'v1'), 'k3': ('fail', 'v1'), 'k4': ('fail', 'v0')}
        self.assertEqual(L.pick(reqs, pairs, built, 'v1', batch=1), ['k1', 'k6'])   # the built one, then the newest asked
        self.assertEqual(L.pick(reqs, pairs, built, 'v1', batch=3), ['k1', 'k6', 'k5', 'k2'])   # then the next newest with its program's other stage
        self.assertEqual(L.pick(reqs, pairs, built, 'v1'), ['k1', 'k6', 'k5', 'k2', 'k4'])   # k3 failed with this version: left out; k4 with an older one: tried again; the default batch is at least BATCH_MIN
        self.assertTrue(L.settled(('fail', 'v1'), 'v1')); self.assertFalse(L.settled(('fail', ''), 'v1')); self.assertTrue(L.settled(('ok', 'v0'), 'v1'))
        stages = {k: (b'', b'', st) for k, st in zip(('k1', 'k2', 'k3', 'k4', 'k5', 'k6'), ('vs', 'ps', 'ps', 'vs', 'vs', 'cs'))}
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=1), ['k1', 'k6'])   # a compute shader asked last still goes first
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=3), ['k1', 'k6', 'k5', 'k2'])   # then the newest asked, programs whole
        stages['k6'] = (b'', b'', 'ps'); stages['k1'] = (b'', b'', 'cs'); built.pop('k1')
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=1), ['k1'])   # a compute shader asked first still goes before newer draw shaders
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=3), ['k1', 'k6', 'k5', 'k2'])

    def test_prior_library_only_supplies_proven_entries(self):
        from dm.tools.tests.test_android_shader_delta import write_lib, spirv
        import vk_android_delta as delta
        current, old, inputs = '88438aab141a', '29046098b02d', '5dd843bed8d1'
        vs, ps, cs = ('%016x' % i for i in (1, 2, 3))
        run = {vs: (*nvn2(0, 1), 'vs'), ps: (*nvn2(4, 2), 'ps'), cs: (*nvn2(5, 3), 'cs')}
        path = self.d / ('v-' + old)
        pairs = {vs: [ps]}
        L.save_state(path, 'game', inputs, pairs)
        write_lib(path / 'dmsh_vk.lib', old, game=GAME, abi=delta.abi_digest(), codec=0,
                  shaders=[(k, [spirv(20, 1)], b'') for k in run])
        hashes = {k: k for k in run}
        manifest = path / delta.MANIFEST
        manifest.write_text(delta.format_manifest(old, GAME, inputs, hashes))
        def reuse(version=current, game_in='game', partners=pairs):
            return L.prior_layer(self.d, version, GAME, game_in, run, partners)[0]
        self.assertEqual(reuse(), {vs: vs, ps: ps})   # compute layout is outside the request key
        self.assertEqual(reuse(version='111111111111'), {})
        self.assertEqual(reuse(game_in='updated'), {})
        self.assertEqual(reuse(partners={}), {})
        manifest.write_text(delta.format_manifest(old, GAME, inputs, {vs: vs, ps: '-'}))
        self.assertEqual(reuse(), {})   # no vertex padded using a failed pixel entry
        manifest.write_bytes(b'cut')
        self.assertEqual(reuse(), {})

    def test_carry_results(self):
        res = self.d / 'res'; res.mkdir()
        def result(key, inputs):
            j = json.dumps({'vk': 't', 'inputs': inputs, 'key': key, 'modules': []}, separators=(',', ':')).encode()
            (res / f'{key}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
        def inputs(key):
            b = (res / f'{key}.r').read_bytes(); return json.loads(b[12:12 + struct.unpack_from('<I', b, 8)[0]])['inputs']
        for k in ('aaaaaaaaaaaaaaaa', 'bbbbbbbbbbbbbbbb', 'cccccccccccccccc', 'dddddddddddddddd'): result(k, '111111111111')
        result('eeeeeeeeeeeeeeee', '999999999999')   # of another run: left as it is
        state = {'game': 'g00000000000', 'layer': '111111111111', 'vs': {'bbbbbbbbbbbbbbbb': ['aaaaaaaaaaaaaaaa'], 'cccccccccccccccc': ['aaaaaaaaaaaaaaaa']}}
        partners = {'bbbbbbbbbbbbbbbb': ['aaaaaaaaaaaaaaaa'], 'cccccccccccccccc': ['aaaaaaaaaaaaaaaa', 'ffffffffffffffff'], 'dddddddddddddddd': ['aaaaaaaaaaaaaaaa']}
        self.assertEqual(L.carry_results(res, state, 'g00000000000', '222222222222', partners), (2, 2))
        self.assertEqual(inputs('aaaaaaaaaaaaaaaa'), '222222222222'); self.assertEqual(inputs('bbbbbbbbbbbbbbbb'), '222222222222')
        self.assertFalse((res / 'cccccccccccccccc.r').exists()); self.assertFalse((res / 'dddddddddddddddd.r').exists())   # their pixel shaders changed: translated again
        self.assertEqual(inputs('eeeeeeeeeeeeeeee'), '999999999999')
        result('aaaaaaaaaaaaaaaa', '111111111111')
        self.assertEqual(L.carry_results(res, state, 'g11111111111', '222222222222', partners), (0, 0))   # the game's own inputs changed: nothing is carried
        self.assertEqual(L.carry_results(res, None, 'g00000000000', '222222222222', partners), (0, 0))
        self.assertEqual(inputs('aaaaaaaaaaaaaaaa'), '111111111111')

    def test_quota_stops_the_build(self):
        root = self.d / 'layer'; (root / 'req').mkdir(parents=True); (root / 'req' / 'x.code').write_bytes(b'x' * 2000)
        self.assertEqual(L.layer_bytes(root), 2000)
        self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--max-bytes', '1000']), 3)
        # another version's folder (an older APK's, or the other app's) is not this version's to answer for: it never stops this build
        v = L.chain_version()
        (root / 'lib' / 'v-000000000000' / 'results').mkdir(parents=True); (root / 'lib' / 'v-000000000000' / 'dmsh_vk.lib').write_bytes(b'o' * 5000)
        (root / 'lib' / 'v-000000000000' / 'results' / 'k.r').write_bytes(b'r' * 5000)
        (root / 'lib' / f'v-{v}').mkdir(); (root / 'lib' / f'v-{v}' / 'dmsh_vk.lib').write_bytes(b'n' * 500)
        self.assertEqual(L.layer_bytes(root, v), 2500); self.assertEqual(L.layer_bytes(root), 12500)
        self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--max-bytes', '3000']), 0)   # (no request that reads back: nothing to build, and no quota stop)

    def test_killed_run_is_carried(self):
        """A run killed half way (lmkd; a Prepare that stopped it) leaves the results it wrote: the next run, whose request tables differ, carries them to its digest instead
        of translating them again, and never carries a result of another digest"""
        root = self.d / 'layer'; root.mkdir()
        self.req = root / 'req'; self.req.mkdir()
        a = self.put(5, 1); b = self.put(5, 2)
        v = L.chain_version(); vdir = root / 'lib' / f'v-{v}'
        seen = []
        def head(k):
            f = vdir / 'results' / f'{k}.r'; d = f.read_bytes(); return json.loads(d[12:12 + struct.unpack_from('<I', d, 8)[0]])
        def fake_build(killed):
            def run(pkg, lib, env, order, expected=None):
                st = json.loads((vdir / L.STATE).read_text())   # saved before the build: the digest this run writes its results with
                seen.append(st['layer'])
                (vdir / 'results').mkdir(parents=True, exist_ok=True)
                keys = [ln.split('\t')[3] for ln in (Path(env['DM_GAMES_DIR']) / GAME / 'shader_map.tsv').read_text().splitlines()[1:]]
                for k in keys[:1] if killed else keys:
                    if (vdir / 'results' / f'{k}.r').is_file() and head(k)['inputs'] == st['layer']: continue   # (a current result: the build keeps it)
                    j = json.dumps({'vk': 't', 'inputs': st['layer'], 'key': k, 'modules': [], 'translated_in': len(seen)}, separators=(',', ':')).encode()
                    (vdir / 'results' / f'{k}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
                if killed: return 137   # the process went: no built.tsv, but the state was saved as it started
                (vdir / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in keys])); return 0
            return run
        orig = L.run_build
        try:
            L.run_build = fake_build(True)
            self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--build', '--work', str(self.d / 'w')]), 137)
            self.assertFalse(L.built_path(root, v).exists())
            done = [p.name[:-2] for p in (vdir / 'results').glob('*.r')]; self.assertEqual(len(done), 1)
            stray = 'eeeeeeeeeeeeeeee'   # a result of some other digest: never moved
            j = json.dumps({'vk': 't', 'inputs': '999999999999', 'key': stray, 'modules': []}, separators=(',', ':')).encode()
            (vdir / 'results' / f'{stray}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
            c = self.put(5, 3)   # a new request: the layer's tables, and so the digest, change
            L.run_build = fake_build(False)
            self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--build', '--work', str(self.d / 'w')]), 0)
        finally: L.run_build = orig
        self.assertNotEqual(seen[0], seen[1])
        self.assertEqual(head(done[0])['inputs'], seen[1]); self.assertEqual(head(done[0])['translated_in'], 1)   # carried from the killed run, not translated again
        for k in {a, b, c} - {done[0]}: self.assertEqual(head(k)['translated_in'], 2)
        self.assertEqual(head(stray)['inputs'], '999999999999')
        self.assertEqual(set(L.read_built(root, v)), {a, b, c})

    def test_verify_batch_and_xlate_batch(self):
        """A verify run takes at most --verify-batch new shaders; --xlate-batch is that run's DMSH_VK_BATCH only (the launcher's background verify: a stop lands between calls)"""
        root = self.d / 'layer'; root.mkdir()
        self.req = root / 'req'; self.req.mkdir()
        keys = [self.put(5, i) for i in range(1, 6)]
        seen = []
        def run(pkg, lib, env, order, expected=None):
            seen.append((env.get('DMSH_VK_BATCH'), len((Path(env['DM_GAMES_DIR']) / GAME / 'shader_map.tsv').read_text().splitlines()) - 1))
            return 1   # (no built.tsv, no verify record: only what the run was given counts here)
        orig = (L.run_build, L.kept_keys)
        try:
            L.run_build = run; L.kept_keys = lambda lib: set(keys)   # every request is one the kept library has: all only verify
            args = ['--game', GAME, '--root', str(root), '--build', '--work', str(self.d / 'w'), '--kept', str(self.d / 'kept'), '--verify']
            self.assertEqual(L.main(args + ['--verify-batch', '3', '--xlate-batch', '16']), 1)
            self.assertEqual(L.main(args), 1)
        finally: L.run_build, L.kept_keys = orig
        self.assertEqual(seen, [('16', 3), (None, 5)])   # the background's batch and call size; the in-game run keeps the defaults (32 a run, the build's 64 a call)
        self.assertNotIn('DMSH_VK_BATCH', os.environ)

    def test_chain_version(self):
        self.assertRegex(L.chain_version(), r'^[0-9a-f]{12}$')

    def test_run_build_runs_the_tool_in_process(self):
        tool = L.HERE / 'vk_android_build.py'
        calls = []
        orig = L.runpy.run_path
        prev = os.environ.get('DMSH_VK_LIVE')
        def run(path, run_name, init_globals):
            calls.append((path, list(L.sys.argv), os.environ['DM_GAME'], os.environ['DMSH_VK_LIVE'], init_globals['VK_BUILD_ORDER']))
            sys.exit(3)
        L.runpy.run_path = run
        try: rc = L.run_build('/p', '/l', {'DM_GAME': 'X', 'DMSH_VK_LIVE': '1'}, ['b', 'a'])
        finally: L.runpy.run_path = orig
        self.assertEqual(rc, 3); self.assertEqual(calls, [(str(tool), [str(tool), '--target', 'vulkan', '/p', '/l'], 'X', '1', ['b', 'a'])])
        self.assertEqual(os.environ.get('DMSH_VK_LIVE'), prev)
        self.assertNotEqual(L.os.environ.get('DM_GAME'), 'X')   # the environment is put back


class LiveBuild(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tool = L.HERE / 'vk_android_build.py'   # a build script: take the scheduling functions by name, as test_vk_android_workers does
        body = [n for n in ast.parse(tool.read_text()).body if isinstance(n, ast.FunctionDef) and n.name in ('live_groups', 'phase_batches', 'translate_live', 'run_graph')]
        cls.vk = {'collections': collections, 'heapq': heapq}
        exec(compile(ast.Module(body=body, type_ignores=[]), str(tool), 'exec'), cls.vk)

    def test_groups(self):
        order = 'ps1 cs1 vs1 ms1 vs2 ps2 ts1 ps3 ps4 cs2'.split()
        stages = {k: k[:2] for k in order}
        pairs = {'vs1': {'ps1', 'ps2', 'cached'}, 'vs2': {'ps2', 'ps3'}}
        groups = self.vk['live_groups']
        self.assertEqual(list(groups(order, stages, pairs, 3)), [
            ['ps1', 'vs1', 'ps2'], ['cs1', 'ms1'], ['vs2', 'ps3', 'ts1'], ['ps4', 'cs2']])
        # More pixels than one group can hold: the vertex is published with the last pixel, after its other inputs exist.
        self.assertEqual(list(groups(['vs1', 'ps1', 'ps2'], stages, pairs, 2)), [['ps1'], ['ps2', 'vs1']])
        # With a cap the limit doubles after each group: a small first group, then fewer publishes
        cs = [f'cs{i}' for i in range(20)]
        self.assertEqual([len(g) for g in groups(cs, {k: 'cs' for k in cs}, {}, 2, 8)], [2, 4, 8, 6])

    def test_even_split(self):
        batches = self.vk['phase_batches']
        for n, workers, sizes in ((0, 2, []), (1, 3, [1]), (5, 2, [3, 2]), (46, 2, [23, 23]), (46, 1, [46]), (2049, 3, [64] * 32 + [1])):
            with self.subTest(n=n, workers=workers):
                phase = list(range(n)); bs = batches(phase, 64, workers)
                self.assertEqual([len(b) for b in bs], sizes)
                self.assertEqual([k for b in bs for k in b], phase)

    def test_publish_reads_only_the_finished_group(self):
        order = ['old', 'p', 'v', 'bad', 'c', 'last']
        available = {'old': ('old', 'ok')}
        reads, published = [], []
        def read(group, in_memory):
            self.assertTrue(in_memory)
            reads.append(list(group))
            return {k: (k, 'fail' if k == 'bad' else 'ok') for k in group}
        class Ex:   # one batch at a time, done at once (Threads' submit / wait)
            n = t = 1
            def __init__(self, nj): self.q = []
            def submit(self, b): self.q.append(b)
            def wait(self): return self.q.pop(0)
            def close(self): pass
        with patch.dict(self.vk, os=os, threading=threading, PROCS=1, NJ=1, XLATE_J=1, STAGE_OF=dict(zip(order, ['cs', 'ps', 'vs', 'ps', 'cs', 'cs'])), PAIRS={'v': {'p'}}, VK_BUILD_ORDER=order,
                        pool_for=lambda n: None, Threads=Ex, pixel_inputs=lambda ks: None, progress=lambda *a: None, read_results=read, write_library=lambda rs: published.append([k for k, st in rs if st == 'ok']),
                        live_published=lambda *args: None), patch.dict(os.environ, DMSH_VK_LIVE_GROUP='2'):
            self.vk['translate_live'](sorted(order[1:]), available)
        self.assertEqual(reads, [['p', 'v'], ['bad', 'c'], ['last']])
        self.assertEqual(published, [['old', 'p', 'v'], ['old', 'p', 'v', 'c']])
        self.assertEqual(list(available), order)   # the ordinary final write takes the last group too


class Timing(unittest.TestCase):
    """The per-run timing line (PhaseClock): the phases are read from the build's own progress lines, nothing of the chain's tools is touched"""
    def test_split(self):
        t = [100.0]; c = [(0.0, 0.0)]
        clk = L.PhaseClock(clock=lambda: t[0], cpu=lambda: c[0])
        def at(dt, user, sys_): t[0] = 100.0 + dt; c[0] = (user, sys_)
        at(2.0, 1.5, 0.2); clk.feed('progress 0 90 transla'); clk.feed('te\nstage: reading\nprogress 10 90 translate\n')
        at(30.0, 40.0, 3.0); clk.feed('progress 90 90 library\n')
        at(34.0, 43.0, 3.5); clk.feed('progress 90 90 check\nprogress 90 90 done\n')
        at(35.0, 43.5, 3.6); clk.mark('built.tsv')
        line = clk.line(90, (900, 4000), (300, 4700), 3100)
        self.assertEqual(line, 'shader_layer timing: 90 shaders in 35.0 s, 2.57/s (cpu 43.5+3.6 s): setup 2.0 s, translate 28.0 s (cpu 41.3), library 4.0 s, check 0.0 s, '
                               'after 1.0 s, built.tsv at 35.0 s; peak 3100 MB; free 900 to 300 MB, swap 4000 to 4700 MB')

    def test_no_progress(self):
        t = [0.0]; clk = L.PhaseClock(clock=lambda: t[0], cpu=lambda: (0.0, 0.0)); t[0] = 5.0
        self.assertTrue(clk.line(1).startswith('shader_layer timing: 1 shader in 5.0 s, 0.20/s'))
        self.assertIn('setup 5.0 s', clk.line(1)); self.assertIn('tail 5.0 s', clk.line(1))

    def test_first_live_library(self):
        t = [100.0]; clk = L.PhaseClock(clock=lambda: t[0], cpu=lambda: (0.0, 0.0))
        t[0] += 6.1; clk.feed('live: library '); clk.feed("with 12 shaders (2 of this run's 4) at 4.0 s\n")
        t[0] += 3.0; clk.feed("live: library with 14 shaders (4 of this run's 4) at 7.0 s\n")
        self.assertIn('first library at 6.1 s', clk.line(4))

    def test_tee_passes_text_through(self):
        import io
        clk = L.PhaseClock(); out = io.StringIO(); tee = L._Tee(out, clk)
        tee.write('progress 1 2 translate\nhello'); tee.flush(); tee.write('\n')
        self.assertEqual(out.getvalue(), 'progress 1 2 translate\nhello\n'); self.assertIn('translate', clk.at)


if __name__ == '__main__':
    unittest.main()
