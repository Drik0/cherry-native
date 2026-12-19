package dev.peanuts.mods;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.net.Uri;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

import dev.nxnative.android.CheatsBridge;
import dev.nxnative.android.R;
import dev.peanuts.ui.Feel;
import dev.peanuts.ui.Icons;
import dev.peanuts.ui.PUi;

/**
 * Mods &amp; Cheats › Add (SPEC-mod-menu.md, Package B 2): a file (.zip or .txt) or a folder from this device, read off the UI thread
 * (CheatImport), then one dialog in the app's AlertDialog look: the cheats for the game's version ("Add cheats"), or why not (another version, another game, no
 * build named, nothing found). A pick with romfs or exefs folders is a mod: it goes to the mod import (ModsSection) on the page's Mods tab. Download cheats (CheatFetch) and Download mods (ModFetch) are asked for by name.
 * The pickers' results come back through MainActivity.onActivityResult → dev.peanuts.ui.LibrarySettings.result → {@link #result}.
 */
public final class CheatImportUi {
    private CheatImportUi() {}

    public static final int REQ_FILE = CheatsBridge.REQ_FILE, REQ_FOLDER = CheatsBridge.REQ_FOLDER;   // the cheat rows' codes: this page replaces those rows
    private static final int REQ_SAVE = 93;
    private static boolean waiting;   // a pick of this page is open (the rows' sheet uses the same codes)
    private static String saving;     // the source whose zip the open picker is for

    /** Add: a file or a folder */
    public static void add(Activity a, String titleId) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];
        PUi.add(box, PUi.body(a, dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_cheats_or_a_mod_for_this)), 0);
        PUi.Setting file = new PUi.Setting(a, "", dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_a_file), Feel.row(v -> { d[0].dismiss(); pick(a, false); })).value(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_a_zip_or_a_txt)).chevron(a);
        Icons.tile((TextView) file.view.getChildAt(0), "list");
        PUi.add(box, file.view, 12);
        PUi.Setting folder = new PUi.Setting(a, "", dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_a_folder), Feel.row(v -> { d[0].dismiss(); pick(a, true); })).value(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_with_atmosph_re_eden_or_ryujinx)).chevron(a);
        Icons.tile((TextView) folder.view.getChildAt(0), "folder");
        PUi.add(box, folder.view, 4);
        PUi.Setting web = new PUi.Setting(a, "", dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.cheat_dl), Feel.row(v -> { d[0].dismiss(); download(a); })).value(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.cheat_dl_note)).chevron(a);
        Icons.tile((TextView) web.view.getChildAt(0), "list");
        PUi.add(box, web.view, 4);
        PUi.Setting mods = new PUi.Setting(a, "", dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.mod_dl), Feel.row(v -> { d[0].dismiss(); downloadMod(a); })).value(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.mod_dl_note)).chevron(a);
        Icons.tile((TextView) mods.view.getChildAt(0), "folder");
        PUi.add(box, mods.view, 4);
        d[0] = PUi.sheet(a, tx(R.string.mods_add_title), box).setNegativeButton(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_cancel), null).create();
        Feel.dialog(d[0]);
        d[0].show();
    }

    private static String tx(int id, Object... args) { return dev.nxnative.android.Tx.s(id, args); }

    /** (350) Download cheats: CheatFetch reads the databases for the game; the files of the build the game was prepared from are added as a picked folder's would be.
     *  None for that build: says so, with the versions there are cheats for (a cheat writes to fixed places, which are others in another build) */
    private static void download(Activity a) {
        CheatsPage.Game g = CheatsPage.shown();
        if (g == null) { Toast.makeText(a, tx(R.string.ui_open_the_game_s_mods_cheats), Toast.LENGTH_LONG).show(); return; }
        java.util.Set<String> builds = CheatsBridge.builds(g.titleId, g.packDir);
        android.app.ProgressDialog wait = android.app.ProgressDialog.show(a, tx(R.string.cheat_dl), tx(R.string.cheat_dl_looking, g.name), true, false);
        new Thread(() -> {
            CheatFetch.Got got = CheatFetch.fetch(g.titleId, builds);
            CheatImport.Found f = null; boolean bad = false;
            try { if (!got.in.isEmpty()) f = CheatImport.read(got.in, got.paths, g.titleId, builds, tx(R.string.cheat_dl_source)); }
            catch (RuntimeException e) { bad = true; android.util.Log.w("peanuts", "cheats: the download: " + e); }
            CheatImport.Found ff = f; boolean fbad = bad;
            a.runOnUiThread(() -> {
                try { wait.dismiss(); } catch (RuntimeException ignored) { }
                if (a.isFinishing() || a.isDestroyed()) return;
                if (fbad) { message(a, tx(R.string.cheat_dl), tx(R.string.cheat_dl_unreadable)); return; }
                if (got.offline) { message(a, tx(R.string.dl_offline), tx(R.string.dl_offline_note)); return; }
                if (ff == null) { message(a, tx(R.string.cheat_dl_none), tx(g.titleId.startsWith("04") ? R.string.cheat_dl_none_s2 : R.string.cheat_dl_none_note)); return; }
                String build = builds.isEmpty() ? null : builds.iterator().next();
                if (build != null && ff.forGame.isEmpty() && !ff.otherVersion.isEmpty()) {
                    String mine = CheatsBridge.version(g.titleId, build);
                    List<String> theirs = new ArrayList<>();
                    for (CheatImport.Hit h : ff.otherVersion) {
                        String v = h.bid.length() < 16 ? null : CheatsBridge.version(g.titleId, h.bid.substring(0, 16)), w = v != null ? v : CheatsPage.shortBuild(h.bid);
                        if (!theirs.contains(w)) theirs.add(w);
                    }
                    message(a, tx(R.string.cheat_dl_none), tx(R.string.cheat_dl_other, (mine == null ? "" : mine + ", ") + "build " + CheatsPage.shortBuild(build), String.join(", ", theirs)));
                    return;
                }
                decide(a, g, ff, String.join(", ", got.sources), CheatSources.FROM_FILE, null, null, false);
            });
        }, "cherry-cheat-fetch").start();
    }

    // ---- Download mods (ModFetch: GameBanana) ----

    private static void off(Activity a, CheatsPage.Game g, Runnable work, android.app.ProgressDialog wait, Runnable then) {
        new Thread(() -> {
            work.run();
            a.runOnUiThread(() -> {
                try { wait.dismiss(); } catch (RuntimeException ignored) { }
                if (!a.isFinishing() && !a.isDestroyed()) then.run();
            });
        }, "cherry-mod-fetch").start();
    }

    private static android.app.ProgressDialog busy(Activity a, String text) { return android.app.ProgressDialog.show(a, tx(R.string.mod_dl), text, true, false); }

    private static void downloadMod(Activity a) {
        CheatsPage.Game g = CheatsPage.shown();
        if (g == null) { Toast.makeText(a, tx(R.string.ui_open_the_game_s_mods_cheats), Toast.LENGTH_LONG).show(); return; }
        mods(a, g, 0, 1, null, new ArrayList<>());
    }

    /** The list: page n of the game's mods joined to what the pages before gave; game 0: the game is looked up first */
    private static void mods(Activity a, CheatsPage.Game g, long game, int n, String search, List<ModFetch.Mod> before) {
        long[] id = {game}; ModFetch.Page[] got = {null}; int[] at = {n}; int[] code = {0};
        off(a, g, () -> {
            try {
                if (id[0] == 0) {
                    String name = CheatsBridge.name(g.titleId);
                    id[0] = ModFetch.game(name != null ? name : g.name, g.titleId);
                    if (id[0] == 0) id[0] = -1;
                }
                if (id[0] < 0) return;
                for (int tries = 0; tries < 3; tries++) {   // a page with nothing for this game: the next ones, three in all
                    got[0] = ModFetch.page(id[0], at[0], search, g.titleId);
                    code[0] += got[0].code;
                    if (!got[0].mods.isEmpty() || !got[0].more) break;
                    if (tries < 2) at[0]++;
                }
            } catch (IOException | RuntimeException e) { got[0] = null; android.util.Log.w("peanuts", "mods: the list: " + e); }
        }, busy(a, tx(R.string.mod_dl_looking, g.name)), () -> {
            if (id[0] < 0) { message(a, tx(R.string.mod_dl_none), tx(R.string.mod_dl_no_game, g.name)); return; }
            if (got[0] == null) { message(a, tx(R.string.dl_offline), tx(R.string.dl_offline_note)); return; }
            List<ModFetch.Mod> all = new ArrayList<>(before);
            all.addAll(got[0].mods);
            boolean more = got[0].more;
            if (all.isEmpty() && !more) {
                message(a, tx(R.string.mod_dl_none), tx(search != null ? R.string.mod_dl_none_search : code[0] > 0 ? R.string.mod_dl_only_code : R.string.mod_dl_none_note, g.name));
                return;
            }
            String[] names = new String[all.size()];
            for (int i = 0; i < names.length; i++) {
                ModFetch.Mod m = all.get(i);
                List<ModFetch.Download> ok = m.usable();
                names[i] = m.name + "\n" + m.author + " \u00b7 " + (ok.isEmpty() ? tx(R.string.mod_dl_page_only) : size(a, ok.get(0).size));
            }
            AlertDialog.Builder b = new AlertDialog.Builder(a).setTitle(tx(R.string.mod_dl_title))
                    .setNegativeButton(tx(R.string.ui_cancel), null).setNeutralButton(tx(R.string.mod_dl_search), (x, w) -> search(a, g, id[0]));
            if (names.length == 0) b.setMessage(tx(R.string.mod_dl_none_yet)); else b.setItems(names, (x, i) -> pickMod(a, g, all.get(i)));
            if (more) b.setPositiveButton(tx(R.string.mod_dl_more), (x, w) -> mods(a, g, id[0], at[0] + 1, search, all));
            AlertDialog d = b.create();
            Feel.dialog(d);
            d.show();
            if (d.getListView() != null && !before.isEmpty()) d.getListView().setSelection(before.size());
        });
    }

    private static String size(Activity a, long n) { return android.text.format.Formatter.formatShortFileSize(a, n); }

    private static void search(Activity a, CheatsPage.Game g, long game) {
        android.widget.EditText e = new android.widget.EditText(a);
        e.setSingleLine(true);
        e.setHint(tx(R.string.mod_dl_search_hint));
        AlertDialog d = new AlertDialog.Builder(a).setTitle(tx(R.string.mod_dl_search)).setView(e).setNegativeButton(tx(R.string.ui_cancel), null)
                .setPositiveButton(tx(R.string.mod_dl_search), (x, w) -> { String s = e.getText().toString().trim(); mods(a, g, game, 1, s.isEmpty() ? null : s, new ArrayList<>()); }).create();
        Feel.dialog(d);
        d.show();
    }

    /** A mod of the list: its files (and, in a zip with several mods or variants, its folders) to pick from when there is more than one */
    private static void pickMod(Activity a, CheatsPage.Game g, ModFetch.Mod m) {
        List<ModFetch.Download> files = new ArrayList<>(); List<ModFetch.Root> roots = new ArrayList<>(); List<String> names = new ArrayList<>();
        for (ModFetch.Download d : m.usable()) {
            if (d.judged.whole) { files.add(d); roots.add(null); names.add(d.file + "\n" + size(a, d.size) + (d.note.isEmpty() ? "" : " \u00b7 " + d.note)); continue; }
            for (ModFetch.Root r : d.judged.roots) {
                files.add(d); roots.add(r);
                names.add((d.judged.roots.size() > 1 ? r.path.isEmpty() ? d.file : r.path : d.file) + "\n" + size(a, d.size) + (d.note.isEmpty() ? "" : " \u00b7 " + d.note));
            }
        }
        if (files.isEmpty()) {
            AlertDialog d = new AlertDialog.Builder(a).setTitle(m.name).setMessage(tx(R.string.mod_dl_archive)).setNegativeButton(tx(R.string.ui_cancel), null)
                    .setPositiveButton(tx(R.string.mod_dl_open), (x, w) -> page(a, m)).create();
            Feel.dialog(d);
            d.show();
            return;
        }
        if (files.size() == 1) { confirm(a, g, m, files.get(0), roots.get(0)); return; }
        AlertDialog d = new AlertDialog.Builder(a).setTitle(m.name).setItems(names.toArray(new String[0]), (x, i) -> confirm(a, g, m, files.get(i), roots.get(i)))
                .setNegativeButton(tx(R.string.ui_cancel), null).create();
        Feel.dialog(d);
        d.show();
    }

    private static void page(Activity a, ModFetch.Mod m) {
        try { a.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(m.page))); } catch (android.content.ActivityNotFoundException e) { message(a, m.name, m.page); }
    }

    private static void confirm(Activity a, CheatsPage.Game g, ModFetch.Mod m, ModFetch.Download f, ModFetch.Root root) {
        String build = CheatsBridge.builds(g.titleId, g.packDir).stream().findFirst().orElse(null), v = build == null ? null : CheatsBridge.version(g.titleId, build);
        AlertDialog d = new AlertDialog.Builder(a).setTitle(m.name)
                .setMessage(tx(R.string.mod_dl_confirm, m.author, size(a, f.size), v != null ? v : build == null ? "?" : "build " + CheatsPage.shortBuild(build)))
                .setNegativeButton(tx(R.string.ui_cancel), null).setNeutralButton(tx(R.string.mod_dl_open), (x, w) -> page(a, m))
                .setPositiveButton(tx(R.string.mod_dl_get), (x, w) -> fetchMod(a, g, m, f, root)).create();
        Feel.dialog(d);
        d.show();
    }

    private static void fetchMod(Activity a, CheatsPage.Game g, ModFetch.Mod m, ModFetch.Download f, ModFetch.Root root) {
        File[] old = a.getCacheDir().listFiles((dir, n) -> n.startsWith("mod_dl_"));
        if (old != null) for (File o : old) if (System.currentTimeMillis() - o.lastModified() > 3600_000L) o.delete();   // an earlier download, installed long since
        File zip = new File(a.getCacheDir(), "mod_dl_" + System.nanoTime() + ".zip");
        if (a.getCacheDir().getUsableSpace() < f.size * 2) { message(a, m.name, tx(R.string.mod_dl_space, size(a, f.size * 2))); return; }
        String[] err = {null};
        boolean[] stop = {false}; int[] shown = {-1};
        android.app.ProgressDialog wait = new android.app.ProgressDialog(a);
        wait.setTitle(tx(R.string.mod_dl));
        wait.setMessage(tx(R.string.mod_dl_getting, m.name));
        wait.setCancelable(false);
        wait.setButton(android.content.DialogInterface.BUTTON_NEGATIVE, tx(R.string.ui_cancel), (x, w) -> stop[0] = true);
        wait.show();
        off(a, g, () -> {
            try {
                ModFetch.download(f, root, zip, n -> {
                    int p = f.size <= 0 ? 0 : (int) Math.min(100, n * 100 / f.size);
                    if (p != shown[0]) { shown[0] = p; a.runOnUiThread(() -> { if (wait.isShowing()) wait.setMessage(tx(R.string.mod_dl_getting, m.name) + " " + p + "%"); }); }
                    return !stop[0];
                });
            } catch (IOException | RuntimeException e) { err[0] = String.valueOf(e.getMessage()); zip.delete(); }
        }, wait, () -> {
            if (stop[0]) { zip.delete(); return; }
            if (err[0] != null) { message(a, m.name, tx(R.string.mod_dl_failed, err[0])); return; }
            String name = m.name.replaceAll("[\\\\/:*?\"<>|\\p{Cntrl}]", " ").trim();
            if (name.length() > 60) name = name.substring(0, 60).trim();
            if (!CheatsPage.showMods() || !dev.peanuts.settings.ModsSection.installPicked(a, Uri.fromFile(zip), (name.isEmpty() ? "Mod" : name) + ".zip", false)) {
                zip.delete();
                Toast.makeText(a, tx(R.string.ui_open_the_game_s_mods_cheats_2), Toast.LENGTH_LONG).show();
            }
        });
    }

    private static void pick(Activity a, boolean folder) {
        Intent i = folder ? new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE) : new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/zip", "application/x-zip-compressed", "text/plain", "application/octet-stream"});
        i.putExtra(android.provider.DocumentsContract.EXTRA_INITIAL_URI, Uri.parse("content://com.android.externalstorage.documents/document/primary%3A"));
        try { waiting = true; a.startActivityForResult(i, folder ? REQ_FOLDER : REQ_FILE); }
        catch (android.content.ActivityNotFoundException e) { Toast.makeText(a, dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_this_device_has_no_file_picker), Toast.LENGTH_LONG).show(); }
    }

    /** A source's sheet › Save as a ZIP: the system's file picker makes the file, named as the source so an import names it the same ({@link #save}) */
    static void saveZip(Activity a, CheatSources.Source s) {
        saving = s.id;
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/zip")
                .putExtra(Intent.EXTRA_TITLE, s.name.replaceAll("[\\\\/:*?\"<>|\\p{Cntrl}]", "-") + ".zip");
        try { a.startActivityForResult(i, REQ_SAVE); }
        catch (android.content.ActivityNotFoundException e) { Toast.makeText(a, dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_this_device_has_no_file_picker), Toast.LENGTH_LONG).show(); }
    }

    /** The zip is made whole before the picked file is opened, so a source that cannot be read leaves no half zip */
    private static void save(Activity a, Uri to) {
        CheatsPage.Game g = CheatsPage.shown();
        CheatSources.Source s = g == null || saving == null ? null : CheatSources.find(CheatsBridge.folder(a, g.titleId), saving);
        saving = null;
        if (s == null) { Toast.makeText(a, dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_not_saved_open_the_game_s_mods), Toast.LENGTH_LONG).show(); return; }
        android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            String msg;
            ByteArrayOutputStream zip = new ByteArrayOutputStream();
            try {
                int n = CheatSources.exportSource(zip, g.titleId, s);
                try (OutputStream os = app.getContentResolver().openOutputStream(to, "wt")) {
                    if (os == null) throw new IOException("the folder took no file");
                    zip.writeTo(os);
                }
                msg = "Saved " + CheatsPage.count(n, "file") + " of " + s.name + ".";
            } catch (IOException | RuntimeException e) {
                android.util.Log.w("peanuts", "cheats: save a source: " + e);
                msg = "Not saved: the file could not be written. " + s.name + " is as it was.";
            }
            String fm = msg;
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> Toast.makeText(app, fm, Toast.LENGTH_LONG).show());
        }, "peanuts-cheats-save").start();
    }

    /** LibrarySettings.result (PEANUTS: Mods & Cheats' pickers, asked before CheatsBridge's): true when the request was Add's or Save's, the ones this page started */
    public static boolean result(Activity a, int request, int result, Intent data) {
        if (request == REQ_SAVE) {
            if (result == Activity.RESULT_OK && data != null && data.getData() != null) save(a, data.getData());
            return true;
        }
        if (request != REQ_FILE && request != REQ_FOLDER || !waiting) return false;
        waiting = false;
        if (result != Activity.RESULT_OK || data == null || data.getData() == null) return true;
        CheatsPage.Game g = CheatsPage.shown();
        if (g == null) { Toast.makeText(a, dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_open_the_game_s_mods_cheats), Toast.LENGTH_LONG).show(); return true; }
        Uri u = data.getData();
        boolean folder = request == REQ_FOLDER;
        CheatPick.read(a, u, folder, g.titleId, CheatsBridge.builds(g.titleId, g.packDir), "Add cheats or mods", r -> {
            if (r.error != null) { Feel.refused(a); message(a, "Not added", r.error); return; }
            decide(a, g, r.found, r.name == null ? "it" : r.name, r.from, u, r.display, folder);
        });
        return true;
    }

    /** One dialog for what the pick holds */
    static void decide(Activity a, CheatsPage.Game g, CheatImport.Found f, String what, String from, Uri u, String display, boolean folder) {
        String build = CheatsBridge.builds(g.titleId, g.packDir).stream().findFirst().orElse(null);
        String version = build == null ? null : CheatsBridge.version(g.titleId, build);
        String yours = version != null ? version : "your version";
        String kind = folder ? "folder" : CheatSources.FROM_ZIP.equals(from) ? "zip" : "file";
        if (f.mod) {   // romfs or exefs: the mod import, which takes a mod's cheats along
            if (!CheatsPage.showMods() || !dev.peanuts.settings.ModsSection.installPicked(a, u, display, folder)) Toast.makeText(a, dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_open_the_game_s_mods_cheats_2), Toast.LENGTH_LONG).show();
            return;
        }
        if (build == null) { message(a, "Build the game first", "Cheats are made for one build of the game, and this game's build is not known yet. Prepare the game, then add them."); return; }
        File folderOf = CheatsBridge.folder(a, g.titleId);
        if (!f.forGame.isEmpty()) {
            for (CheatImport.Hit h : f.forGame) {
                CheatSources.Source same = CheatSources.sameAs(folderOf, h.bid, h.text);
                if (same != null && f.forGame.size() == 1) { message(a, "Added already", same.name + " has the same cheats. Nothing was added."); return; }
            }
            int n = f.cheats();
            List<String[]> lines = new ArrayList<>();
            lines.add(new String[] {"check", CheatsPage.count(n, "cheat") + " for your version",
                    "Build " + CheatsPage.shortBuild(build) + ", the one your game was built from." + (f.groups() > 0 ? " " + CheatsPage.count(f.groups(), "group") + "." : "")});
            if (f.unsupported() > 0) lines.add(new String[] {"info", f.unsupported() + " more " + (f.unsupported() == 1 ? "is" : "are") + " not supported",
                    "They use a part of the cheat format Peanuts does not run. They are listed and stay off."});
            if (f.restores()) lines.add(new String[] {"info", "Restore Code is left out", "Peanuts puts the original code back by itself when you turn a cheat off."});
            if (!f.otherVersion.isEmpty()) lines.add(new String[] {"info", CheatsPage.count(f.otherVersion.size(), "file") + " for another version",
                    "Kept with them: they work when the game is that version."});
            if (!folder && CheatSources.FROM_ZIP.equals(from)) lines.add(new String[] {"info", "No mods in this zip", "Mods go in the same way: a zip with romfs or exefs folders."});
            dialog(a, "Add cheats", "From " + what + " for " + g.name + (version != null ? " " + version : "") + ".", lines,
                    "Cancel", null, "Add " + CheatsPage.count(n, "cheat"), () -> take(a, f, from, n));
            return;
        }
        if (!f.otherVersion.isEmpty()) {
            List<String> theirs = new ArrayList<>();
            int n = 0;
            for (CheatImport.Hit h : f.otherVersion) { if (!theirs.contains(CheatsPage.shortBuild(h.bid))) theirs.add(CheatsPage.shortBuild(h.bid)); n += h.cheats(); }
            List<String[]> lines = new ArrayList<>();
            lines.add(new String[] {"warning", "In the " + kind + ": build " + String.join(", ", theirs),
                    "Your game: " + yours + ", build " + CheatsPage.shortBuild(build) + ". None of the " + CheatsPage.count(n, "cheat") + " would hit the right places."});
            lines.add(new String[] {"info", "Look for cheats for " + yours, "The file has to be named " + build + ".txt or start with that build."});
            dialog(a, "These cheats are for another version", "Cheats only work on the exact build they were made for.", lines,
                    "Keep them anyway", () -> take(a, f, from, 0), "OK", null);
            return;
        }
        if (!f.otherGame.isEmpty()) {
            message(a, "These cheats are for another game", "The " + kind + " has them under the title ID " + f.otherGame.get(0).tid + ", not this game's. Nothing was added.");
            return;
        }
        if (!f.noBuild.isEmpty()) {
            List<String[]> lines = new ArrayList<>();
            lines.add(new String[] {"info", "Name it " + build + ".txt", "Or start it with the line build " + build + ", if it was made for " + yours + "."});
            dialog(a, "These cheats do not name their version", "A cheat file has to say which build of the game it was made for. Nothing was added.", lines, null, null, "OK", null);
            return;
        }
        message(a, "No cheats in it", "There is no cheat file in the " + kind + ". Cheats are text files in the Atmosphère, Eden or Ryujinx folders; a mod is a zip or a folder with romfs or exefs folders.");
    }

    /** The pick's sources added (one per Eden or Ryujinx set, else one), on; n: the game's cheats, for the line after */
    private static void take(Activity a, CheatImport.Found f, String from, int n) {
        CheatsPage.Game g = CheatsPage.shown();
        if (g == null) return;
        File folder = CheatsBridge.folder(a, g.titleId);
        List<String> added = new ArrayList<>();
        try {
            long now = System.currentTimeMillis();
            for (Map.Entry<String, Map<String, String>> e : f.sources().entrySet()) added.add(CheatSources.add(folder, e.getKey(), from, e.getValue(), now++).name);
        } catch (IOException | RuntimeException e) {
            Feel.refused(a);
            android.util.Log.w("peanuts", "cheats: adding a source: " + e);
            message(a, "Not added", "The cheats could not be kept in the app's storage" + (added.isEmpty() ? "" : " (" + String.join(", ", added) + " was)") + ". Free some space and add them again.");
            CheatsPage.rebuild();
            return;
        }
        Feel.accepted(a);
        Toast.makeText(a, n > 0 ? dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui296_added) + CheatsPage.count(n, "cheat") + ". Turn on the ones you want." : dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui296_kept_for_another_version), Toast.LENGTH_LONG).show();
        CheatsPage.rebuild();
    }

    // ---- The dialogs, in the app's AlertDialog look ----

    private static void message(Activity a, String title, String text) {
        AlertDialog d = new AlertDialog.Builder(a).setTitle(title).setMessage(text).setPositiveButton(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_ok), null).create();
        Feel.dialog(d);
        d.show();
    }

    /** A dialog with a lead and lines of an icon, a heading and a line under it (icon: check, info, warning) */
    private static void dialog(Activity a, String title, String lead, List<String[]> lines, String negative, Runnable onNegative, String positive, Runnable onPositive) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView l = PUi.body(a, lead);
        l.setLineSpacing(0, 1.15f);
        box.addView(l);
        for (String[] line : lines) {
            LinearLayout r = PUi.row(a);
            r.setGravity(android.view.Gravity.TOP);
            TextView tile = PUi.text(a, "", 12, R.color.bn_text, 400);
            tile.setBackground(PUi.round(PUi.col(a, R.color.bn_tint), PUi.dp(a, 10), 0, 0));
            r.addView(tile, new LinearLayout.LayoutParams(PUi.dp(a, 32), PUi.dp(a, 32)));
            Icons.tile(tile, line[0]);
            LinearLayout col = new LinearLayout(a);
            col.setOrientation(LinearLayout.VERTICAL);
            col.setPadding(PUi.dp(a, 12), PUi.dp(a, 1), 0, 0);
            col.addView(PUi.text(a, line[1], 15, R.color.bn_text, 600));
            TextView sub = PUi.small(a, line[2]);
            sub.setLineSpacing(0, 1.1f);
            col.addView(sub);
            r.addView(col, PUi.weight());
            PUi.add(box, r, 14);
        }
        AlertDialog.Builder b = PUi.sheet(a, title, box);
        if (positive != null) b.setPositiveButton(positive, onPositive == null ? null : Feel.confirm((x, w) -> onPositive.run()));
        if (negative != null) b.setNegativeButton(negative, onNegative == null ? null : (x, w) -> onNegative.run());
        AlertDialog d = b.create();
        Feel.dialog(d);
        d.show();
    }

}
