package dev.nxnative.android;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;

import java.util.List;
import java.util.function.Consumer;

/**
 * ELDEN RING's own settings: the game's output size, the size of its 3D scene and the engine's 60 fps timing. The host writes them into the launch image at start
 * (dm/host/elden_patch.h: DM_ER_OUTPUT, DM_ER_SCENE, DM_ER_TIMING), only for the main build it knows. The choices are those of Elden Native's EldenResolution.
 * 352: the game runs docked only, as in Elden Native, with no Mode row (GameDisplay.s1Mode, ScreenMode.fixed): handheld renders at 1536x864 inside the 1920x1080
 * output, a factor these patches leave out, and the picture came out dark or with lines.
 */
final class EldenSettings {
    private EldenSettings() {}

    static final String TITLE_ID = "0400F5802371E000";
    static final String[] OUTPUTS = {"1080", "900", "720"}, SCENES = {"", "100", "87.5", "75", "62.5", "50"};   // the first is the game's own: no line
    private static final String K_OUTPUT = "er_output", K_SCENE = "er_scene", K_60 = "er_fps60";

    static boolean on(String id) { return TITLE_ID.equalsIgnoreCase(id); }

    /** The stored choice's place in the list; 0 (the game's own) for none or one that is no longer there */
    static int index(String[] choices, String stored) {
        for (int i = 1; i < choices.length; i++) if (choices[i].equals(stored)) return i;
        return 0;
    }

    /** A 3D scene's size at an output: the game rounds both sides to four pixels */
    static String sceneSize(String output, String percent) {
        int h = Integer.parseInt(output), w = h * 16 / 9; double k = Double.parseDouble(percent) / 100;
        return 4 * Math.round(w / 4.0 * k) + "x" + 4 * Math.round(h / 4.0 * k);
    }

    private static String key(String k, String id) { return GameDisplay.gk(k, id); }
    private static int at(SharedPreferences sp, String id, String k, String[] choices) { return index(choices, sp.getString(key(k, id), "")); }

    private static String outputLabel(int i) { int h = Integer.parseInt(OUTPUTS[i]); return h * 16 / 9 + "x" + h + (i == 0 ? " (" + Tx.s(R.string.er_default) + ")" : ""); }
    private static String sceneLabel(int i, int output) { return i == 0 ? Tx.s(R.string.er_scene_dynamic) : SCENES[i] + "% (" + sceneSize(OUTPUTS[output], SCENES[i]) + ")"; }

    static void pictureRows(MainActivity a, String id, Consumer<Ui.Setting> add, Runnable done) {
        if (!on(id)) return;
        SharedPreferences sp = Prefs.of(a); int out = at(sp, id, K_OUTPUT, OUTPUTS), scene = at(sp, id, K_SCENE, SCENES);
        String[] outs = new String[OUTPUTS.length], scenes = new String[SCENES.length];
        for (int i = 0; i < outs.length; i++) outs[i] = outputLabel(i);
        for (int i = 0; i < scenes.length; i++) scenes[i] = sceneLabel(i, out);
        add.accept(new Ui.Setting(a, "🪟", Tx.s(R.string.er_output), v -> choose(a, id, R.string.er_output, K_OUTPUT, OUTPUTS, outs, out, done)).value(outs[out]).chevron(a).note(Tx.s(R.string.er_next_start)));
        add.accept(new Ui.Setting(a, "🏰", Tx.s(R.string.er_scene), v -> choose(a, id, R.string.er_scene, K_SCENE, SCENES, scenes, scene, done)).value(scenes[scene]).chevron(a).note(Tx.s(R.string.er_next_start)));
    }

    static void speedRow(MainActivity a, String id, Consumer<Ui.Setting> add) {
        if (!on(id)) return;
        add.accept(new Ui.Setting(a, "⏲️", Tx.s(R.string.er_fps60), null).toggle(a, Prefs.of(a).getBoolean(key(K_60, id), false), (b, on) -> Prefs.of(a).edit().putBoolean(key(K_60, id), on).apply())
                .says(Tx.s(R.string.er_fps60_on), Tx.s(R.string.er_fps60_off)));
    }

    private static void choose(MainActivity a, String id, int title, String k, String[] values, String[] labels, int cur, Runnable done) {
        new AlertDialog.Builder(a).setTitle(Tx.s(title)).setSingleChoiceItems(labels, cur, (d, w) -> {
            SharedPreferences.Editor e = Prefs.of(a).edit();
            if (w == 0) e.remove(key(k, id)); else e.putString(key(k, id), values[w]);
            e.apply(); d.dismiss(); done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The start's lines; the game's own settings add none */
    static void env(Context c, String id, List<String> env) {
        if (!on(id)) return;
        SharedPreferences sp = Prefs.of(c); int out = at(sp, id, K_OUTPUT, OUTPUTS), scene = at(sp, id, K_SCENE, SCENES);
        if (out > 0) env.add("DM_ER_OUTPUT=" + OUTPUTS[out]);
        if (scene > 0) env.add("DM_ER_SCENE=" + SCENES[scene]);
        if (sp.getBoolean(key(K_60, id), false)) env.add("DM_ER_TIMING=60");
    }
}
