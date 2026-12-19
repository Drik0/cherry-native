"""Exercise the import client's actual Java method with a scheduled Binder test double.

The compiler can reply before its process exits. Completion and cancellation must
both await that exit, and cancellation must survive a policy change after it fires.
The APK build separately checks the complete service against the Android SDK.
"""
from contextlib import ExitStack
import select
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SERVICE = REPO / 'android/app/src/ondevice/java/dev/nxnative/android/GpuPrepareService.java'

HARNESS = r'''
import java.io.*;
import java.nio.*;
import java.nio.file.Files;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.function.BooleanSupplier;

class Looper {
    static final ExecutorService main = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "test-main"); t.setDaemon(true); return t;
    });
    static Looper getMainLooper() { return new Looper(); }
}
class Handler {
    interface Callback { boolean handle(Message m); }
    Callback callback;
    Handler(Looper l) {}
    Handler(Looper l, Callback c) { callback = c; }
    void post(Runnable r) { Looper.main.execute(r); }
}
class Bundle extends HashMap<String, String> {
    void putString(String k, String v) { put(k, v); }
    String getString(String k) { return get(k); }
}
class Message {
    Messenger replyTo;
    Bundle data; int what;
    static Message obtain(Object unused, int what) { Message m = new Message(); m.what = what; return m; }
    Bundle getData() { return data; }
    void setData(Bundle b) { data = b; }
}
class RemoteException extends Exception {}
class IBinder {
    interface DeathRecipient { void binderDied(); }
    DeathRecipient recipient;
    final CountDownLatch requested = new CountDownLatch(1);
    Messenger reply;
    final CountDownLatch stop = new CountDownLatch(1);
    boolean dead;
    synchronized boolean isBinderAlive() { return !dead; }
    synchronized void linkToDeath(DeathRecipient r, int flags) throws RemoteException {
        if (dead) throw new RemoteException();
        recipient = r;
    }
    synchronized void die() { dead = true; if (recipient != null) recipient.binderDied(); }
    void finish(String outcome) throws RemoteException {
        Message m = new Message(); Bundle b = new Bundle(); b.putString("result", "compiled"); b.putString("outcome", outcome); m.setData(b);
        reply.send(m);
    }
}
class Messenger {
    Handler handler; IBinder binder;
    Messenger(Handler h) { handler = h; }
    Messenger(IBinder b) { binder = b; }
    void send(Message m) throws RemoteException {
        if (handler != null) handler.post(() -> handler.callback.handle(m));
        else if (m.what == GpuPrepareService.STOP) binder.stop.countDown();
        else { binder.reply = m.replyTo; binder.requested.countDown(); }
    }
}
class ComponentName {}
class Intent { Intent(Context c, Class<?> cls) {} }
interface ServiceConnection {
    void onServiceConnected(ComponentName n, IBinder b);
    void onServiceDisconnected(ComponentName n);
    void onBindingDied(ComponentName n);
    void onNullBinding(ComponentName n);
}
class Context {
    static final int BIND_AUTO_CREATE = 1;
    final IBinder binder = new IBinder();
    final CountDownLatch unbound = new CountDownLatch(1);
    String mode = "connected"; volatile ServiceConnection delayed;
    String getPackageName() { return "test"; }
    ActivityManager getSystemService(Class<ActivityManager> cls) { return new ActivityManager(binder); }
    boolean bindService(Intent i, ServiceConnection c, int flags) {
        if (mode.equals("refused")) return false;
        if (mode.equals("delayed")) { delayed = c; return true; }
        Looper.main.execute(() -> {
            if (mode.equals("null")) c.onNullBinding(new ComponentName());
            else c.onServiceConnected(new ComponentName(), binder);
        });
        return true;
    }
    void unbindService(ServiceConnection c) {
        unbound.countDown();
        if (mode.equals("refused")) throw new IllegalArgumentException("never bound");
    }
}
class ActivityManager {
    static class RunningAppProcessInfo {
        String processName = "test:gpu_prepare"; int uid = 7, pid;
    }
    final IBinder binder;
    ActivityManager(IBinder binder) { this.binder = binder; }
    List<RunningAppProcessInfo> getRunningAppProcesses() {
        RunningAppProcessInfo p = new RunningAppProcessInfo();
        p.pid = System.identityHashCode(binder);
        TestProcess.workers.put(p.pid, binder);
        return List.of(p);
    }
}
class TestProcess {
    static final Map<Integer, IBinder> workers = new ConcurrentHashMap<>();
    static int myUid() { return 7; }
    static boolean confirmKill = true;
    static int kills;
    static void killProcess(int pid) { kills++; if (confirmKill) workers.get(pid).die(); }
}
class Job {
    String titleId() { return "0400000000000000"; }
    File pack() { return new File("pack"); }
    File dir() { return new File("job"); }
    static void deleteTree(File f) { f.delete(); }
}

public class GpuPrepareService {
METHOD
    static void check(boolean b, String message) { if (!b) throw new AssertionError(message); }
    static void await(CountDownLatch l) throws Exception { check(l.await(3, TimeUnit.SECONDS), "callback did not arrive"); }
    static FutureTask<Result> start(Context c, AtomicBoolean cancel) {
        FutureTask<Result> f = new FutureTask<>(() -> run(c, new Job(), cancel::get));
        new Thread(f).start(); return f;
    }
    public static void main(String[] args) throws Exception {
        Context c = new Context(); AtomicBoolean cancel = new AtomicBoolean();
        FutureTask<Result> f = start(c, cancel);
        await(c.binder.requested); c.binder.finish("complete"); await(c.binder.stop); await(c.unbound);
        check(!f.isDone(), "reply exposed completion before compiler exit");
        c.binder.die(); Result r = f.get(3, TimeUnit.SECONDS);
        check(r.complete && !r.cancelled && r.message.equals("compiled"), "lost successful reply");

        c = new Context(); cancel = new AtomicBoolean(); f = start(c, cancel);
        await(c.binder.requested); cancel.set(true); await(c.binder.stop); await(c.unbound);
        check(!f.isDone(), "cancel exposed completion before compiler exit");
        cancel.set(false); c.binder.die(); r = f.get(3, TimeUnit.SECONDS);
        check(r.cancelled, "forgot cancellation when policy cleared");

        for (String mode : new String[]{"busy", "failed", "again"}) {
            c = new Context(); f = start(c, new AtomicBoolean());
            await(c.binder.requested); c.binder.finish(mode); await(c.unbound);
            c.binder.die(); r = f.get(3, TimeUnit.SECONDS);
            check(!r.complete && r.cancelled == mode.equals("busy"), "wrong resume/failure semantics for " + mode);
            check(r.again == mode.equals("again"), "lost retry policy for " + mode);
        }
        c = new Context(); f = start(c, new AtomicBoolean());
        await(c.binder.requested); c.binder.die();
        r = f.get(3, TimeUnit.SECONDS);
        check(!r.cancelled && !r.complete && r.again, "compiler death must retry the pass");
        check(r.message.contains("process exited before returning a result"), "missing compiler exit reason");
        check(r.message.contains(new File("job/logs/gpu.log").getPath()), "missing GPU log path");
        await(c.unbound);
        for (String mode : new String[]{"null", "refused"}) {
            c = new Context(); c.mode = mode; f = start(c, new AtomicBoolean());
            r = f.get(3, TimeUnit.SECONDS); await(c.unbound);
            String reason = mode.equals("null") ? "empty binding" : "could not bind";
            check(!r.again && r.message.contains(reason), "wrong failure reason for " + mode);
        }
        c = new Context(); c.mode="delayed"; cancel=new AtomicBoolean(); f=start(c,cancel);
        while (c.delayed == null) Thread.sleep(2);
        cancel.set(true); await(c.unbound); check(f.get(3, TimeUnit.SECONDS).cancelled, "cancel while binding");
        c.delayed.onServiceConnected(new ComponentName(), c.binder);
        check(c.binder.requested.getCount()==1, "late service connection started a cancelled compiler");
        c = new Context(); f = start(c, new AtomicBoolean(true));
        check(f.get(3, TimeUnit.SECONDS).cancelled, "pre-cancel must stop before binding");
        check(c.unbound.getCount() == 1, "pre-cancel unexpectedly bound");
        System.out.println("ok: completion, cancellation, policy clear, crash, null/refused binding, pre-cancel");
    }
}
'''

def client_source(service):
    method = service[service.index('    static final int STOP'):service.rfind('}')]
    return method.replace('android.app.ActivityManager', 'ActivityManager').replace('android.os.Process', 'TestProcess')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class GpuPrepareClient(unittest.TestCase):
    def test_lifecycle(self):
        service = SERVICE.read_text()
        method = service[service.index('    static void reapCaptureTemps'):service.index('    @Override public IBinder')] + client_source(service)
        with tempfile.TemporaryDirectory() as d:
            java = Path(d) / 'GpuPrepareService.java'
            java.write_text(HARNESS.replace('METHOD', method))
            subprocess.run(['javac', '-d', d, str(java)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'GpuPrepareService'], capture_output=True, text=True, timeout=15)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('ok:', r.stdout)

    def test_job_publication_pause_retry_and_native_failure(self):
        """Run the production worker loop and the launcher's readiness predicate with controlled job and compiler outcomes."""
        java = SERVICE.parent
        worker = (java / 'PackService.java').read_text()
        finish = worker[worker.index('    private boolean finishGpu('):worker.index('    /**', worker.index('    private boolean finishGpu('))]
        panel = (java / 'Ondevice.java').read_text()
        ready = panel[panel.index('        boolean ready(Job j)'):panel.index('        /**', panel.index('        boolean ready(Job j)'))]
        job = (java / 'Job.java').read_text()
        phase = next(line for line in job.splitlines() if 'synchronized boolean gpuPhase()' in line)
        eligibility = job[job.index('    synchronized boolean interruptedGpuPass()'):job.index('    synchronized void startGpuRecheck()')]
        restart = worker[worker.index('    private int restartMode()'):worker.index('    @Override public void onTimeout(', worker.index('    private int restartMode()'))]
        accept = worker[worker.index('    private boolean acceptGpuRecheck'):worker.index('    private void work()')]
        recheck = worker[worker.index('    private void runGpuRecheck'):worker.index('    /** Only an acknowledged')]
        self.assertIn('if (missing == null) runGpuRecheck(j);\n                return;', worker)
        self.assertIn('gpuRecheckOnly = receiptOnly || j.gpuRecheck()', worker)
        main = (REPO / 'android/app/src/main/java/dev/nxnative/android/MainActivity.java').read_text()
        self.assertIn('Ondevice.gpuRecheck(this, g)', main)
        self.assertIn('Ondevice.queueGpuRecheck(this, gpu)', main)
        self.assertNotIn('needsPublishedGpuPass', panel[panel.index('void tick()'):panel.index('void load()')])
        fixture = r"""
import java.io.File;
import java.io.IOException;
import java.util.function.BooleanSupplier;
public class Handoff {
    String stopReason, autoReason;
    static final int START_STICKY=1, START_NOT_STICKY=2;
    Job job; boolean gpuRecheckOnly;
    Object lock = new Object();
    Wake wake = new Wake();
    File getNoBackupFilesDir() { return new File("."); }
    String getString(int id) { return Integer.toString(id); }
    boolean waitWhileAuto(Job j) { return stopReason == null; }
    void save(Job j, boolean send) {}
    void stepLog(Job j, String s) {}
    static class R { static class string { static int prepare_gpu_wait_game=1, prepare_gpu=2, prepare_gpu_failed=3; } }
    static class Wake { boolean isHeld() { return true; } void release() {} void acquire(long ms) {} }
    static class GpuCacheLease {
        static File scope(File parent, String id, String key) { return parent; }
        static boolean playRequested(File scope) { return false; }
    }
    static class PrepareText { static String FIX_RETRY="retry"; static class Failure { Failure(String message, String detail, String fix) {} } }
    static class Job {
        String stage="running"; boolean generated=true, fresh=true, packOk=true, completed, shaders=true;
        boolean recheck, receiptCurrent, userPaused; String why="";
        File file = new File("j");
        static Job other;
        static File remembered(Handoff h) { return other == null ? null : other.file; }
        static Job read(File f) throws IOException { return other; }
        File dump() { return file; }
        boolean gpuRecheck() { return recheck; }
        boolean gpuUserPaused() { return userPaused; }
        void startGpuRecheck() { stage="running"; recheck=true; }
        void deferGpuForPlay() { state("paused","game",null); }
        String reason() { return why; }
        boolean needsPublishedGpuPass(Handoff c) { return shaders && fresh && packOk && !receiptCurrent; }
        boolean gpuCompleteFor(Handoff c) { return receiptCurrent; }
        boolean preparesGpu() { return shaders; }
        int nextStep=-1;
        int next() { return nextStep; } String state() { return stage; }
        boolean publishedPack() { return packOk; } boolean apkChanged() { return !fresh; }
        String buildKey() { return generated ? "key" : null; } String titleId() { return "id"; } int program() { return 0; }
        void finishGpu() { completed=true; recheck=false; }
        void stepNote(String step, String text) { if (!"pack".equals(step)) throw new AssertionError(step); }
        void state(String s, String reason, String error) { stage=s; why=reason; }
        void fail(PrepareText.Failure f) { stage="failed"; }
        PHASE
        ELIGIBILITY
    }
    static class Ondevice { static boolean game; static boolean gameRunning(Handoff h) { return game; } }
    static class DumpLayout {
        static class Found { String error, titleId="id"; JobProfile profile=new JobProfile(); }
        static class JobProfile { String buildKey="key"; }
        static Found now=new Found(); static Found find(File f) { return now; } static Found find(File f, boolean anyBuild, int program) { return now; }
    }
    static class GpuPrepareService {
        static class Result { boolean complete, cancelled, again; String message="test result"; }
        static String mode; static int calls;
        static Result run(Handoff h, Job j, BooleanSupplier interrupted) {
            calls++; Result r=new Result();
            switch(mode) {
                case "stop": h.stopReason="user"; r.cancelled=interrupted.getAsBoolean(); break;
                case "busy": mode="succeed"; r.cancelled=true; break;
                case "play": Ondevice.game=true; r.cancelled=interrupted.getAsBoolean(); break;
                case "succeed": r.complete=true; break;
                case "partial": break;
                case "dies": r.again=true; break;
                case "dies once": mode="succeed"; r.again=true; break;
                default: throw new AssertionError(mode);
            }
            return r;
        }
    }
    FINISH
    READY
    ACCEPT
    RECHECK
    RESTART
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] args) throws Exception {
        Handoff service = new Handoff(); Job j = new Job();
        j.nextStep=4; check(!service.ready(j)); j.nextStep=-1; check(service.ready(j));
        j.packOk=false; check(!service.ready(j)); j.packOk=true;
        j.fresh=false; check(!service.ready(j)); j.fresh=true;
        j.generated=false; check(service.ready(j));
        j.shaders=false; check(!service.ready(j)); j.shaders=true; j.generated=true;
        GpuPrepareService.mode="stop";
        check(!service.finishGpu(j) && j.state().equals("paused") && !j.completed && service.ready(j));
        service.stopReason=null; j.stage="running"; GpuPrepareService.mode="partial";
        check(!service.finishGpu(j) && j.state().equals("failed") && !j.completed && service.ready(j));
        j.stage="running"; GpuPrepareService.mode="busy";
        check(service.finishGpu(j) && j.completed && GpuPrepareService.calls==4);
        // a compile that ends the process (issue 28): the next process goes on, and a driver that ends every one fails the job after GPU_AGAIN more
        j = new Job(); j.stage="running"; GpuPrepareService.mode="dies once"; GpuPrepareService.calls=0;
        check(service.finishGpu(j) && j.completed && GpuPrepareService.calls==2);
        j = new Job(); j.stage="running"; GpuPrepareService.mode="dies"; GpuPrepareService.calls=0;
        check(!service.finishGpu(j) && j.state().equals("failed") && !j.completed && GpuPrepareService.calls==1+GPU_AGAIN);
        GpuPrepareService.calls=4;
        j = new Job(); j.stage="done"; check(service.acceptGpuRecheck(j));
        Ondevice.game=true; check(!service.acceptGpuRecheck(j) && service.gameNeedsGpu(j, j.file));
        j.recheck=true; check(service.gameNeedsGpu(j, j.file)); j.recheck=false; Ondevice.game=false;
        Job.other = new Job(); Job.other.file = File.createTempFile("other", ".job"); Job.other.file.deleteOnExit();
        for (String state : new String[]{"pending","running","paused","failed"}) {
            Job.other.stage=state; check(!service.acceptGpuRecheck(j));
        }
        Job.other.stage="done"; check(service.acceptGpuRecheck(j)); Job.other=null;
        j.stage="paused"; check(!service.acceptGpuRecheck(j)); j.stage="done";
        j.receiptCurrent=true; check(!service.acceptGpuRecheck(j)); service.runGpuRecheck(j);
        check(!j.completed && GpuPrepareService.calls==4); j.receiptCurrent=false;
        DumpLayout.now.profile.buildKey="different"; service.runGpuRecheck(j);
        check(!j.completed && GpuPrepareService.calls==4); DumpLayout.now.profile.buildKey="key";
        j.packOk=false; service.runGpuRecheck(j); check(!j.completed); j.packOk=true;
        GpuPrepareService.mode="partial"; service.runGpuRecheck(j);
        check(j.recheck && !j.completed && j.stage.equals("failed"));
        GpuPrepareService.mode="succeed"; service.runGpuRecheck(j);
        check(j.completed && !j.recheck && j.stage.equals("done") && GpuPrepareService.calls==6);
        j=new Job(); j.generated=false; j.stage="done"; service.runGpuRecheck(j);
        check(j.completed && j.stage.equals("done") && GpuPrepareService.calls==7);
        for (boolean automatic : new boolean[]{false,true}) {
            j=service.job=new Job(); j.recheck=automatic; service.gpuRecheckOnly=automatic;
            check(service.restartMode()==START_NOT_STICKY);
            int before=GpuPrepareService.calls; GpuPrepareService.mode="play";
            check(!service.finishGpu(j) && "paused".equals(j.state()) && "game".equals(j.reason()));
            check(j.interruptedGpuPass() && !j.completed && GpuPrepareService.calls==before+1);
            check(!service.acceptGpuRecheck(j)); Ondevice.game=false; check(service.acceptGpuRecheck(j));
            j.state("paused","user",null); check(!j.interruptedGpuPass() && !service.acceptGpuRecheck(j));
            j.userPaused=true; j.state("running",null,null); check(!service.acceptGpuRecheck(j));
            j.userPaused=false;
            j.state("running",null,null); check(service.acceptGpuRecheck(j));
        }
        service.gpuRecheckOnly=false; j.nextStep=3; check(service.restartMode()==START_STICKY && !j.interruptedGpuPass());
        j=new Job(); j.recheck=true; j.receiptCurrent=true; service.runGpuRecheck(j);
        check(j.completed && j.stage.equals("done") && GpuPrepareService.calls==9);
    }
}
"""
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Handoff.java'
            src.write_text(fixture.replace('PHASE', phase).replace('FINISH', finish).replace('READY', ready)
                           .replace('ACCEPT', accept).replace('RECHECK', recheck).replace('RESTART', restart)
                           .replace('ELIGIBILITY', eligibility.replace('Context c', 'Handoff c')))
            subprocess.run(['javac', '-d', d, str(src)], check=True)
            subprocess.run(['java', '-cp', d, 'Handoff'], check=True, timeout=5)

    def test_home_queue_respects_other_work_and_permissions(self):
        panel = (SERVICE.parent / 'Ondevice.java').read_text()
        methods = panel[panel.index('    static Job gpuRecheck'):panel.index("    /** The shader update job of this game's card")]
        drain = panel[panel.index('        void drainGpuQueue()'):panel.index('        void load()', panel.index('        void drainGpuQueue()'))]
        resume = panel[panel.index('        void resume()'):panel.index('        void pause()')]
        polling = panel[panel.index('        private final Runnable poll ='):panel.index('        void refreshQueue()')]
        playing = panel[panel.index('    static boolean gameRunning(Context c)'):panel.index('    /** Whether a job (any game')]
        job_src = (SERVICE.parent / 'Job.java').read_text()
        receipts = job_src[job_src.index('    boolean needsPublishedGpuPass'):job_src.index('    synchronized boolean gpuComplete()')]
        eligible = job_src[job_src.index('    synchronized boolean interruptedGpuPass()'):job_src.index('    synchronized void startGpuRecheck()')]
        phase = next(line for line in job_src.splitlines() if 'synchronized boolean gpuPhase()' in line)
        # Replace only the Android framework types, keeping the tile discovery and queue implementation intact.
        code = r'''
import java.io.*;
import java.util.*;
class ActivityManager {
    static class RunningAppProcessInfo {
        int pid; String processName="example:game";
    }
    static RunningAppProcessInfo process=new RunningAppProcessInfo();
    List<RunningAppProcessInfo> getRunningAppProcesses() { return process.pid>0 ? List.of(process) : List.of(); }
}
class Context {
    static int BIND_AUTO_CREATE=1; static String ACTIVITY_SERVICE="activity";
    Object getSystemService(String name) { return new ActivityManager(); }
    String getPackageName() { return "example"; }
}
class Home {
    static class MainActivity extends Context {
        boolean home=true; int starts; Intent intent;
        boolean homeForeground() { return home; }
        void startForegroundService(Intent i) { starts++; intent=i; }
        boolean bindService(Intent i, Home p, int flags) { return true; }
    }
    static class ResultReceiver { ResultReceiver(Object h) {} protected void onReceiveResult(int v, Bundle b) {} }
    static class Bundle {}
    static class Intent {
        String action; ResultReceiver reply; Intent(Context c, Class<?> cls) {}
        Intent setAction(String a) { action=a; return this; }
        Intent putExtra(String s, Object v) { if (v instanceof ResultReceiver) reply=(ResultReceiver)v; return this; }
    }
    static class PackService { static String ACTION_GPU_RECHECK="gpu", EXTRA_JOB="job", EXTRA_RECHECK_REPLY="reply"; }
    static class Environment { static boolean manager; static boolean isExternalStorageManager() { return manager; } }
    static class CopyPlan { static boolean inApp(File root, String s) { return new File(s).getParentFile().equals(root); } }
    static class AppStorage { static File dir; static File root(Context c) { return dir; } }
    static class Game { String titleId="title", gameDir, packDir; }
    static class DumpCheck { static File work; static File workOf(File d, String t) { return work; } }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    static class ExitWatch {
        static Map<String,String> run=new HashMap<>();
        static Map<String,String> read(Context c) { return run; }
    }
    static class ComputeProgress {
        static ComputeProgress v2=new ComputeProgress(); int done=50,total=100;
        static ComputeProgress forBuild(Context c, String title, String key) { return v2; }
    }
    static class Job {
        File file, dump, pack; String state="done", reason=""; boolean savedComplete=true, userPause;
        String state() { return state; } String titleId() { return "title"; }
        File dump() { return dump; } File pack() { return pack; }
        static File fileOf(File w) { return new File(w, "job.json"); }
        static Job saved; static int reads;
        static Job read(File f) throws IOException { assert saved.file.equals(f); reads++; return saved; }
        String reason() { return reason; } String buildKey() { return null; }
        boolean gpuUserPaused() { return userPause; } boolean gpuComplete() { return savedComplete; }
        boolean preparesGpu() { return true; } boolean apkChanged() { return false; }
        boolean publishedPack() { return true; } int next() { return -1; }
        PHASE
        RECEIPTS
        ELIGIBLE
    }
    static class SystemClock { static long elapsedRealtime() { return 1; } }
    static class PackUi { static boolean busy(String id) { return false; } }
    static class GameCopy { static boolean running() { return false; } }
    static class Log { static void i(String tag, String s) {} }
    static Home panel;
    MainActivity a=new MainActivity(); Timer h=new Timer(); Job job; File gpuSent, silentGpu;
    Map<File, Job> gpuQueue=new LinkedHashMap<>();
    boolean resumed=true, bound, running, inList=true;
    long sampleNotBefore, resumedAt;
    boolean alive() { return running; } boolean sampleAny() { return false; }
    boolean listed(Job j) { return inList; }
    static class Timer {
        Runnable due;
        boolean hasCallbacks(Runnable r) { return due==r; }
        void postDelayed(Runnable r, long delay) { assert due==null && delay==1000; due=r; }
        void fire() { Runnable r=due; due=null; r.run(); }
    }
    Object service; boolean jobAlive;
    static class View { static final int VISIBLE=0; int visibility=1; int getVisibility() { return visibility; } }
    View view=new View(), queueButton=new View();
    void collectCompleted() {} void refreshQueue() {} void load() { job=Job.saved; } void show() {}
    POLLING
    RESUME
    PLAYING
    METHODS
    DRAIN
    public static void main(String[] args) throws Exception {
        Home p=panel=new Home(); File root=new File(args[0]); AppStorage.dir=root;
        p.tick(); assert p.h.due==null;  // no recurring disk reads on an empty launcher
        p.jobAlive=true; p.tick(); assert p.h.due!=null;
        p.jobAlive=false; p.h.fire(); assert p.h.due==null;
        Game g=new Game(); Job j=Job.saved=new Job(); DumpCheck.work=new File(root, "generated-build");
        assert DumpCheck.work.mkdir(); j.file=Job.fileOf(DumpCheck.work); assert j.file.createNewFile();
        j.dump=new File(root,"dump"); j.pack=new File(root,"pack"); g.gameDir=j.dump.getPath(); g.packDir=j.pack.getPath();
        assert gpuRecheck(p.a,g)==j;
        ComputeProgress.v2.done=100; assert gpuRecheck(p.a,g)==null; ComputeProgress.v2.done=50;
        j.state="paused"; assert gpuRecheck(p.a,g)==null; j.state="done";
        g.packDir=new File(root,"other").getPath(); assert gpuRecheck(p.a,g)==null; g.packDir=j.pack.getPath();
        int reads=Job.reads; g.gameDir="/external/game"; assert gpuRecheck(p.a,g)==null && Job.reads==reads;
        g.gameDir=j.dump.getPath(); queueGpuRecheck(p.a,j); queueGpuRecheck(p.a,j); assert p.gpuQueue.size()==1;
        assert p.h.due!=null;  // a new request wakes the idle launcher once
        p.job=new Job(); p.job.state="paused"; p.drainGpuQueue(); p.job=null;
        ActivityManager.process.pid=100; ExitWatch.run.put("pid","100"); ExitWatch.run.put("state","running");
        p.drainGpuQueue(); ActivityManager.process.pid=0; p.running=true; p.drainGpuQueue(); p.running=false;
        p.a.home=false; p.drainGpuQueue(); p.a.home=true; p.sampleNotBefore=2; p.drainGpuQueue(); p.sampleNotBefore=0;
        assert p.gpuQueue.size()==1 && p.a.starts==0 && Job.reads==reads;
        p.drainGpuQueue(); assert p.a.starts==1 && p.gpuSent.equals(j.file) && p.a.intent.action.equals("gpu");
        queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.gpuQueue.isEmpty() && p.a.starts==1;
        p.a.intent.reply.onReceiveResult(0,null); assert p.gpuSent==null;
        j.dump=new File("/external/game"); queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==1;
        Environment.manager=true; p.inList=false; queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==1;
        p.inList=true; p.job=j; j.state="paused"; j.reason="game";
        queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==2;
        for (int n=0;n<60;n++) p.drainGpuQueue();
        assert Job.reads==reads;
        // Android killed both the game and Home. The lower-screen Activity gets a replacement process,
        // briefly finishes, and leaves it cached. The new Home has only the persisted job and run record.
        j.dump=new File(root,"dump"); g.gameDir=j.dump.getPath();
        for (boolean oldComplete : new boolean[]{true,false}) {
            j.savedComplete=oldComplete;
            p=panel=new Home(); p.resumed=false; p.resume();
            assert p.job.interruptedGpuPass() && gpuRecheck(p.a,g)==j;
            assert p.gpuQueue.get(j.file)==j;
            ActivityManager.process.pid=100; p.drainGpuQueue(); assert p.a.starts==0;
            ActivityManager.process.pid=101; p.drainGpuQueue(); assert p.a.starts==1;
        }
        p=panel=new Home(); p.job=j; j.userPause=true; assert gpuRecheck(p.a,g)==null;
        ExitWatch.run.put("pid","101"); ExitWatch.run.put("state","native"); assert !gameRunning(p.a);
        ExitWatch.run.put("state","running"); assert gameRunning(p.a);
        ActivityManager.process.processName="other:game"; assert !gameRunning(p.a);
    }
}'''
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Home.java'
            src.write_text(code.replace('METHODS', methods).replace('DRAIN', drain)
                           .replace('RESUME', resume).replace('POLLING', polling)
                           .replace('PLAYING', playing).replace('PHASE', phase).replace('RECEIPTS', receipts).replace('ELIGIBLE', eligible)
                           .replace('android.os.', '').replace('android.app.ActivityManager', 'ActivityManager').replace('android.util.Log', 'Log'))
            subprocess.run(['javac', '-d', d, str(src)], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'Home', d], check=True)

    def test_compute_progress_is_the_saved_percentage(self):
        src = REPO / 'android/app/src/main/java/dev/nxnative/android/ComputeProgress.java'
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / 'Context.java').write_text(
                'package android.content; public class Context {public java.io.File getExternalFilesDir(String s){return null;}}')
            (root / 'ProgressTest.java').write_text('''package dev.nxnative.android;
import java.io.File;
import java.nio.file.Files;
import android.content.Context;
class Prefs {
    static String driverChoice(Context c, String t) { return "driver"; }
    static boolean fp16(Context c, String t) { return false; }
}
class GpuCacheLease { static File cacheDirectory(File r, String t, String b) { return r; } }
class R { static class string { static int compute_checkpoint, compute_empty; } }
class Tx { static String s(int id, Object... args) { return java.util.Arrays.toString(args); } }
class ProgressTest {
    public static void main(String[] args) throws Exception {
        java.util.Locale.setDefault(java.util.Locale.US);
        File file = new File(args[0], "cursor");
        assert ComputeProgress.read(file) == null;
        String stamp = "1 1234567890abcdef ";
        for (String bad : new String[]{"", "2 1234567890abcdef 1 2 0", stamp+"2 1 0", stamp+"1 2 2", stamp+"1 0 0"}) {
            Files.writeString(file.toPath(), bad);
            assert ComputeProgress.read(file) == null;
        }
        Files.writeString(file.toPath(), stamp+"0 0 0");
        assert ComputeProgress.read(file).percent().equals("100%");
        Files.writeString(file.toPath(), stamp+"2900 8092 0");
        assert ComputeProgress.read(file).detail().equals("[35%, 2,900, 8,092]");
        Files.writeString(file.toPath(), stamp+"8091 8092 0");
        assert ComputeProgress.read(file).percent().equals("99%");
        Files.writeString(file.toPath(), stamp+"8092 8092 0");
        assert ComputeProgress.read(file).percent().equals("100%");
        File cache = new File(args[0]);
        String oldName = "compute-" + java.util.UUID.nameUUIDFromBytes(
                ("driver" + (char)10 + "false").getBytes(java.nio.charset.StandardCharsets.UTF_8)) + ".progress";
        Files.writeString(new File(cache, oldName).toPath(), stamp+"8092 8092 0");
        Context context = new Context() { public File getExternalFilesDir(String unused) { return cache; } };
        assert ComputeProgress.forBuild(context, "title", null) == null;
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"100 8092 0");
        assert ComputeProgress.forBuild(context, "title", null).done == 100;
    }
}
''')
            subprocess.run(['javac', '-d', d, str(src), str(root / 'Context.java'), str(root / 'ProgressTest.java')], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.ProgressTest', d], check=True)

    def test_cross_process_game_priority(self):
        src = REPO / 'android/app/src/main/java/dev/nxnative/android'
        probe = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/GpuCacheLeaseJvmTest.java'
        with tempfile.TemporaryDirectory() as d, ExitStack() as processes:
            subprocess.run(['javac', '-d', d, str(src / 'SaveStore.java'), str(src / 'GpuCacheLease.java'), str(probe)], check=True)
            def receive(proc):
                self.assertTrue(select.select([proc.stdout], [], [], 5)[0], 'timed out waiting for lease holder')
                return proc.stdout.readline().strip()

            def start(build):
                proc = processes.enter_context(subprocess.Popen(
                    ['java', '-cp', d, 'dev.nxnative.android.GpuCacheLeaseJvmTest', d, build],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
                processes.callback(proc.kill)
                self.assertEqual(receive(proc), 'ready')
                return proc

            def ask(proc, command):
                proc.stdin.write(command + '\n')
                proc.stdin.flush()
                return receive(proc)

            worker, player, next_worker, other = [start(k) for k in ('a', 'a', 'a', 'b')]
            self.assertEqual(ask(worker, 'compile'), 'acquired')
            self.assertEqual(ask(player, 'play'), 'waiting')
            self.assertEqual(ask(worker, 'priority'), 'play')
            self.assertEqual(ask(next_worker, 'compile'), 'waiting')
            self.assertEqual(ask(other, 'compile'), 'acquired', 'a separate build must remain independent')
            packaged_worker, packaged_player = start(''), start('')
            self.assertEqual(ask(packaged_worker, 'compile'), 'acquired')
            self.assertEqual(ask(packaged_player, 'play'), 'waiting')
            packaged_worker.kill()
            packaged_worker.wait(timeout=5)
            self.assertEqual(ask(packaged_player, 'play'), 'acquired')
            worker.kill()
            worker.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'compile'), 'waiting', 'compiler jumped ahead of the waiting game')
            self.assertEqual(ask(player, 'play'), 'acquired')
            self.assertEqual(ask(next_worker, 'compile'), 'waiting')
            player.kill()
            player.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'priority'), 'none', 'game death left a stale reservation')
            self.assertEqual(ask(next_worker, 'compile'), 'acquired', 'import did not regain the cache')
            waiting = start('a')
            self.assertEqual(ask(waiting, 'play'), 'waiting')
            waiting.kill()
            waiting.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'priority'), 'none', 'abandoning Play must clear the preemption request')


if __name__ == '__main__':
    unittest.main()
