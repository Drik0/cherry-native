package dev.peanuts.ui;

import android.app.Activity;
import android.app.AlertDialog;

import dev.peanuts.PeanutsPrefs;
import dev.peanuts.build.GameEnv;

/**
 * Before Play: a game known to stop at boot without the firmware's shared fonts says so, instead of crashing. Android's own fallback font lacks
 * characters such as U+25A1, and Echoes of Wisdom (dm/games/01008CF01BAAC000/README.md) dereferences a null glyph and crashes on the first frame it
 * draws. With the fonts in the app the start passes them (DM_SHARED_FONT: GameActivity.start, dev.peanuts.build.OwnEnv).
 */
final class FontGate {
    private FontGate() {}

    /** Titles that crashed at boot with the fallback font (reports and README notes); other games run without firmware fonts and are never held back */
    private static final String[] NEED_FONTS = {"01008CF01BAAC000", "01006B601380E000"};

    static boolean needs(String titleId) {
        if (titleId != null) for (String t : NEED_FONTS) if (t.equalsIgnoreCase(titleId)) return true;
        return false;
    }

    /** Brings the game's env up to date for a start and says why the game should not start as it is, null when it can (the control interface's Play reports the sentence) */
    static String refusal(Activity a, String titleId, String name) {
        GameEnv.ensureDefaults(a, titleId);   // Peanuts 0.2.1: the fonts' lines too (ensureFonts is folded into it); a retired line is out before this start
        if (PeanutsPrefs.hasFonts(a)) return null;
        return needs(titleId) ? name + " stops at startup with Android's fonts. Add your firmware first (Settings › Console › Firmware), then play." : null;
    }

    /** Runs {@code go} at once when the game can start; else a dialog with "Choose firmware…" and "Play anyway" (which runs it) */
    static void check(Activity a, String titleId, String name, Runnable go) {
        String why = refusal(a, titleId, name);
        if (why == null) { go.run(); return; }
        new AlertDialog.Builder(a).setTitle(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_firmware_needed))
                .setMessage(why)
                .setPositiveButton(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_choose_firmware), (d, w) -> LibrarySettings.pickFirmwareSource(a))
                .setNeutralButton(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_play_anyway), (d, w) -> go.run())
                .setNegativeButton(dev.nxnative.android.Tx.s(dev.nxnative.android.R.string.ui_cancel), null).show();
    }
}
