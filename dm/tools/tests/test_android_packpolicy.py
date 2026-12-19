"""The on-device job's automatic pause (android/app/src/ondevice PackPolicy.java, used by PackService) on the JVM: battery below 20 % and not charging; thermal
status SEVERE or worse, held until MODERATE or better; Go on anyway lifts the heat pause below CRITICAL (GitHub #38: a handheld that reports SEVERE while cool).
Also the readings each pause writes to the step's log. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/ondevice/java/dev/nxnative/android/PackPolicy.java'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/PackPolicyJvmTest.java'
SERVICE = REPO / 'android/app/src/ondevice/java/dev/nxnative/android/PackService.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Policy(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='packpolicy_'))
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(cls.tmp), str(SRC), str(TEST)], check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_on(self, *lines):
        r = subprocess.run(['java', '-cp', str(self.tmp), 'dev.nxnative.android.PackPolicyJvmTest', *lines], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.splitlines()

    def test_resume_in_pack_only_for_manual_quota_recovery(self):
        # API level, automatic, state, reason. A failed retry on an older install stored "refused" over "timeout".
        cases = [('35 0 paused timeout', True), ('37 0 paused refused', True), ('34 0 paused refused', False),
                 ('35 1 paused timeout', False), ('37 1 paused refused', False), ('37 0 running timeout', False),
                 ('37 0 paused user', False), ('37 0 paused battery', False), ('37 0 paused play', False)]
        out = self.run_on(*(f'resume {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])

    def test_timed_out_job_keeps_its_place_ahead_of_the_queue(self):
        # Busy, waiting, active, requested, remembered for Resume. Only the interrupted job can reclaim its place.
        cases = [('0 1 - A A', False), ('0 1 - C A', True), ('0 1 - C -', True),
                 ('0 1 B A A', True), ('0 1 A A -', False), ('1 1 - A A', True), ('0 0 - A -', False)]
        out = self.run_on(*(f'queue {args}' for args, _ in cases))
        self.assertEqual(out[:-1], [str(expected).lower() for _, expected in cases])

    def test_resume_screen_is_private_and_runs_in_the_service_process(self):
        app = ET.parse(REPO / 'android/app/src/ondevice/AndroidManifest.xml').find('application')
        android = '{http://schemas.android.com/apk/res/android}'
        screen = app.find(f"activity[@{android}name='.PrepareResumeActivity']")
        service = app.find(f"service[@{android}name='.PackService']")
        self.assertEqual(screen.get(android + 'exported'), 'false')
        self.assertEqual(screen.get(android + 'process'), service.attrib[android + 'process'])

    def test_shader_workers_adapt_to_the_phone(self):
        # request (0 = Auto), available CPUs, MiB available, Android's low-memory threshold, low flag, thermal status
        cases = [('0 8 8192 512 0 0', 7), ('0 12 12000 512 0 0', 11), ('8 4 8192 512 0 0', 3),
                 ('0 1 800 512 0 0', 1), ('3 12 12000 512 0 0', 3), ('8 8 2560 512 0 0', 2),
                 ('8 8 2560 1024 0 0', 1), ('0 8 8000 512 1 0', 1), ('0 8 8192 512 0 2', 3),
                 ('8 8 8192 512 0 3', 1), ('1 8 8192 512 0 0', 1), ('0 12 16384 512 0 6', 1)]
        values = self.run_on(*(f'shaders {args}' for args, _ in cases))
        self.assertEqual(list(map(int, values[:len(cases)])), [expected for _, expected in cases])

    def reasons(self, *lines):
        return [l.split('\t')[:2] for l in self.run_on(*lines)[:-1]]

    def test_heat_never_pauses(self):   # heat only reduces the workers (to one from SEVERE); no thermal status, with or without Go on anyway, pauses the job
        rows = [f'80 0 {th} {was} {ov}' for th in range(7) for was in ('-', 'thermal') for ov in (0, 1)]
        self.assertEqual(set(r[0] for r in self.reasons(*rows)), {'-'})
        self.assertEqual(set(r[1] for r in self.reasons(*rows)), {'false'})   # no heat pause, so nothing for Go on anyway to lift
        self.assertEqual(self.run_on('workers 6 0', 'workers 6 2', 'workers 6 3', 'workers 6 4', 'workers 0 0', 'workers 6 6')[:6], ['6', '6', '1', '1', '1', '1'])

    def test_battery(self):   # below 20 % on battery pauses, and says battery, whatever the heat
        self.assertEqual(self.reasons('19 0 0 - 0', '19 1 0 - 0', '20 0 0 - 0', '10 0 3 - 1'),
                         [['battery', 'false'], ['-', 'false'], ['-', 'false'], ['battery', 'false']])

    def test_a_game_pauses_and_its_kills_do_not_count(self):   # a game of this app runs: the job waits ("play"), and Android ending its process then does not count toward failure
        out = [l.split('\t') for l in self.run_on('80 1 0 - 0 1', '80 1 0 - 0 0', '10 0 0 - 0 1')[:-1]]
        self.assertEqual([(r[0], r[3]) for r in out], [('play', 'false'), ('-', 'true'), ('battery', 'false')])
        src = SERVICE.read_text(encoding='utf-8')
        self.assertRegex(src, r'if \(!PackPolicy\.killCounts\(playing\)\) \{[^}]*j\.endedAll\(\);')   # the sticky restart forgets the start a game's kill ended
        self.assertIn('"paused".equals(j.state()) && "play".equals(j.reason())', src)   # a job waiting for a game comes back after a kill too

    def test_readings(self):
        out = self.run_on('80 1 3 - 0')
        self.assertEqual(out[0].split('\t')[2], 'thermal status 3 (severe), headroom 0.50, battery 80 %, charging')
        self.assertEqual(out[-1], 'thermal status 1 (light), headroom not known, battery 50 %')

    def test_service_uses_policy(self):   # PackService decides with PackPolicy, and logs each pause and each going on to the step's log
        src = SERVICE.read_text(encoding='utf-8')
        self.assertIn('PackPolicy.reason(batteryPct, charging, thermal, autoReason, heatOverride, playing)', src)
        self.assertIn('stepLog(j, "pausing: "', src)
        self.assertIn('stepLog(j, "going on after the "', src)
        self.assertNotIn('THERMAL_STATUS_SEVERE', src)
        self.assertIn('PackPolicy.workers(', src)

    def test_every_pause_logged(self):   # every way the job pauses or stops by itself writes a [pack] line to the step's log (stepLog), not only logcat
        src = SERVICE.read_text(encoding='utf-8')
        for what in ('"pausing: timeout:', '"pausing: refused:', '"paused: " + stopReason', '"the tool did not stop within 20 s of the "', '"stopping: the step was ended by Android "',
                     '"going on after Android ended the job\'s process', '"pause asked (from "', '"going on anyway: the heat pause is lifted'):
            self.assertIn('stepLog(', src[src.index(what) - 40:src.index(what)], what)

    def test_keep_screen_on(self):   # Settings › Keep the screen on while preparing: on by default, applied by Home's card while the job runs
        prefs = (REPO / 'android/app/src/main/java/dev/nxnative/android/Prefs.java').read_text(encoding='utf-8')
        self.assertIn('getBoolean("keep_screen_preparing", true)', prefs)
        card = (REPO / 'android/app/src/ondevice/java/dev/nxnative/android/Ondevice.java').read_text(encoding='utf-8')
        self.assertIn('keepScreen(running && Prefs.keepScreenPreparing(a));', card)
        self.assertIn('FLAG_KEEP_SCREEN_ON', card[card.index('void keepScreen('):])


if __name__ == '__main__':
    unittest.main()
