"""Thor title defaults, explicit choices, and first-import driver installation."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
JAVA = ROOT / 'android/app/src/main/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('java') and shutil.which('javac'), 'JDK required')
class KirbyDefaults(unittest.TestCase):
    def test_driver_scope_and_user_choices(self):
        thor = (JAVA / 'ThorProfile.java').read_text()
        up = (JAVA / 'GameUpscaler.java').read_text()
        mode = up[up.index('    static int mode(Context c, String titleId)'):up.index('    static void mode(Context c, String titleId')]
        src = thor[thor.index('import java.io.File;'):] + '''
class Log { static void w(String t, String m, Throwable e) {} }
class Context {
    File dir = new File(".");
    File getFilesDir() { return dir; }
    Context getAssets() { return this; }
    InputStream open(String ignored) { return new java.io.ByteArrayInputStream(new byte[0]); }
}
class R { static class string { static final int thor_driver_default = 1, thor_driver_oq = 2; } }
class Tx { static String s(int id) { return "label" + id; } }
class BuildConfig { static boolean NX_FSR4 = false, NX_THOR_DRIVER = true, NX_THOR_DRIVER_OQ = true, NX_THOR_DRIVER_R3 = true; static int VERSION_CODE = 391; }
class DriverZip { static void deleteTree(File f) { File[] l = f.listFiles(); if (l != null) for (File x : l) deleteTree(x); f.delete(); } }
class Prefs extends java.util.HashMap<String,Object> {
    static Prefs in = new Prefs();
    static Prefs of(Context c) { return in; }
    boolean contains(String s) { return containsKey(s); }
    String getString(String k, String d) { return (String) getOrDefault(k,d); }
    int getInt(String k, int d) { return (Integer) getOrDefault(k,d); }
    java.util.Map<String,?> getAll() { return this; }
    static String gameKey(String k,String title) { return k+title; }
    static String driverChoice(Context c, String id) { return GpuDriver.driver; }
    static String rec(Context c,String id,String k) { return "040077201BE50000".equals(id) ? "bilinear" : null; }   // game.tsv recommend row on the Adreno 740
    static boolean dlssGame(String id) { return false; }
}
class GpuDriver {
    static String driver = ThorProfile.DRIVER, selected = null;
    static int installs;
    static File root(Context c) { return c.dir; }
    static String choice(Context c,String id) { return selected; }
    static void install(Context c, InputStream in, String name) throws IOException {
        installs++;
        File d = new File(root(c),name); d.mkdir();
        new File(d, "meta.json").createNewFile();
        new File(d, "libvulkan_freedreno.so").createNewFile();
    }
}
class Recommend {
    static final String[] UPSCALERS = {"off","bilinear"};
    static final String UPSCALER = "";
    static int index(String[] l,String v) { return java.util.Arrays.asList(l).indexOf(v); }
}
class Fixture {
    static final int MODE_BILINEAR = 1;
    static final String[] MODES = new String[5];
    static final int[] NDSR = {3, 1, 2, 0, 4, 5};
    static int mode(Context c) { return Prefs.of(c).getInt("ndsr_choice2",4); }
''' + mode + '''
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] args) throws Exception {
        Context c = new Context();
        String k = "040077201BE50000", o = "0400486024DEC000";
        File kgsl = new File(c.dir, "kgsl-3d0"); kgsl.createNewFile(); ThorProfile.kgsl = kgsl.getPath();   // an Adreno phone
        GpuDriver.selected = "system"; ThorProfile.ensureDriver(c,k); check(GpuDriver.installs==0);
        GpuDriver.selected = null; Prefs.in.put("gpu_driver",0); ThorProfile.ensureDriver(c,k); check(GpuDriver.installs==1);   // a main-screen pick (a driver install sets one) keeps the game's default
        Prefs.in.clear();
        ThorProfile.ensureDriver(c,k); check(GpuDriver.installs==1);
        check(new File(c.dir, ThorProfile.R3).isDirectory() && ThorProfile.driverFor(k).equals(ThorProfile.R3) && ThorProfile.driverFor(o).equals(ThorProfile.DRIVER));   // Kirby starts on r3, Ocarina on the default
        for (String old : new String[] {"old_bundled", "old_picked", "by_hand"}) {   // builds of an older APK (our stamp), one of them picked, and one the player installed
            new File(c.dir, old).mkdir(); if (!old.equals("by_hand")) new File(new File(c.dir, old), ".bundled").createNewFile();
        }
        Prefs.in.put("gpu_driver0100", "old_picked");
        ThorProfile.ensureBundled(c); ThorProfile.ensureBundled(c); check(GpuDriver.installs==3 && new File(c.dir, ThorProfile.DRIVER).isDirectory() && new File(c.dir, ThorProfile.OQ).isDirectory());   // the other builds beside it, once
        check(!new File(c.dir, "old_bundled").exists() && new File(c.dir, "old_picked").isDirectory() && new File(c.dir, "by_hand").isDirectory()); Prefs.in.clear();   // only the retired build nobody picked goes
        check(ThorProfile.bundledSelected(c,k) && ThorProfile.bundledSelected(c,o));
        Prefs.in.put("gpu_driver",0); check(ThorProfile.bundledSelected(c,k) && ThorProfile.bundledSelected(c,o)); Prefs.in.clear();
        check(mode(c,k)==1 && mode(c,o)==4);   // Kirby's recommended upscaler, Ocarina the global default
        Prefs.in.put("ndsr_choice2",2); check(mode(c,k)==1 && mode(c,o)==2);   // a recommendation beats the global pick
        Prefs.in.put("ndsr_choice2"+k,3); check(mode(c,k)==3);
        check("label1".equals(ThorProfile.label(ThorProfile.DRIVER)) && "label2".equals(ThorProfile.label(ThorProfile.OQ)) && ThorProfile.label(ThorProfile.R3) == null);   // r3 keeps its own name
        check(ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3") && !ThorProfile.bundledV3(c, ThorProfile.DRIVER, "2"));
        check(!ThorProfile.bundledV3(c, ThorProfile.OQ, "3"));
        check(!ThorProfile.staleBundled(c)); BuildConfig.VERSION_CODE = 392; check(ThorProfile.staleBundled(c));   // an update: the bundled builds are an older APK's
        check(!ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3"));
        check(ThorProfile.defaultRecommendation(c)==null);
        ThorProfile.ensureBundled(c); check(GpuDriver.installs==6 && !ThorProfile.staleBundled(c));   // all three installed again, once
        check(ThorProfile.bundledV3(c, ThorProfile.DRIVER, "3"));
        check(ThorProfile.mainDefault().equals(ThorProfile.DRIVER));   // every other game's, until the main screen has a pick (no gpu_model file: unreadable counts)
        check(ThorProfile.DRIVER.equals(ThorProfile.defaultRecommendation(c)));
        for (String choice : new String[] {"", "by_hand", ThorProfile.OQ}) {
            Prefs.in.put("gpu_driver",choice); check(ThorProfile.defaultRecommendation(c)==null);
        }
        Prefs.in.put("gpu_driver",ThorProfile.DRIVER); check(ThorProfile.DRIVER.equals(ThorProfile.defaultRecommendation(c)));
        Prefs.in.remove("gpu_driver");
        BuildConfig.NX_THOR_DRIVER = false; check(ThorProfile.defaultRecommendation(c)==null); BuildConfig.NX_THOR_DRIVER = true;
        File model = new File(c.dir, "gpu_model"); ThorProfile.gpuModel = model.getPath();
        for (String g : new String[] {"Adreno740v2", "Adreno610v1", "Adreno830v2", "Adreno 650"}) {   // any Adreno 6xx-8xx phone, whatever its model name: the same defaults
            java.nio.file.Files.write(model.toPath(), g.getBytes()); check(ThorProfile.bundledSelected(c,o) && ThorProfile.mainDefault().equals(ThorProfile.DRIVER));
            check(ThorProfile.DRIVER.equals(ThorProfile.defaultRecommendation(c)));
        }
        java.nio.file.Files.write(model.toPath(), "Adreno506v1".getBytes()); check(!ThorProfile.bundledSelected(c,o) && ThorProfile.mainDefault().isEmpty());   // no Turnip for a 5xx: the phone's own
        check(ThorProfile.defaultRecommendation(c)==null);
        java.nio.file.Files.write(model.toPath(), "garbage".getBytes()); check(ThorProfile.mainDefault().equals(ThorProfile.DRIVER)); model.delete();   // a name it cannot read counts
        File meta = new File(new File(c.dir, ThorProfile.OQ), "meta.json");
        meta.delete(); ThorProfile.ensureBundled(c); check(GpuDriver.installs==7);   // but the picker's builds, a removed one back
        new File(new File(c.dir, ThorProfile.DRIVER), "meta.json").delete();
        check(ThorProfile.defaultRecommendation(c)==null);
        kgsl.delete(); meta.delete(); ThorProfile.ensureBundled(c); check(GpuDriver.installs==7 && !ThorProfile.staleBundled(c));   // phones without an Adreno get none
    }
}'''
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'Fixture.java'
            file.write_text(src)
            subprocess.run(['javac', file], cwd=tmp, check=True)
            subprocess.run(['java', '-cp', tmp, 'Fixture'], cwd=tmp, check=True)

    def test_only_the_thor_lower_screen_moves_to_the_top(self):
        lower = (JAVA / 'ThorLowerScreen.java').read_text()
        names = lower[lower.index('    private static final String MODEL'):lower.index('    private static final String TOP')]
        rule = lower[lower.index('    static boolean lowerScreen('):lower.index('    private static boolean onLowerScreen(')]
        src = 'class Display { static final int DEFAULT_DISPLAY = 0; }\nclass Lower {\n' + names + rule + '''
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] args) {
        check(lowerScreen("AYN Thor", 4, "Screen-2"));
        check(!lowerScreen("AYN Thor", 0, "Screen-2"));
        check(!lowerScreen("AYN Thor", 5, "HDMI Screen"));
        check(!lowerScreen("Pixel 8", 4, "Screen-2"));
    }
}'''
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / 'Lower.java'
            file.write_text(src)
            subprocess.run(['javac', file], cwd=tmp, check=True)
            subprocess.run(['java', '-cp', tmp, 'Lower'], cwd=tmp, check=True)
