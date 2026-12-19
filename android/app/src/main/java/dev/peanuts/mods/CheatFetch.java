package dev.peanuts.mods;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * (350) Cheats downloaded for a game: the community databases are read for the game's title ID, and each build ID they have becomes an Atmosphère-layout file
 * (atmosphere/contents/&lt;TID&gt;/cheats/&lt;BID&gt;.txt) that CheatImport reads as a picked folder would be. CheatImport keeps the files of the game's own build (the one the
 * Cherry profile supports) and the rest as "for another version", so the version match is the import's usual one.
 * <ul>
 * <li>Built in: sthetix/nx-cheats-db and HamletDuFromage/switch-cheats-db (cheats/, cheats_gfx/ and cheats_gbatemp/: &lt;TID&gt;.json, build ID → cheat name → cheat text).
 *     Updated daily; Switch 1 only for now (no 04... title IDs in them as of 2026-12).</li>
 * <li>More sources (Switch 2 cheats as they appear): the lines of {@link #EXTRA}, a TSV kept beside the driver list: kind (json: the format above; txt: one file a build,
 *     {bid} in the URL), name, URL with {tid} (and {bid}). Read when it exists; a missing list or source is skipped.</li>
 * </ul>
 * No Android classes but org.json (on the device); runs on a worker thread.
 */
public final class CheatFetch {
    private CheatFetch() {}

    static final String WIDE = "https://raw.githubusercontent.com/sthetix/nx-cheats-db/main/", DB = "https://raw.githubusercontent.com/HamletDuFromage/switch-cheats-db/master/";
    /** The same format in both. The first one also has the cheats of sites the second does not read, so many more builds (2026-12-19: of this app's 357 games, 157 have cheats
     *  for the build the app plays, against 96 in the second alone; Breath of the Wild 1.9.0 and Tears of the Kingdom 1.4.3 only there) */
    static final String[][] BUILT_IN = {
            {"json", "nx-cheats-db", WIDE + "cheats/{tid}.json"},
            {"json", "nx-cheats-db (60 fps, resolution, graphics)", WIDE + "cheats_gfx/{tid}.json"},
            {"json", "nx-cheats-db (GBAtemp)", WIDE + "cheats_gbatemp/{tid}.json"},
            {"json", "switch-cheats-db", DB + "cheats/{tid}.json"},
            {"json", "switch-cheats-db (60 fps, resolution, graphics)", DB + "cheats_gfx/{tid}.json"},
            {"json", "switch-cheats-db (GBAtemp)", DB + "cheats_gbatemp/{tid}.json"},
    };
    /** The project's list of further sources (kind, name, URL): absent until published; then Switch 2 sources are added there without a new build */
    public static final String EXTRA = "https://raw.githubusercontent.com/skoghostz/cherry-native/main/catalog/cheat_sources.tsv";
    static final int MAX = 16 << 20;

    /** What the download found: files in Atmosphère layout (for CheatImport.read) and the sources that had any */
    public static final class Got {
        public final List<CheatImport.In> in = new ArrayList<>();
        public final List<String> paths = new ArrayList<>();
        public final List<String> sources = new ArrayList<>();
        public boolean offline;   // no source answered at all (a source without the game answers 404)
    }

    /** Reads every source for the title; builds: the builds the profile supports (a txt source is asked for these only) */
    public static Got fetch(String titleId, Set<String> builds) {
        String tid = titleId.toUpperCase(Locale.ROOT);
        List<String[]> src = new ArrayList<>();
        for (String[] s : BUILT_IN) src.add(s);
        try {
            for (String line : new String(get(EXTRA), StandardCharsets.UTF_8).split("\n")) {
                String[] f = line.trim().split("\t");
                if (f.length >= 3 && !f[0].startsWith("#") && (f[0].equals("json") || f[0].equals("txt"))) src.add(f);
            }
        } catch (IOException ignored) { /* no list yet */ }
        Map<String, Map<String, String>> byBuild = new LinkedHashMap<>();   // build → cheat name → text (first source wins a name)
        Got g = new Got();
        boolean answered = false;
        for (String[] s : src) {
            int before = count(byBuild);
            try {
                if (s[0].equals("json")) {
                    JSONObject o = new JSONObject(new String(get(s[2].replace("{tid}", tid)), StandardCharsets.UTF_8));
                    for (Iterator<String> it = o.keys(); it.hasNext(); ) {
                        String bid = it.next();
                        if (!bid.matches("[0-9A-Fa-f]{16}")) continue;   // "attribution" and others
                        JSONObject cheats = o.optJSONObject(bid);
                        if (cheats == null) continue;
                        Map<String, String> m = byBuild.computeIfAbsent(bid.toUpperCase(Locale.ROOT), k -> new LinkedHashMap<>());
                        for (Iterator<String> c = cheats.keys(); c.hasNext(); ) { String n = c.next(); String t = cheats.optString(n); if (!t.trim().isEmpty() && !m.containsValue(t)) m.putIfAbsent(n.trim(), t); }
                    }
                } else for (String b : builds) {
                    String bid = b.length() > 16 ? b.substring(0, 16) : b;
                    try {
                        String t = new String(get(s[2].replace("{tid}", tid).replace("{bid}", bid)), StandardCharsets.UTF_8);
                        byBuild.computeIfAbsent(bid.toUpperCase(Locale.ROOT), k -> new LinkedHashMap<>()).putIfAbsent("[" + s[1] + "]", t + "\n");
                    } catch (IOException ignored) { /* none for this build */ }
                }
                answered = true;
            } catch (IOException e) { answered |= e.getMessage() != null && e.getMessage().startsWith("HTTP ");   // not there for this game, or no connection
            } catch (org.json.JSONException | RuntimeException e) { answered = true; }
            if (count(byBuild) > before) g.sources.add(s[1]);
        }
        for (Map.Entry<String, Map<String, String>> e : byBuild.entrySet()) {
            StringBuilder sb = new StringBuilder();
            for (String v : e.getValue().values()) sb.append(v.endsWith("\n") ? v : v + "\n").append('\n');
            String path = "atmosphere/contents/" + tid + "/cheats/" + e.getKey() + ".txt";
            g.in.add(new CheatImport.In(path, sb.toString().getBytes(StandardCharsets.UTF_8)));
            g.paths.add(path);
        }
        g.offline = !answered;
        return g;
    }

    /** How far a download is (bytes so far); false stops it */
    public interface Step { boolean at(long n); }

    /** The player stopped the download */
    public static final class Stopped extends IOException { Stopped() { super("stopped"); } }

    /**
     * A mod's zip to a file (up to 2 GB). GameBanana's link leads to one of many mirrors, another one each time, and some of them do not answer or send a few KB a second
     * (seen 2026-12-19): the link is asked again, up to five times, when a mirror fails or stays under 24 KB/s for 15 s. The last try takes any speed.
     */
    public static void download(String url, java.io.File to, Step step) throws IOException {
        IOException last = null;
        for (int t = 0; t < 5; t++) {
            try { once(url, to, step, t < 4); return; } catch (Stopped e) { to.delete(); throw e; } catch (IOException e) { last = e; to.delete(); }
            if (!step.at(0)) throw new Stopped();
        }
        throw last;
    }

    private static void once(String url, java.io.File to, Step step, boolean picky) throws IOException {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(8000); c.setReadTimeout(picky ? 15000 : 60000); c.setInstanceFollowRedirects(true);
        c.setRequestProperty("User-Agent", "CherryNative");
        try {
            if (c.getResponseCode() != 200) throw new IOException("HTTP " + c.getResponseCode());
            long n = 0, want = c.getContentLengthLong(), mark = System.nanoTime(), markN = 0;
            try (InputStream in = c.getInputStream(); java.io.OutputStream o = new java.io.FileOutputStream(to)) {
                byte[] b = new byte[1 << 16];
                for (int r; (r = in.read(b)) > 0; ) {
                    o.write(b, 0, r);
                    if ((n += r) > (2L << 30)) throw new IOException("larger than 2 GB");
                    if (!step.at(n)) throw new Stopped();
                    long s = (System.nanoTime() - mark) / 1_000_000_000L;
                    if (s >= 15) {
                        if (picky && (n - markN) / s < 24 << 10) throw new IOException("a slow mirror");
                        mark = System.nanoTime(); markN = n;
                    }
                }
            }
            if (want >= 0 && n != want) throw new IOException("the download ended early");
        } finally { c.disconnect(); }
    }

    private static int count(Map<String, Map<String, String>> m) { int n = 0; for (Map<String, String> v : m.values()) n += v.size(); return n; }

    static byte[] get(String url) throws IOException {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(10000); c.setReadTimeout(20000);
        c.setRequestProperty("User-Agent", "CherryNative");
        try {
            if (c.getResponseCode() != 200) throw new IOException("HTTP " + c.getResponseCode());
            try (InputStream in = c.getInputStream()) {
                ByteArrayOutputStream o = new ByteArrayOutputStream();
                byte[] b = new byte[16384];
                for (int n; (n = in.read(b)) > 0; ) { o.write(b, 0, n); if (o.size() > MAX) throw new IOException("too large"); }
                return o.toByteArray();
            }
        } finally { c.disconnect(); }
    }
}
