"""Run the Thor's Activity sampling code with a test clock, and the swapchain publication with a test driver."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
ACTIVITY = REPO / 'android/app/src/main/java/dev/nxnative/android/GameActivity.java'
PRESENT = REPO / 'dm/gfx/vk_android/vka_present.c'


class ThorWindow(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_busy_lower_worker_across_resume(self):
        src = ACTIVITY.with_name('ThorLowerScreen.java').read_text()
        fields = src[src.index('    private Handler worker;'):src.index('    private final Runnable sample')]
        period = src[src.index('    private static final int SAMPLE_MS'):src.index('    private GameActivity owner;')]
        apps = src[src.index('    private void showApps()'):src.index('    private void showCover()')]
        lifecycle = src[src.index('    @Override protected void onResume()'):src.index('    private void requestDeviceReadings()')]
        lifecycle = lifecycle.replace('android.os.Process.THREAD_PRIORITY_BACKGROUND', '0')
        code = '''
import java.util.*;
class Activity {
    protected void onResume() {} protected void onPause() {} boolean isFinishing() { return false; }
}
class HandlerThread implements Runnable {
    static List<HandlerThread> started = new ArrayList<>();
    boolean quit;
    HandlerThread(String name, int priority) {}
    void start() { started.add(this); }
    HandlerThread getLooper() { return this; }
    void quit() { quit = true; }
    public void run() { assert quit; } // The test releases an in-flight read explicitly.
}
class Handler {
    final HandlerThread thread;
    final List<Runnable> queue = new ArrayList<>();
    Handler(HandlerThread t) { thread = t; }
    HandlerThread getLooper() { return thread; }
    void post(Runnable r) { queue.add(r); }
    long deadline;
    void postAtTime(Runnable r, long at) { deadline = at; assert !queue.contains(r); queue.add(r); }
    void removeCallbacks(Runnable r) { queue.removeIf(task -> task == r); }
}
class Intent {}
class Game { boolean paused; boolean paused() { return paused; } Intent getIntent() { return new Intent(); } String readinessDriverName() { return "driver"; } }
class Os { static String getenv(String name) { return "build"; } }
class SystemClock {
    static long now;
    static long uptimeMillis() { return now; }
    static long elapsedRealtime() { return now; }
}
class Native {
    static boolean fresh;
    static int polls;
    static boolean fps(float[] rate) { polls++; return fresh; }
}
class ViewGroup {
    static class LayoutParams { static int MATCH_PARENT; LayoutParams(int w, int h) {} }
    void removeView(LowerApps a) {}
}
class LowerApps {
    LowerApps(Activity a, Runnable close) {}
    Object getParent() { return new ViewGroup(); }
}
class R { static class string { static int lower_screen_waiting = 1, lower_screen_stale = 2; } }
class ThorLowerScreen extends Activity {
    static ThorLowerScreen lower;
    static Game game = new Game();
    Game owner = game;
    static final Handler ui = new Handler(null);
    final Runnable sample = this::sampleStats;
    final float[] rate = new float[7];
    LowerApps apps;
    void addContentView(LowerApps apps, ViewGroup.LayoutParams params) {}
    Object art = new Object();
    boolean coverReady, devicePending, hadFrames, resetCpu;
    long pausedAt, nextSample;
    int reads;
    static class DeviceReadings {}
    DeviceReadings readings;
    static class Stats {
        int updates, clears, status;
        boolean needsDevice() { return true; }
        void unavailable(int reason) { status = reason; clears++; }
        void frames(long now, float[] rate, String name) { assert now == SystemClock.now; updates++; }
    }
    Stats stats;
    void requestDeviceReadings() { reads++; resetCpu = false; }
    void loadCover(Handler session, Intent intent) {}
    PERIOD
    APPS
    FIELDS
    LIFECYCLE
    static void finishRead(int index) {
        HandlerThread.started.get(index).run();
        while (!ui.queue.isEmpty()) ui.queue.remove(0).run();
    }
    public static void main(String[] args) {
        lower = new ThorLowerScreen();
        lower.onResume();
        Handler first = lower.worker;
        for (int i = 0; i < 8; i++) { lower.onPause(); lower.onResume(); }
        assert HandlerThread.started.size() == 1 && !lower.active(first);
        finishRead(0);
        assert HandlerThread.started.size() == 2 && lower.active(lower.worker);
        lower.onPause();
        lower = new ThorLowerScreen();
        lower.onResume();
        assert HandlerThread.started.size() == 2;
        lower.onPause();
        finishRead(1);
        assert HandlerThread.started.size() == 2;
        lower.onResume();
        assert HandlerThread.started.size() == 3 && lower.active(lower.worker);
        lower.onPause();
        finishRead(2);

        lower.art = null;
        Stats stats = lower.stats = new Stats();
        lower.onResume();
        assert stats.status == R.string.lower_screen_waiting;
        ui.queue.remove(0).run();
        assert Native.polls == 1 && lower.reads == 0 && stats.clears == 1;
        assert ui.deadline == 1000;
        Native.fresh = true;
        SystemClock.now = 1000;
        ui.queue.remove(0).run();
        assert Native.polls == 2 && stats.updates == 1 && lower.reads == 1;
        assert ui.deadline == 2000;
        lower.showApps();
        assert ui.queue.isEmpty() && lower.resetCpu;
        SystemClock.now = 1250;
        lower.hideApps();
        assert ui.queue.size() == 1 && ui.deadline == 2000;
        lower.rate[6] = 1000; // The last window is still fresh, but it ended before the picker opened.
        SystemClock.now = 2000;
        ui.queue.remove(0).run();
        assert stats.updates == 1 && lower.reads == 1;
        Native.fresh = false;
        lower.rate[6] = 0;
        SystemClock.now = 3000;
        ui.queue.remove(0).run();
        assert stats.status == R.string.lower_screen_stale && stats.clears == 2 && lower.reads == 1;
        SystemClock.now = 4000;
        Native.fresh = true;
        ui.queue.remove(0).run();
        assert Native.polls == 5 && stats.updates == 2 && lower.reads == 2;
        game.paused = true;
        SystemClock.now = 5000;
        ui.queue.remove(0).run();
        assert lower.resetCpu && Native.polls == 5 && stats.updates == 2 && lower.reads == 2;
        game.paused = false;
        SystemClock.now = 6000;
        ui.queue.remove(0).run();
        assert !lower.resetCpu && Native.polls == 6 && stats.updates == 3 && lower.reads == 3;
        lower.showApps();
        lower.onPause();
        assert lower.apps == null && ui.queue.isEmpty();
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'ThorLowerScreen.java'
            file.write_text(code.replace('FIELDS', fields).replace('LIFECYCLE', lifecycle)
                            .replace('PERIOD', period).replace('APPS', apps))
            subprocess.run(['javac', file], check=True)
            subprocess.run(['java', '-ea', '-cp', tmp, 'ThorLowerScreen'], check=True)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_window_redraw(self):
        src = ACTIVITY.read_text()
        start = src.index('    private SurfaceView thorGameSurface;')
        stop = src.index('\n    }', src.index('    private void refreshThorWindow()', start)) + 6
        self.assertIn('if (ThorLowerScreen.supported()) thorGameSurface = surface;', src)
        self.assertIn('private void fpsTick() {\n        refreshThorWindow();', src)
        self.assertIn('ui.removeCallbacksAndMessages(null);', src[src.index('void onDestroy()'):])
        code = '''
public class WindowTest {
    static class Clock { static long now; static long uptimeMillis() { return now; } }
    static class Native { static long frame; static int reads; static long gamePresent() { reads++; return frame; } }
    static class SurfaceView {
        boolean visible = true, valid = true; int draws;
        boolean isShown() { return visible; }
        SurfaceView getHolder() { return this; }
        SurfaceView getSurface() { return this; }
        boolean isValid() { return valid; }
        void invalidate() { draws++; }
    }
    boolean resumedNow = true, stopped, paused;
    IMPLEMENTATION
    void sample(long time, long frame) { Clock.now = time; Native.frame = frame; refreshThorWindow(); }
    void run() {
        sample(0, 0); assert Native.reads == 0;
        SurfaceView v = thorGameSurface = new SurfaceView();
        sample(0, 0); sample(500, 1); assert v.draws == 0;
        sample(1000, 1); sample(1500, 15); assert v.draws == 1;
        sample(2000, 15); sample(5000, 15); assert v.draws == 2;
        paused = true; sample(6000, 18);
        paused = false; sample(7000, 18); sample(8000, 18); assert v.draws == 2;
        sample(9000, 19); assert v.draws == 3;
        resumedNow = false; sample(10000, 22);
        resumedNow = true; sample(11000, 22); assert v.draws == 3;
        stopped = true; sample(12000, 25);
        stopped = false; sample(13000, 25); assert v.draws == 3;
        v.visible = false; sample(14000, 26);
        v.visible = true; sample(15000, 26); assert v.draws == 3;
        v.valid = false; sample(16000, 27);
        v.valid = true; sample(17000, 27); assert v.draws == 3;
        sample(18000, 28); assert v.draws == 4;
    }
    public static void main(String[] a) { new WindowTest().run(); }
}
'''
        with tempfile.TemporaryDirectory() as d:
            java = Path(d) / 'WindowTest.java'
            java.write_text(code.replace('IMPLEMENTATION', src[start:stop].replace('android.os.SystemClock', 'Clock')))
            subprocess.run(['javac', '-d', d, java], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'WindowTest'], check=True)

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_present_tickets(self):
        src = PRESENT.read_text()
        state = src[src.index('static _Atomic uint64_t g_last_game_present;'):src.index('static int present_one(')]
        accepted = src[src.index('    int accepted = pr == VK_SUCCESS'):].split('    vka_qhold_add', 1)[0]
        self.assertIn('gi.ticket = 0;', src[src.index('static int present_one('):])
        code = '''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#define VKA_ENV(name, dflt) (dflt)
typedef int VkResult;
enum { VK_SUCCESS = 0, VK_SUBOPTIMAL_KHR = 1000001003 };
static struct { int q; uint64_t tl_queued; } V;
static int answer, calls;
static int submit(int q, const int *pi) { (void)q; (void)pi; calls++; return answer; }
static struct { int (*vkQueuePresentKHR)(int, const int *); } vk = {submit};
STATE
static int present(uint64_t ticket, int r, int result) {
    struct { uint64_t ticket; } item = {ticket}, *it = &item;
    int pi = 0; answer = result;
    VkResult pr = r ? r : vk.vkQueuePresentKHR(V.q, &pi);
ACCEPTED
    return accepted;
}
int main(void) {
    present(1, 0, 0); assert(nxhost_game_present() == 1);
    assert(present(0, 0, 0)); assert(nxhost_game_present() == 1);
    assert(!present(2, -1, 0) && !present(3, 0, -1)); assert(nxhost_game_present() == 1);
    assert(present(4, 0, VK_SUBOPTIMAL_KHR)); assert(nxhost_game_present() == 4 && calls == 4);
    assert(present_order(0) && !present_order(1));   /* a frame already queued needs no wait */
}
'''
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / 'ticket.c', Path(d) / 'ticket'
            c.write_text(code.replace('STATE', state).replace('ACCEPTED', accepted))
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', c, '-o', exe], check=True)
            subprocess.run([exe], check=True)


class KeyboardOverLowerScreen(unittest.TestCase):
    """The Thor shows the soft keyboard on the lower screen, over the top window there that may take one. The game-time cover must be such a window (both
    NOT_FOCUSABLE and ALT_FOCUSABLE_IM), or the keyboard of a game's text box is drawn under it. Closing the cover for the box instead left the system's
    lower-screen keyboard target on a dead window: no keyboard at all, also after the game."""
    def test_cover_takes_the_keyboard_over_it(self):
        src = ACTIVITY.with_name('ThorLowerScreen.java').read_text()
        create = src[src.index('    @Override protected void onCreate('):src.index('    void companionUnavailable()')]
        self.assertIn('FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM', create)
        self.assertNotIn('ThorLowerScreen.release', ACTIVITY.with_name('TextInput.java').read_text())

    def test_game_ends_after_its_cover(self):
        src = ACTIVITY.with_name('ThorLowerScreen.java').read_text()
        release = src[src.index('    static void release('):src.index('    static boolean coverGone()')]
        self.assertLess(release.index('clearFlags(WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM)'), release.index('lower.finishAndRemoveTask()'))
        end = ACTIVITY.read_text()
        end = end[end.index('    private void endProcess()'):end.index('    private static final long END_COVER_MS')]
        self.assertLess(end.index('ThorLowerScreen.release(this)'), end.index('killProcess'))
        self.assertLess(end.index('ThorLowerScreen.coverGone()'), end.index('killProcess'))


class KeysBackFromLowerScreen(unittest.TestCase):
    """Issue 19: the lower screen in front with only the cover on it, which takes no key, ended in "isn't responding"."""

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
    def test_keys_return_to_the_game(self):
        src = ACTIVITY.read_text()
        fix = src[src.index('    private static final int KEYS_BACK_MS'):src.index('    @Override public void onWindowFocusChanged')]
        lower = ACTIVITY.with_name('ThorLowerScreen.java').read_text()
        back = lower[lower.index('    static void returnKeys('):]
        back = back[:back.index('\n    }') + 6]
        code = '''
class Activity { void onTopResumedActivityChanged(boolean top) {} }
class Handler {
    Runnable due;
    void removeCallbacks(Runnable r) { if (due == r) due = null; }
    void postDelayed(Runnable r, long ms) { assert ms < 5000; due = r; }
}
class ThorLowerScreen {
    static GameActivity game; static ThorLowerScreen lower; static int returned;
    boolean resumed;
    static void toFront(GameActivity a) { returned++; }
    RETURN
}
class GameActivity extends Activity {
    final Handler ui = new Handler();
    boolean resumedNow = true;
    FIX
}
public class KeysTest {
    static int after(GameActivity a, boolean top) {   // how often the game came to the front for this change
        int before = ThorLowerScreen.returned;
        a.onTopResumedActivityChanged(top);
        Runnable r = a.ui.due; a.ui.due = null;
        if (r != null) r.run();
        return ThorLowerScreen.returned - before;
    }
    public static void main(String[] args) {
        GameActivity a = new GameActivity();
        ThorLowerScreen.game = a;
        assert after(a, false) == 0 : "no cover";
        ThorLowerScreen.lower = new ThorLowerScreen();
        assert after(a, false) == 0 : "an app open over the cover keeps its keys";
        ThorLowerScreen.lower.resumed = true;
        assert after(a, false) == 1 : "only the cover is there";
        assert after(a, true) == 0 : "the game in front is left alone";
        a.resumedNow = false;
        assert after(a, false) == 0 : "a game in the background stays there";
        a.resumedNow = true;
        a.onTopResumedActivityChanged(false);
        assert after(a, true) == 0 : "it came back by itself";
    }
}
'''.replace('FIX', fix.replace('@Override public void', 'public void')).replace('RETURN', back)
        with tempfile.TemporaryDirectory() as tmp:
            java = Path(tmp) / 'KeysTest.java'
            java.write_text(code)
            subprocess.run(['javac', str(java)], check=True, cwd=tmp)
            subprocess.run(['java', '-ea', '-cp', tmp, 'KeysTest'], check=True)


class AppsOnLowerScreen(unittest.TestCase):
    """Holding the cover lists the player's apps: the window must take touches (but never the focus), and Android must let the app see the others."""
    def test_cover_can_be_held(self):
        lower = ACTIVITY.with_name('ThorLowerScreen.java').read_text()
        self.assertNotIn('FLAG_NOT_TOUCHABLE', lower)
        pause = lower[lower.index('    @Override protected void onPause()'):]
        self.assertIn('hideApps();', pause[:pause.index('\n    }')])
        manifest = (REPO / 'android/app/src/main/AndroidManifest.xml').read_text()
        self.assertIn('android.intent.category.LAUNCHER', manifest[manifest.index('<queries>'):manifest.index('</queries>')])


class FrontendStartsOnTop(unittest.TestCase):
    """A frontend on the Thor's lower screen (a dual-screen home) launches through FrontendLaunch: the game and Home it starts move themselves to the top
    screen in onCreate (ThorLowerScreen.moveToTop), so FrontendLaunch's own starts need nothing."""
    def test_frontend_starts_land_on_the_top_screen(self):
        src = ACTIVITY.with_name('FrontendLaunch.java').read_text()
        self.assertIn('startActivity(new Intent(this, GameActivity.class)', src)
        self.assertIn('Intent h = new Intent(this, MainActivity.class)', src)
        self.assertIn('if (saved == null && ThorLowerScreen.moveToTop(this)) { movedToTop = true; return; }', ACTIVITY.read_text())
        self.assertIn('if (saved == null && ThorLowerScreen.moveToTop(this)) return;', ACTIVITY.with_name('MainActivity.java').read_text())
        lower = ACTIVITY.with_name('ThorLowerScreen.java').read_text()
        move = lower[lower.index('    static boolean moveToTop('):lower.index('    static void keepOnTop(')]
        self.assertIn('if (!onLowerScreen(a) || from.getBooleanExtra(TOP, false)) return false;', move)   # elsewhere, or moved once already: left as it is
        self.assertIn('setLaunchDisplayId(Display.DEFAULT_DISPLAY)', move)
