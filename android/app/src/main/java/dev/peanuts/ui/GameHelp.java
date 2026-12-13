package dev.peanuts.ui;

import java.util.Collections;
import java.util.HashMap;
import java.util.Map;

/**
 * What each row of a game's page does, for the bottom screen's explanation of the row the focus is on (GamePage; the game's page in areas). Keyed by the
 * row's title as upstream builds it (GameAreas has the same titles). For this game only: a value set on the page wins over Settings for this game.
 * Plain Java, no Android: peanuts/tests/test_game_page.py runs GameHelpJvmTest on it.
 */
public final class GameHelp {
    private GameHelp() {}

    private static final Map<String, String> ALL;

    static {
        Map<String, String> m = new HashMap<>();
        // Graphics
        // 298 item 3: the Switch 2 rows' help (GameAreas)
        m.put("Performance 60", "Sets the picture and speed for 60 fps: Handheld, lighter detail and a shorter draw distance.");
        m.put("Fidelity 30", "Sets the picture and speed for 30 fps with more detail: Dock, mesh shaders and precise occlusion.");
        m.put("Low End 30", "Sets the lightest picture at 30 fps, for weaker phones or phones with 8 GB of RAM.");
        m.put("Recommended", "Uses the settings this phone was measured with for this game.");
        m.put("Custom", "Keeps the settings you picked yourself for this game.");
        m.put("Mode", "Docked draws as on a TV, Handheld as on the console's own screen, which is lighter.");
        m.put("VRS", "Shades some parts of the picture at a lower rate to save GPU time. Light is hard to see.");
        m.put("Game upscaler (DLSS)", "The upscaler the game itself asks for, done here with a stand in. It sets how much the game draws before it is scaled up.");
        m.put("Screen scaling", "How the finished picture is scaled to the screen.");
        m.put("Screen sharpness", "How much the scaling to the screen sharpens the picture.");
        m.put("Picture size", "How much of the screen the picture fills.");
        m.put("Low RAM mode", "For phones with 6 GB or less. Uses a simple scaler and keeps the texture cache small so the game is not closed for memory.");
        m.put("Overlay", "The numbers drawn over the game: frame rate, temperature and more.");
        m.put("Building shaders label", "Whether the game shows a small label while it builds shaders.");
        m.put("Automatic mesh shaders", "Turns the game's mesh shaders on or off by the preset in use.");
        m.put("Frame generation", "Adds made up frames between the game's own, so motion looks smoother. It adds a little delay.");
        m.put("Keep GPU clock up", "Asks the phone to keep the GPU clock high while the game runs. Smoother, warmer.");
        m.put("Cover image", "The picture shown for this game in the library.");
        m.put("Banner", "The wide picture shown for this game at the top of its page.");
        m.put("On-screen controls", "Whether the touch buttons show over the game.");
        m.put("On-screen controls look", "The size and look of the touch buttons.");
        m.put("Controller panel", "How a controller opens the in-game menu.");
        m.put("Xbox button labels", "Swaps A with B and X with Y, for a controller with Xbox labels.");
        m.put("Screen rotation", "Which ways the game turns with the phone.");
        m.put("Shaders", "The game's shader library: build it now, or see how many it has.");
        m.put("Shaders while playing", "Builds the shaders the game still lacks while you play. A scene may look unfinished the first time.");
        m.put("Shader check skipped", "The quick shader check was skipped for this build. Run it again here.");
        m.put("Title ID", "The game's title ID, for bug reports.");
        m.put("Occlusion", "How the game skips what is hidden. Precise looks more faithful and costs a little speed.");
        m.put("Ground plants and stones", "How many small plants and stones the ground shows. Fewer is lighter.");
        m.put("Optimize the game's computes", "Runs some of the game's compute work in a cheaper way.");
        m.put("Two frames in flight at 60 (experimental)", "Lets the GPU start the next frame before the last one is shown. Smoother at 60, a little more delay.");
        m.put("GPU clock floor", "The lowest clock the GPU may drop to while the game runs. Automatic follows the preset.");
        m.put("Keep the CPU awake", "Keeps the game's main threads from sleeping between frames. Steadier, warmer.");
        m.put("Memory use", "Low End keeps less in memory, for phones with 8 GB of RAM.");
        m.put("Draw distance", "How far the game draws the world. Shorter is lighter.");
        m.put("Fog at the cut", "Puts fog where the draw distance ends, so the cut is not seen.");
        m.put("Foliage distance", "How far grass and leaves are drawn.");
        m.put("Automatic distance", "Shortens the draw distance by itself when a scene is heavy.");
        m.put("Restore Zelda defaults", "Puts every setting of this game back to the values it came with.");
        m.put("Incremental push descriptors", "Sends only the descriptors that changed between draws. For testers.");
        m.put("Occlusion without queries", "Answers every occlusion query with visible instead of asking the GPU. For testers.");
        m.put("Passes in one piece", "Does not split long render passes into chunks. For testers.");
        m.put("Automatic GPU clock floor", "A GPU clock floor at a cap of 30 or less and the system governor at 60. For testers.");
        m.put("Automatic busy wait", "Waits for the frame's time by spinning when the frame is late. For testers.");
        m.put("GPU profile at spikes", "Writes a GPU profile to the log when a frame takes too long. For testers.");
        m.put("NaN guard", "Stops broken numbers in shaders from spreading over the picture. For testers.");
        m.put("Two frames in flight at 30", "Lets the GPU start the next frame early at 30 fps. For testers.");
        m.put("Dispatch order", "The order compute work is sent to the GPU in. For testers.");
        m.put("Compute 9e6b as 8x4x2", "Runs one of the game's compute shaders in another shape. For testers.");
        m.put("Mesh: direct payload", "Reads the mesh payload in place with no copy. For testers.");
        m.put("Memory page index", "Uses a page index for shader memory. For testers.");
        m.put("Depth-only passes without colour", "Does not bind colour targets a pass does not write. For testers.");
        m.put("Barriers by attachment", "Makes an attachments only pass wait for graphics only. For testers.");
        m.put("Free images of finalized pools", "Frees images nothing uses any more. For testers.");
        m.put("Temporal GSR2 (Qualcomm)", "Qualcomm's temporal upscaler, from a smaller picture. For testers.");
        m.put("Import pipeline keys", "Brings in a file of pipeline keys, so fewer shaders stutter the first time.");
        m.put("Export pipeline keys", "Saves this game's pipeline keys to a file.");
        m.put("Pipeline prewarm", "Builds known pipelines before the game needs them.");
        m.put("Presentation sharpness", "How much the last step before the screen sharpens the picture.");
        m.put("Fast FP16 shader math", "Runs shader math at half precision where the driver allows. Faster, may show banding.");
        m.put("GPU driver", "The Vulkan driver this game runs on. A driver picked here is for this game only; Default follows Settings.");
        m.put("Resolution", "The size the game draws at. Higher is sharper and needs more of the GPU. From the next start.");
        m.put("Window", "The size of the game's window, set apart from its 3D scene. For testers.");
        m.put("3D scene", "The size of the game's 3D scene inside its window. Menus and text stay sharp. From the next start.");
        m.put("Upscaling quality", "How much of the picture the game draws before it is scaled up. Higher is sharper and slower.");
        m.put("Graphics quality", "The game's own quality for its effects and detail.");
        m.put("Console mode", "Docked draws as on a TV, up to 1080p. Handheld draws as on the Switch's own screen, which is lighter, and turns on its touch screen.");
        m.put("Resolution scale", "Draws the game's picture at a multiple of the size it asks for. Above 1x is sharper and heavier, below 1x is lighter. From the next start.");
        m.put("Upscaler", "How the game's picture is scaled up to the screen. FSR and SGSR also sharpen it. It changes at once in a running game.");
        m.put("Motion clarity", "How much of the frames before the upscaler keeps. Steady hides shimmer, Clear shows less ghosting.");
        m.put("Sharpness", "How strongly the upscaler sharpens the picture. Higher is crisper and can show hard edges.");
        m.put("Temporal sharpness", "How strongly the upscaler sharpens the picture. Higher is crisper and can show hard edges.");
        m.put("FSR sharpness", "How strongly FSR sharpens the picture. Higher is crisper and can show hard edges.");
        m.put("Display", "Fit keeps the game's shape with bars at its sides, Stretch fills the screen, and Fill lets a game that can draw for this screen's shape fill it.");
        m.put("Aspect ratio", "A wider picture where the game can draw one. From the next start.");
        m.put("Frame rate cap", "The highest frame rate this game runs at. A lower cap saves battery and keeps the device cooler. It changes at once in a running game.");
        m.put("Hold 60 fps", "Keeps the game at 60 when a frame is late, instead of dropping to 30.");
        m.put("Full game speed", "Keeps the game at its normal speed when the frame rate drops. Off, it slows down with the frame rate, as on the console.");
        m.put("Dynamic resolution", "Lets the game draw smaller while a scene is heavy, so its frame rate holds.");
        m.put("Frame generation", "Draws frames between the game's own, for smoother motion with a little more input delay. Needs your Lossless.dll. Default follows Settings.");
        // Game options
        m.put("Switch 2 Edition", "Which game Play starts: the Switch game or its Switch 2 Edition. Both use one save.");
        m.put("Full vegetation", "All grass and foliage, or less of it for less work on the GPU.");
        m.put("Hidden layers off", "Skips layers the picture covers anyway. Faster; turn it off if something is missing from the picture.");
        m.put("Link Play", "Plays together with a PC that hosts the game.");
        m.put("Game language", "The language the game starts in. Default follows the phone's language where the game has it.");
        m.put("Time of day", "The clock the game sees, for its day and night. From the next start.");
        // Controls
        m.put("Rumble", "Lets this game rumble the controller, or the phone when no controller is connected.");
        m.put("Button mapping", "Which button of your controller presses which Switch button, for this game. Default follows Settings.");
        m.put("Motion sensitivity", "How far the phone's gyro turns the aim. From the next start.");
        m.put("amiibo", "Lets this game find your amiibo on Peanuts' own stand. Off, it finds none, as before. Default follows Settings › Users › amiibo. From the next start.");
        // Companion
        m.put("Dual-screen companion", "The second screen's page made for this game: install it, update it or remove it.");
        m.put("Install from file", "Installs a companion for this game from a .dsmod.zip on this device.");
        m.put("Second screen", "Whether the companion shows on the second screen while the game runs.");
        // Saves
        m.put("Back up saves", "Copies the save into a backup you can bring back. The game and its save stay as they are.");
        m.put("Restore saves", "Brings back a backup. The save you have now is backed up first.");
        m.put("Import save", "Takes a save from a .zip or a folder. The save you have now is backed up first.");
        m.put("Copy to another user", "Gives this save to another user of this device. Their save is backed up first.");
        m.put("Delete save data", "Backs the save up, then deletes it, so the game starts from the beginning.");
        // Build: the area's rows of upstream's Prepare
        m.put("Prepare again", "Makes the game's pack again from its dump, for what no longer fits.");
        m.put("Preparing", "The preparation of this game that runs now: forget it, or delete its files.");
        m.put("Export pack…", "Saves the game's pack as one .zip, in a folder you pick.");
        m.put("Import pack…", "Takes a pack from a .zip or a folder. It is checked before it replaces anything.");
        m.put("Folders", "Where the game's files, its pack and its saves are.");
        m.put("Add to home screen", "A shortcut on the phone's home screen that starts this game.");
        // Help
        m.put("Played", "The time you played this game in this app, counted only while it runs.");
        m.put("Share log…", "Sends the newest log of a run or a build of this game, for a bug report.");
        m.put("Share log", "Sends the newest log of a run of this game, for a bug report.");
        m.put("Share build log", "Sends the logs of this game's build in one .zip, for a bug report.");
        // Advanced
        m.put("GPU timing", "What the game's GPU timestamps measure. Per segment lets its dynamic resolution see the real GPU time.");
        m.put("Instanced draws", "Draws repeated meshes as one: less work for the GPU. For testing.");
        m.put("Classic render passes", "Render passes as before dynamic rendering: less work on the CPU with Qualcomm's driver. For testing.");
        m.put("Background pipelines", "Makes the game's pipelines in the background: a short pop-in instead of a stutter.");
        m.put("RAM saver", "Keeps texture data in a file instead of compressed memory. Needs gigabytes free.");
        m.put("Use fast cores", "Keeps the game's busiest threads off the small cores. Faster, and a little warmer.");
        m.put("Pause on return", "When you come back to the game from another app, it waits paused until a tap.");
        m.put("Advanced switches", "Every switch the app's host has for this game, by area, with a search. Each starts at Auto.");
        m.put("Extra environment", "Lines for the game's environment, for testers.");
        ALL = Collections.unmodifiableMap(m);
    }

    /** Rows that do something (a backup, a build, a share), whose value line says what they do rather than how they are set: the second screen shows no "Now" for them */
    private static final java.util.Set<String> ACTIONS = new java.util.HashSet<>(java.util.Arrays.asList(
            "Back up saves", "Restore saves", "Import save", "Copy to another user", "Delete save data", "Prepare again", "Preparing",
            "Export pack…", "Import pack…", "Install from file", "Folders", "Add to home screen", "Share log…", "Share log", "Share build log"));

    /** Whether the row does something rather than hold a setting */
    public static boolean action(String title) { return title != null && ACTIONS.contains(title.trim()); }

    /** What the row does, null for a row this table does not know */
    public static String of(String title) { return title == null ? null : ALL.get(title.trim()); }

    /** Every title with help, for the test */
    static java.util.Set<String> titles() { return ALL.keySet(); }
}
