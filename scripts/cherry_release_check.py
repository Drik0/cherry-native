#!/usr/bin/env python3
"""Checks to run before a Cherry Native release: the mistakes that reached players once.

Usage: cherry_release_check.py [APK ...]   (run from the repository root; exit 1 on any failure)

1. Each APK's assets/pack/tools.zip holds the data files the Switch 1 tools read (347 shipped without
   s1/dm/tools/sdk_patches.tsv, and every Switch 1 rewrite stopped at its start).
2. Every Switch 1 game the launcher lists (peanuts_games.json) is in s1 nxGames, and every nxGames entry
   has its profile (game.tsv): the 0.2.0 port left 8 shipped games without one.
3. The launcher's reflection calls into the on-device classes name methods that exist with those
   parameter types (PackPolicy.reason, GameSettings.setDisplay).
4. No mojibake (UTF-8 read as Latin-1) in the launcher's sources and strings.
5. Each string-array has as many items in every language as in English: a shorter one crashes there.
6. With capstone installed, every Switch 1 profile's patches load (a duplicated build entry stops
   patch_nso.py).
"""
import glob, importlib.util, json, os, re, subprocess, sys, zipfile

ROOT = os.getcwd()
APP = os.path.join(ROOT, 'android', 'app')
S1 = os.path.join(ROOT, 's1')
failures = []


def fail(check, msg):
    failures.append(f'{check}: {msg}')
    print(f'[RED] {check}: {msg}')


def read(p):
    with open(p, encoding='utf-8', errors='replace') as f:
        return f.read()


# 1. tools.zip data files
# read only by developer tools (lint, log triage, docs), never by a build on the phone; Peanuts' own tools.zip leaves them out too
DEV_ONLY = {'advanced_fix.tsv', 'env_switches_vendored.tsv', 'errors.tsv', 'impact_map.tsv', 'lint_python_baseline.tsv', 'log_noise.tsv', 'log_rules.tsv'}

def check_tools_zip(apks):
    tools = os.path.join(S1, 'dm', 'tools')
    data = sorted(f for f in os.listdir(tools) if f.endswith('.tsv'))
    srcs = ''.join(read(p) for p in glob.glob(os.path.join(tools, '*.py')) + glob.glob(os.path.join(S1, 'scripts', '*.py')))
    used = [f for f in data if f in srcs and f not in DEV_ONLY]
    for apk in apks:
        with zipfile.ZipFile(apk) as z:
            if 'assets/pack/tools.zip' not in z.namelist():
                fail('tools.zip', f'{apk}: no assets/pack/tools.zip'); continue
            import io
            names = set(zipfile.ZipFile(io.BytesIO(z.read('assets/pack/tools.zip'))).namelist())
        for f in used:
            if f's1/dm/tools/{f}' not in names:
                fail('tools.zip', f'{os.path.basename(apk)} lacks s1/dm/tools/{f}, which the Switch 1 tools read')
    print(f'tools.zip: {len(used)} data files checked in {len(apks)} APK(s)')


# 2. Switch 1 profiles
def check_profiles():
    props = read(os.path.join(S1, 'android', 'app', 'gradle.properties'))
    games = [g.strip() for g in re.search(r'(?m)^nxGames=(.*)$', props).group(1).split(',') if g.strip()]
    for g in games:
        if not os.path.isfile(os.path.join(S1, 'dm', 'games', g, 'game.tsv')):
            fail('profiles', f'{g} is in s1 nxGames without s1/dm/games/{g}/game.tsv')
    listed = glob.glob(os.path.join(APP, 'src', '*', 'res', 'raw', 'peanuts_games.json'))
    for p in listed:
        j = json.loads(read(p))
        ids = {k.upper() for k in (j.get('games') or {})} if isinstance(j.get('games'), dict) else \
            {str(x.get('title_id', x.get('id', ''))).upper() for x in j.get('games', []) if isinstance(x, dict)}
        for g in sorted(i for i in ids if i and i not in games):
            fail('profiles', f'{g} is listed in {os.path.relpath(p, ROOT)} but not in s1 nxGames')
    print(f'profiles: {len(games)} Switch 1 games')


# 3. reflection
KNOWN_UNREACHABLE = {('DumpCheck', 'checkProgram')}   # program n of a collection .nup: Pack.nupMembers is empty in Cherry


def check_reflection():
    alljava = {}
    for p in glob.glob(os.path.join(APP, 'src', '*', 'java', '**', '*.java'), recursive=True):
        alljava[os.path.basename(p)[:-5]] = alljava.get(os.path.basename(p)[:-5], '') + read(p)
    call = re.compile(r'(?:Upstream\.)?(?:call|get|getStatic|set|field|newInstance)\w*\(\s*(?:Upstream\.)?k\("(\w+)"\)\s*,\s*[^,]+,\s*"(\w+)"\s*'
                      r'(?:,\s*new Class<\?>\[\]\s*\{([^}]*)\})?', re.S)
    n = 0
    for p in glob.glob(os.path.join(APP, 'src', 'main', 'java', '**', '*.java'), recursive=True):
        t = read(p)
        for m in call.finditer(t):
            n += 1
            cls, meth, sig = m.groups()
            where = f'{os.path.relpath(p, ROOT)}:{t[:m.start()].count(chr(10)) + 1}'
            body = alljava.get(cls)
            if body is None:
                fail('reflection', f'{where}: no class {cls}'); continue
            if (cls, meth) in KNOWN_UNREACHABLE: continue
            if not re.search(r'\b' + meth + r'\b', body):
                fail('reflection', f'{where}: {cls} has no {meth}'); continue
            if sig is None or 'k(' in sig or (cls, meth) in KNOWN_UNREACHABLE:
                continue   # a type named by k("...") is not checked here
            types = [s.strip().replace('.class', '').split('.')[-1] for s in sig.split(',') if s.strip()]
            ok = False
            for d in re.finditer(r'\b' + meth + r'\s*\(([^)]*)\)\s*(?:throws[^{;]*)?\{', body):
                ps = [re.sub(r'<.*>', '', re.sub(r'\s+\w+$', '', x).replace('final ', '').strip()).split('.')[-1]
                      for x in d.group(1).split(',') if x.strip()]
                if ps == types: ok = True; break
            if not ok:
                fail('reflection', f'{where}: no {cls}.{meth}({", ".join(types)})')
    print(f'reflection: {n} calls')


# 4. mojibake
MOJI = re.compile('Ã[\u0080-¿ -ÿ]|â€|ðŸ|Â[ -¿]')


def check_mojibake():
    files = [p for p in glob.glob(os.path.join(APP, 'src', '*', 'java', '**', '*.java'), recursive=True) if 'jvmtest' not in p] + \
        glob.glob(os.path.join(APP, 'src', '*', 'res', 'values*', '*.xml'))   # the JVM tests hold mojibake on purpose (Evolved273Test)
    for p in files:
        for i, line in enumerate(read(p).split('\n'), 1):
            if MOJI.search(line):
                fail('mojibake', f'{os.path.relpath(p, ROOT)}:{i}: {line.strip()[:80]}')
    print(f'mojibake: {len(files)} files')


# 5. string arrays
def arrays(p):
    return {m.group(1): len(re.findall(r'<item>', m.group(2))) for m in re.finditer(r'<string-array name="(\w+)"[^>]*>(.*?)</string-array>', read(p), re.S)}


def check_arrays():
    for res in glob.glob(os.path.join(APP, 'src', '*', 'res')):
        base = {}
        for p in glob.glob(os.path.join(res, 'values', '*.xml')): base.update(arrays(p))
        for d in glob.glob(os.path.join(res, 'values-*')):
            loc = {}
            for p in glob.glob(os.path.join(d, '*.xml')): loc.update(arrays(p))
            for k, v in loc.items():
                if k in base and v != base[k]:
                    fail('arrays', f'{os.path.relpath(d, ROOT)}: {k} has {v} items, English has {base[k]}')
    print('arrays: checked')


# 6. patches load
def check_patches():
    if importlib.util.find_spec('capstone') is None:
        print('patches: skipped (pip install capstone to run it)'); return
    games = sorted({os.path.basename(os.path.dirname(p)) for p in glob.glob(os.path.join(S1, 'dm', 'games', '*', 'patches.*'))})
    code = ("import sys, runpy; sys.path.insert(0, 'dm/tools'); sys.argv = ['patch_nso.py', 'NO_SUCH.nso', 'NO_OUT', 'main', '--target', 'android']\n"
            "try: runpy.run_path('dm/tools/patch_nso.py', run_name='__main__')\n"
            "except FileNotFoundError: pass\n")
    for g in games:
        if not os.path.isfile(os.path.join(S1, 'dm', 'games', g, 'game.tsv')): continue
        r = subprocess.run([sys.executable, '-c', code], cwd=S1, env=dict(os.environ, DM_GAME=g), capture_output=True, text=True)
        if r.returncode:
            fail('patches', f'{g}: {(r.stderr or r.stdout).strip().splitlines()[-1][:160]}')
    print(f'patches: {len(games)} profiles')


# 7. Switch 2 games: each nxGames entry has its host, its launcher library and its profile in every APK that carries Switch 2 hosts; a profile
# without shader tables (nxnative's newer ones) needs the phone's Prepare to take the dump's (PackService.adoptSplitTables)
def check_s2(apks):
    import io
    props = read(os.path.join(APP, 'gradle.properties'))
    games = [g.strip() for g in re.search(r'(?m)^nxGames=(.*)$', props).group(1).split(',') if g.strip()]
    for g in games:
        if not os.path.isfile(os.path.join(ROOT, 'dm', 'games', g, 'game.tsv')): fail('switch 2', f'{g} has no profile')
    tableless = [g for g in games if not os.path.isfile(os.path.join(ROOT, 'dm', 'games', g, 'shader_map.tsv'))]
    if tableless and 'adoptSplitTables' not in read(os.path.join(APP, 'src', 'ondevice', 'java', 'dev', 'nxnative', 'android', 'PackService.java')):
        fail('switch 2', f'{len(tableless)} profiles have no shader_map.tsv and Prepare does not take the split\'s tables')
    for apk in apks:
        with zipfile.ZipFile(apk) as z:
            names = set(z.namelist())
            if not any(n.startswith('lib/arm64-v8a/libnxhost_04') for n in names): continue   # Legacy: no Switch 2
            tools = set(zipfile.ZipFile(io.BytesIO(z.read('assets/pack/tools.zip'))).namelist()) if 'assets/pack/tools.zip' in names else set()
        for g in games:
            for lib in (f'libnxhost_{g}.so', f'libnxlaunch_{g}.so'):
                if f'lib/arm64-v8a/{lib}' not in names: fail('switch 2', f'{os.path.basename(apk)} lacks {lib}')
            if not any(t.endswith(f'dm/games/{g}/game.tsv') for t in tools): fail('switch 2', f'{os.path.basename(apk)} lacks the profile of {g}')
    print(f'switch 2: {len(games)} games ({len(tableless)} take their shader tables from the dump)')


if __name__ == '__main__':
    check_tools_zip(sys.argv[1:])
    check_s2(sys.argv[1:])
    check_profiles()
    check_reflection()
    check_mojibake()
    check_arrays()
    check_patches()
    print(f'{len(failures)} problem(s)')
    sys.exit(1 if failures else 0)
