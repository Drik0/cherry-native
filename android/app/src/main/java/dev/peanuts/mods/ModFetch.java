package dev.peanuts.mods;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.URLEncoder;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.Normalizer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;

/**
 * Mods to download for a game, from GameBanana's public API: the game is found by its name, its mods come a page at a time, and each mod's files are judged by their own
 * list of contents (RawFileList) before anything is downloaded, so the list shows what this app can install: a zip with romfs/, exefs/ or cheats/ for this game.
 * <ul>
 * <li>A .7z or .rar with such folders is listed too, but opens its page: the app unpacks zips only.</li>
 * <li>A Switch 2 game takes files (romfs) and not code (exefs), as {@link ModImporter}.</li>
 * <li>GameBanana does not say which version of the game a mod is for; the mod's own page does.</li>
 * </ul>
 * No Android classes but org.json (on the device); runs on a worker thread.
 */
public final class ModFetch {
    private ModFetch() {}

    static final String API = "https://gamebanana.com/apiv11/";
    static final int PAGE = 20;

    /** A folder in a download that holds a mod: path ("" for the top), what is in it, and whether it is under the Switch 1 program's title ID of a Switch 2 Edition */
    public static final class Root {
        public final String path;
        boolean romfs, exefs, cheats, sibling, exact = true;
        Root(String path) { this.path = path; }
    }

    /** What a file's contents are to this game */
    public enum Use { OK, ARCHIVE, CODE, OTHER_GAME, NOTHING }

    public static final class Judged {
        public Use use = Use.NOTHING;
        public final List<Root> roots = new ArrayList<>();
        /** The zip goes to the install as it is (ModImporter knows its layout); else one root is taken out of it ({@link #slice}) */
        public boolean whole;
    }

    public static final class Download {
        public final String file, url, md5, note;
        public final long size;
        public final Judged judged;
        Download(String file, String url, String md5, String note, long size, Judged judged) { this.file = file; this.url = url; this.md5 = md5; this.note = note; this.size = size; this.judged = judged; }
    }

    public static final class Mod {
        public final String name, author, kind, page;
        public final List<Download> files = new ArrayList<>();
        Mod(String name, String author, String kind, String page) { this.name = name; this.author = author; this.kind = kind; this.page = page; }
        /** The files that can be installed here */
        public List<Download> usable() { List<Download> l = new ArrayList<>(); for (Download d : files) if (d.judged.use == Use.OK) l.add(d); return l; }
    }

    /** One page of a game's mods: what can be used of it, how many mods it looked at, and whether there are more */
    public static final class Page {
        public final List<Mod> mods = new ArrayList<>();
        public int looked, code;
        public boolean more;
    }

    // ---- The game ----

    private static String plain(String s) {
        return Normalizer.normalize(s, Normalizer.Form.NFD).replaceAll("\\p{M}+", "").toLowerCase(Locale.ROOT).replace("&", " and ").replaceAll("[^a-z0-9]+", " ").trim();
    }

    /** The names to ask for: the game's, without its edition, and without its subtitle's dash part */
    static List<String> names(String name) {
        Set<String> out = new LinkedHashSet<>();
        String n = name.replaceAll("[™®©]", "").trim();
        out.add(n);
        String e = n.replaceFirst("(?i)\\s*[\\u2013\\u2014:-]?\\s*Nintendo Switch\\s*2 Edition.*$", "").replaceFirst("\\s*\\([^)]*\\)\\s*$", "").trim();
        if (!e.isEmpty()) out.add(e);
        String d = e.replaceFirst("\\s+[\\u2013\\u2014-]\\s+.*$", "").replaceFirst("(?i)\\s+((the )?(definitive|complete|ultimate|deluxe|remastered)( edition)?)$", "").trim();
        if (d.length() >= 4) out.add(d);
        d = d.replaceFirst("(?i)\\s*[:-]?\\s+[a-z]+ edition$", "").trim();
        if (d.length() >= 4) out.add(d);
        int comma = d.indexOf(',');   // "Pokémon: Let's Go, Eevee!": one page for the pair
        if (comma >= 8) out.add(d.substring(0, comma));
        return new ArrayList<>(out);
    }

    /** What to ask NameMatch for a name: it looks for the words as they stand inside its names, so one other dash or colon finds nothing; the first words find the rest */
    static List<String> questions(String n) {
        Set<String> q = new LinkedHashSet<>();
        q.add(n);
        String head = n.split("\\s*[:+&,\\u2013\\u2014]\\s*|\\s+-\\s*", 2)[0].trim();
        if (head.length() >= 4) q.add(head);
        String[] w = n.split("[\\s:,]+");
        if (w.length > 2 && (w[0] + " " + w[1]).length() >= 5 && !w[0].equalsIgnoreCase("the")) q.add(w[0] + " " + w[1]);
        if (w.length > 3) q.add(w[0] + " " + w[1] + " " + w[2]);   // "Final Fantasy" alone has more games than one answer holds
        if (plain(w[0]).equals("pokemon") && w.length > 1) {   // the second of a pair is at the end of the page's name
            String rest = n.substring(n.indexOf(' ') + 1);
            q.add("& " + rest); q.add("and " + rest);
        }
        return new ArrayList<>(q);
    }

    /** Two versions of a game on one page ("Pokemon Sword & Shield", "Pokemon Brilliant Diamond and Shining Pearl"): whether the game asked for is one of them */
    static boolean pair(String theirs, String asked) {
        int i = theirs.indexOf(" and ");
        if (i < 0 || asked.contains(" and ") || asked.indexOf(' ') < 0) return false;
        String series = asked.substring(0, asked.indexOf(' ') + 1);
        return series.equals("pokemon ") && (theirs.substring(0, i).equals(asked) || theirs.startsWith(series) && asked.equals(series + theirs.substring(i + 5)));
    }

    /** How well a GameBanana game fits: 0 not this game, else more is better. Its name may end in a platform ("(Switch)", "(WiiU)", "(PC)") */
    static int fit(String theirs, String asked, boolean s2) {
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("^(.*?)\\s*\\(([^)]*)\\)\\s*$").matcher(theirs);
        String base = theirs, tag = "";
        if (m.matches() && !plain(theirs).equals(plain(asked))) { base = m.group(1); tag = plain(m.group(2)); }
        if (!plain(base).equals(plain(asked)) && !pair(plain(base), plain(asked))) return 0;
        if (tag.isEmpty() || tag.matches("[0-9]{4}")) return 2;   // a year: the remake's page ("Super Mario RPG (2023)")
        if (tag.contains("switch 2")) return s2 ? 4 : 0;
        return tag.contains("switch") ? 3 : 0;
    }

    /** GameBanana's game for a title; 0: it has none. IOException: no answer */
    public static long game(String name, String titleId) throws IOException {
        boolean s2 = titleId.toUpperCase(Locale.ROOT).startsWith("04");
        List<String> names = names(name);
        Map<Long, String> seen = new LinkedHashMap<>();
        Set<String> asked = new java.util.HashSet<>();
        for (String n : names) for (String q : questions(n)) {
            if (!asked.add(q.toLowerCase(Locale.ROOT))) continue;
            try {
                JSONArray l = object(API + "Util/Game/NameMatch?_sName=" + enc(q)).optJSONArray("_aRecords");
                for (int i = 0; l != null && i < l.length(); i++) { JSONObject o = l.getJSONObject(i); seen.put(o.optLong("_idRow"), o.optString("_sName")); }
            } catch (JSONException e) { throw new IOException("an answer that is not a list of games"); }
            long best = 0; int score = 0;
            for (Map.Entry<Long, String> e : seen.entrySet()) { int f = fit(e.getValue(), n, s2); if (f > score) { score = f; best = e.getKey(); } }
            if (score > 2 || score == 2 && asked.size() > 1) return best;   // a page without a platform: one more question first, the Switch's own may go by another spelling
        }
        for (String n : names) for (Map.Entry<Long, String> e : seen.entrySet()) if (fit(e.getValue(), n, s2) > 0) return e.getKey();
        return 0;
    }

    // ---- The mods ----

    /** Page n (from 1) of the game's mods, the most downloaded first; search: words in the name, or null */
    public static Page page(long game, int n, String search, String titleId) throws IOException {
        Page p = new Page();
        String q = API + "Mod/Index?_nPerpage=" + PAGE + "&_nPage=" + n + "&_aFilters%5BGeneric_Game%5D=" + game
                + (search == null || search.isEmpty() ? "" : "&_aFilters%5BGeneric_Name%5D=contains%2C" + enc(search)) + "&_sSort=Generic_MostDownloaded";
        ExecutorService ex = Executors.newFixedThreadPool(6);
        try {
            JSONObject o = object(q);
            JSONArray l = o.optJSONArray("_aRecords");
            JSONObject meta = o.optJSONObject("_aMetadata");
            p.looked = l == null ? 0 : l.length();
            p.more = meta != null && (long) n * PAGE < meta.optLong("_nRecordCount");
            List<Future<Mod>> run = new ArrayList<>();
            for (int i = 0; i < p.looked; i++) {
                JSONObject r = l.getJSONObject(i);
                if (r.optBoolean("_bHasContentRatings") || !r.optBoolean("_bHasFiles", true)) continue;   // marked as sensitive there: not listed
                run.add(ex.submit(() -> mod(r, titleId)));
            }
            int failed = 0;
            for (Future<Mod> f : run) {
                Mod m;
                try { m = f.get(); } catch (java.util.concurrent.ExecutionException e) { failed++; continue; } catch (InterruptedException e) { throw new IOException("stopped"); }
                boolean show = false;
                for (Download d : m.files) { show |= d.judged.use == Use.OK || d.judged.use == Use.ARCHIVE; }
                if (show) p.mods.add(m);
                else for (Download d : m.files) if (d.judged.use == Use.CODE) { p.code++; break; }
            }
            if (failed > 0 && failed == run.size()) throw new IOException("none of the mods' files could be read");
        } catch (JSONException e) { throw new IOException("an answer that is not a list of mods"); } finally { ex.shutdownNow(); }
        return p;
    }

    private static Mod mod(JSONObject r, String titleId) throws IOException, JSONException {
        JSONObject by = r.optJSONObject("_aSubmitter"), cat = r.optJSONObject("_aRootCategory");
        long id = r.getLong("_idRow");
        Mod m = new Mod(r.optString("_sName").trim(), by == null ? "" : by.optString("_sName"), cat == null ? "" : cat.optString("_sName"), "https://gamebanana.com/mods/" + id);
        JSONArray files = object(API + "Mod/" + id + "/DownloadPage").optJSONArray("_aFiles");
        for (int i = 0; files != null && i < files.length() && m.files.size() < 12; i++) {
            JSONObject f = files.getJSONObject(i);
            String name = f.optString("_sFile"), low = name.toLowerCase(Locale.ROOT), url = f.optString("_sDownloadUrl");
            boolean zip = low.endsWith(".zip");
            if (f.optBoolean("_bIsArchived") || !zip && !low.endsWith(".7z") && !low.endsWith(".rar") || !url.startsWith("https://gamebanana.com/") || "infected".equals(f.optString("_sAvResult"))) continue;
            Judged j;
            try { j = judge(java.util.Arrays.asList(new String(CheatFetch.get(API + "File/" + f.getLong("_idRow") + "/RawFileList"), StandardCharsets.UTF_8).split("\r?\n")), titleId, zip); }
            catch (IOException e) { continue; }
            m.files.add(new Download(name, url, f.optString("_sMd5Checksum"), f.optString("_sDescription"), f.optLong("_nFilesize"), j));
        }
        return m;
    }

    /** What the paths of a download are to this game */
    static Judged judge(List<String> paths, String titleId, boolean zip) {
        Judged j = new Judged();
        boolean s2 = titleId.toUpperCase(Locale.ROOT).startsWith("04"), patches = false, other = false, atmosphere = false, addOn = false;
        Map<String, Root> roots = new LinkedHashMap<>();
        for (String raw : paths) {
            String[] part = raw.trim().replace('\\', '/').split("/");
            boolean theirs = true, sibling = false;
            for (int i = 0; i + 1 < part.length; i++) {
                String s = part[i];
                if (s.matches("0[14][0-9A-Fa-f]{14}")) {
                    if (s.equalsIgnoreCase(titleId)) sibling = false;
                    else if (ModImporter.isSwitch1Sibling(s, titleId)) sibling = true;
                    else if (ModStore.addOnIndex(s, titleId) > 0) addOn = true;
                    else { theirs = false; other = true; break; }
                }
                if (s.equalsIgnoreCase("exefs_patches")) { patches |= part[part.length - 1].toLowerCase(Locale.ROOT).matches(".*\\.(ips|ips32|pchtxt)"); break; }
                String k = s.toLowerCase(Locale.ROOT);
                boolean cheat = k.equals("cheats") && part[part.length - 1].toLowerCase(Locale.ROOT).matches("[0-9a-f]{16}\\.txt");
                if (!k.equals("romfs") && !k.equals("exefs") && !cheat) continue;
                String at = String.join("/", java.util.Arrays.asList(part).subList(0, i));
                Root r = roots.computeIfAbsent(at, Root::new);
                r.sibling = sibling; r.exact &= s.equals(k);
                if (k.equals("romfs")) r.romfs = true; else if (k.equals("exefs")) r.exefs = true; else r.cheats = true;
                atmosphere |= part[0].equals("atmosphere") && at.startsWith("atmosphere/contents/");
                break;
            }
            if (!theirs) continue;
        }
        boolean code = patches;
        for (Root r : roots.values()) {
            if (s2 && (r.exefs && !r.sibling)) { code = true; continue; }
            if (r.sibling && !r.romfs) continue;   // the Switch 1 program's code or cheats: not this game's
            j.roots.add(r);
        }
        if (s2 && patches) j.roots.clear();
        if (j.roots.isEmpty()) {
            j.use = code ? s2 ? Use.CODE : zip ? Use.OK : Use.ARCHIVE : other ? Use.OTHER_GAME : Use.NOTHING;
            j.whole = true;   // patches alone
            return j;
        }
        j.use = zip ? Use.OK : Use.ARCHIVE;
        if (j.roots.size() == 1) {
            Root r = j.roots.get(0);
            String last = r.path.substring(r.path.lastIndexOf('/') + 1);
            j.whole = r.exact && !r.sibling && (patches || addOn || atmosphere || r.path.isEmpty() || r.path.indexOf('/') < 0 && !last.matches("0[14][0-9A-Fa-f]{14}"));
        }
        return j;
    }

    // ---- The download ----

    /** The file to a zip of the cache that {@link dev.peanuts.settings.ModsSection#installPicked} takes; root: the folder taken out of it, null for the zip as it is */
    public static void download(Download d, Root root, File to, CheatFetch.Step step) throws IOException {
        CheatFetch.download(d.url, to, step);
        if (d.md5.matches("[0-9a-fA-F]{32}") && !d.md5.equalsIgnoreCase(md5(to))) { to.delete(); throw new IOException("the file arrived damaged"); }
        if (root == null) return;
        File cut = new File(to.getPath() + ".cut");
        try {
            slice(to, root, cut);
            Files.move(cut.toPath(), to.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        } finally { cut.delete(); }
    }

    /** One mod folder of a zip as a zip of its own, with romfs/, exefs/ and cheats/ at the top (a Switch 1 sibling's: its romfs alone) */
    static void slice(File zip, Root root, File out) throws IOException {
        String at = root.path.isEmpty() ? "" : root.path + "/";
        int n = 0;
        try (ZipFile z = open(zip); ZipOutputStream o = new ZipOutputStream(new java.io.BufferedOutputStream(Files.newOutputStream(out.toPath()), 1 << 16))) {
            o.setLevel(1);
            byte[] b = new byte[1 << 16];
            Set<String> made = new java.util.HashSet<>();
            for (Enumeration<? extends ZipEntry> e = z.entries(); e.hasMoreElements(); ) {
                ZipEntry x = e.nextElement();
                String name = x.getName().replace('\\', '/');
                if (x.isDirectory() || name.endsWith("/") || !name.startsWith(at)) continue;
                String rest = name.substring(at.length());
                int c = rest.indexOf('/');
                String top = c < 0 ? "" : rest.substring(0, c).toLowerCase(Locale.ROOT);
                if (!top.equals("romfs") && (root.sibling || !top.equals("exefs") && !top.equals("cheats"))) continue;
                String as = top + rest.substring(c);
                if (!made.add(as)) continue;
                o.putNextEntry(new ZipEntry(as));
                try (InputStream in = z.getInputStream(x)) { for (int r; (r = in.read(b)) > 0; ) o.write(b, 0, r); }
                o.closeEntry();
                n++;
            }
        }
        if (n == 0) throw new IOException("the zip does not hold the folder " + (root.path.isEmpty() ? "romfs" : root.path));
    }

    private static ZipFile open(File f) throws IOException {
        try { return new ZipFile(f); } catch (IllegalArgumentException | java.util.zip.ZipException e) {
            try { return new ZipFile(f, Charset.forName("IBM437")); } catch (IllegalArgumentException x) { throw new IOException("the zip cannot be read"); }   // names in a Windows code page
        }
    }

    private static String md5(File f) throws IOException {
        try (InputStream in = Files.newInputStream(f.toPath())) {
            java.security.MessageDigest m = java.security.MessageDigest.getInstance("MD5");
            byte[] b = new byte[1 << 16];
            for (int r; (r = in.read(b)) > 0; ) m.update(b, 0, r);
            StringBuilder s = new StringBuilder();
            for (byte x : m.digest()) s.append(String.format("%02x", x & 0xff));
            return s.toString();
        } catch (java.security.NoSuchAlgorithmException e) { throw new IOException(e); }
    }

    private static String enc(String s) throws IOException { return URLEncoder.encode(s, "UTF-8"); }

    private static JSONObject object(String url) throws IOException, JSONException { return new JSONObject(new String(CheatFetch.get(url), StandardCharsets.UTF_8)); }
}
