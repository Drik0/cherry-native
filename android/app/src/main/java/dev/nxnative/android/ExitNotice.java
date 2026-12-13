package dev.nxnative.android;

import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * Why the game's process (":game") ended, in one plain sentence for the launcher's notice (ExitWatch; pure Java: dm/tools/tests/test_android_exitnotice.py runs it on
 * the JVM). Three sources are combined: the run's exit record (last-exit.txt in the app's files: GameActivity writes "state=running" at the start and "state=stopped"
 * on Stop; the uncaught-exception handler appends "state=java", nxlaunch.c's signal handler "state=native", the host's return "state=host_exit"), Android's
 * ApplicationExitInfo for that process, and the end of the run's log (the host's "CRASH sig=", "FATAL" and "GPU hang" lines). Keys are "key=value" lines, the last of a
 * key wins (the record is only appended to).
 */
final class ExitNotice {
    private ExitNotice() {}

    // ApplicationExitInfo.REASON_* (the values Android documents), mirrored so this class needs no Android
    static final int UNKNOWN = 0, EXIT_SELF = 1, SIGNALED = 2, LOW_MEMORY = 3, CRASH = 4, CRASH_NATIVE = 5, ANR = 6, INITIALIZATION_FAILURE = 7, PERMISSION_CHANGE = 8,
            EXCESSIVE_RESOURCE_USAGE = 9, USER_REQUESTED = 10, USER_STOPPED = 11, DEPENDENCY_DIED = 12, OTHER = 13, FREEZER = 14, PACKAGE_STATE_CHANGE = 15, PACKAGE_UPDATED = 16;
    /** No ApplicationExitInfo was found for the run's process */
    static final int NONE = -1;

    static String TITLE() { return Words.s("err_the_game_stopped_unexpectedly", "The game stopped unexpectedly"); }
    static String MEANING_TITLE() { return Words.s("err_what_it_means", "What it means"); }

    static String JAVA() { return Words.s("err_the_app_ran_into_an", "The app ran into an error and had to close the game."); }
    static String NATIVE() { return Words.s("err_the_game_ran_into_an", "The game ran into an error and crashed."); }
    static String FATAL() { return Words.s("err_the_game_reached_something_the", "The game reached something the app cannot handle yet, so it was stopped."); }
    static String GPU() { return Words.s("err_the_gpu_driver_stopped_responding", "The GPU driver stopped responding, so the game had to close."); }
    static String MEMORY() { return Words.s("err_android_closed_it_the_phone", "Android closed it: the phone ran out of memory. Closing other apps before playing can help."); }
    static String MEMORY_BG() { return Words.s("err_android_closed_it_while_it", "Android closed it while it was in the background: the phone ran out of memory. Unsaved progress is lost."); }
    static String KILLED() { return Words.s("err_android_closed_it_without_saying", "Android closed it without saying why. This is often for memory: closing other apps before playing can help."); }
    static String ANR_TEXT() { return Words.s("err_android_closed_it_because_it", "Android closed it because it stopped responding."); }
    static String RESOURCES() { return Words.s("err_android_closed_it_for_using", "Android closed it for using too much of the phone's resources."); }
    static String PERMISSION() { return Words.s("err_android_closed_it_because_one", "Android closed it because one of the app's permissions changed."); }
    static String HOST_ERROR() { return Words.s("err_the_game_ended_with_an", "The game ended with an error."); }
    // DEF-B M3: the host's own ends with a reason (exit record why=): rc 79 no swapchain the GPU driver takes (vka_present.c swfb_exit), rc 78 Vulkan below 1.3 (vka_dev.c vk13_exit)
    static String SWAPCHAIN() { return Words.s("err_swapchain_refused", "The GPU driver cannot show the game's picture on this phone (it refused every way to make the screen), so the game was closed instead of running with no image. Pick another GPU driver in the game's settings (Driver)."); }
    static String VULKAN13() { return Words.s("err_vulkan13_needed", "The GPU driver is older than Vulkan 1.3, which the game needs, so it was closed. Pick or import another GPU driver in the game's settings (Driver)."); }
    static String UNKNOWN_TEXT() { return Words.s("err_it_closed_without_saying_why", "It closed without saying why."); }

    /** The record's keys (last value wins); an empty map for no record */
    static Map<String, String> parse(String text) {
        Map<String, String> m = new HashMap<>();
        if (text == null) return m;
        for (String l : text.split("\n")) {
            int eq = l.indexOf('=');
            if (eq > 0) m.put(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
        }
        return m;
    }

    /** The record has an end to tell about: a run that was not stopped by the player, not yet shown */
    static boolean pending(Map<String, String> rec) {
        String st = rec.get("state");
        return st != null && !st.equals("stopped") && !"1".equals(rec.get("shown"));
    }

    /** The pid of the game the record says runs now when it is title (the game the launcher started last), else -1: another title, a run that was stopped or
     *  ended, no pid (GameReturn: the app's icon goes back only to the game that was started) */
    static int runningPid(Map<String, String> rec, String title) {
        if (title == null || !title.equalsIgnoreCase(rec.get("title")) || !"running".equals(rec.get("state"))) return -1;
        try { int pid = Integer.parseInt(rec.getOrDefault("pid", "")); return pid > 0 ? pid : -1; }
        catch (NumberFormatException e) { return -1; }
    }

    /** Whether the record's own state says enough without Android's exit reason (a crash the app saw itself) */
    static boolean selfExplained(Map<String, String> rec) {
        String st = rec.get("state");
        return "java".equals(st) || "native".equals(st) || "host_exit".equals(st);
    }

    /** PEANUTS: phones without low-memory kill reporting can record the kill as SIGKILL instead. */
    static boolean reducePackWorkers(int reason, int status, boolean reportsMemoryKills) {
        return reducePackWorkers(reason, status, reportsMemoryKills, null);
    }

    /** PEANUTS: also step down on a native allocator OOM abort (CRASH_NATIVE with an out-of-memory tombstone abort_message). */
    static boolean reducePackWorkers(int reason, int status, boolean reportsMemoryKills, String abortMessage) {
        if (reason == LOW_MEMORY || (reason == SIGNALED && status == 9 && !reportsMemoryKills)) return true;
        if (reason != CRASH_NATIVE || abortMessage == null) return false;
        // Scudo words it "(error desc=Out of memory)", older Scudo "(NO MEMORY) requesting 4KB" (both in build logs of #2563 and #2600)
        String m = abortMessage.toLowerCase(Locale.ROOT);
        return m.contains("out of memory") || m.contains("no memory");
    }

    /** An end Android reports as for memory: its low-memory reason, or a kill whose description names the low-memory killer */
    static boolean memoryKill(int reason, String desc) {
        if (reason == LOW_MEMORY) return true;
        String d = desc == null ? "" : desc.toLowerCase(Locale.ROOT);
        return d.contains("lmk") || d.contains("low memory") || d.contains("lowmemory") || d.contains("oom");
    }

    /**
     * The sentence for a run's end, or null when there is nothing to tell (the player stopped it, swiped it away, the app was updated, the game ended by itself).
     * reason / status / desc: the process's ApplicationExitInfo (reason NONE without one); background: Android's importance for it was below visible; logTail: the
     * end of the run's log ("" without one)
     */
    static String cause(Map<String, String> rec, int reason, int status, String desc, boolean background, String logTail) {
        if (!pending(rec)) return null;
        String st = rec.get("state"), log = logTail == null ? "" : logTail;
        boolean gpu = log.contains("GPU hang") || log.contains("VK_ERROR_DEVICE_LOST") || log.contains("device lost");
        boolean crashLine = log.contains("CRASH sig="), fatal = log.contains("FATAL ");
        boolean oomLine = log.toLowerCase(Locale.ROOT).contains("out of memory");
        // What the player did or an update: no notice
        if (reason == USER_REQUESTED || reason == USER_STOPPED || reason == PACKAGE_UPDATED || reason == PACKAGE_STATE_CHANGE) return null;
        if (gpu) return GPU();
        if ("java".equals(st) || reason == CRASH) return JAVA();
        if ("native".equals(st) || reason == CRASH_NATIVE || crashLine) {
            if (oomLine) return MEMORY();
            return fatal ? FATAL() : NATIVE();   // die(): a FATAL() line, then abort
        }
        if ("host_exit".equals(st)) {
            String rc = rec.get("rc");
            if ("79".equals(rc)) return SWAPCHAIN();   // DEF-B M3
            if ("78".equals(rc)) return VULKAN13();
            return rc == null || rc.equals("0") ? null : HOST_ERROR();
        }
        // state=running: the process ended without the app seeing it
        if (memoryKill(reason, desc)) return background ? MEMORY_BG() : MEMORY();
        switch (reason) {
            case ANR: return ANR_TEXT();
            case EXCESSIVE_RESOURCE_USAGE: return RESOURCES();
            case PERMISSION_CHANGE: return PERMISSION();
            case SIGNALED: return status == 9 ? (background ? MEMORY_BG() : KILLED()) : NATIVE();   // SIGKILL from the system, else a crash signal
            case EXIT_SELF:
                if (status >= 128 + 1 && status < 128 + 32) return NATIVE();   // the host's crash path ends with _exit(128 + signal)
                if (fatal) return FATAL();
                if (status != 0) return HOST_ERROR();
                return log.contains("graceful exit") ? null : UNKNOWN_TEXT();   // the game's own exit (dm_host_shutdown) ends with 0 after "graceful exit"
            case NONE: case UNKNOWN: case OTHER: case FREEZER: case DEPENDENCY_DIED: case INITIALIZATION_FAILURE: default:
                return fatal ? FATAL() : UNKNOWN_TEXT();
        }
    }

    /** DEF-B M5: ApplicationExitInfo's reason by name (REASON_*) */
    static String reasonName(int r) {
        switch (r) {
            case EXIT_SELF: return "exit_self"; case SIGNALED: return "signaled"; case LOW_MEMORY: return "low_memory"; case CRASH: return "crash"; case CRASH_NATIVE: return "crash_native";
            case ANR: return "anr"; case INITIALIZATION_FAILURE: return "initialization_failure"; case PERMISSION_CHANGE: return "permission_change"; case EXCESSIVE_RESOURCE_USAGE: return "excessive_resource_usage";
            case USER_REQUESTED: return "user_requested"; case USER_STOPPED: return "user_stopped"; case DEPENDENCY_DIED: return "dependency_died"; case OTHER: return "other";
            case FREEZER: return "freezer"; case PACKAGE_STATE_CHANGE: return "package_state_change"; case PACKAGE_UPDATED: return "package_updated"; default: return "unknown";
        }
    }

    /** DEF-B M5: the log line for Android's exit info of a run (ExitWatch.noteInLog), what a run with no CRASH line was ended by; a signal by name for SIGNALED */
    static String exitInfoLine(int reason, int status, int importance, long pssKb, long rssKb, String desc, long whenMs) {
        String sig = reason == SIGNALED ? (status == 9 ? " (SIGKILL: from outside the process, the low-memory killer or the system)" : status == 6 ? " (SIGABRT)" : status == 11 ? " (SIGSEGV)" : "") : "";
        return "[exit] Android's exit info for this run's process: reason " + reason + " " + reasonName(reason) + ", status " + status + sig + ", importance " + importance
                + ", PSS " + pssKb / 1024 + " MB, RSS " + rssKb / 1024 + " MB, at " + whenMs + (desc == null || desc.isEmpty() ? "" : ", \"" + desc.replace('\n', ' ') + "\"")
                + " (written by the launcher at its next look)";
    }

    /** The notice's text: the game's name and the sentence, then where to find the details */
    static String message(String name, String cause) { return message(name, cause, null); }

    /** The same with the log's likely cause (LogDigest.likely: what a line of the log means, from dm/tools/log_rules.tsv), when one was found */
    static String message(String name, String cause, String likely) {
        String n = name == null || name.isEmpty() || name.equals("null") ? "The game" : name;
        return n + ": " + cause + (likely == null || likely.isEmpty() ? "" : "\n\nLikely cause: " + likely) + Words.s("err_n_nshare_log_sends_the", "\n\nShare log sends the log of that run, which says more.");
    }

    /** The "What it means" dialog text: the plain-words meaning, with the technical cause below it */
    static String meaningMessage(String meaning, String cause) {
        if (meaning == null || meaning.isEmpty()) return cause == null ? "" : cause;
        if (cause == null || cause.isEmpty() || cause.equals(meaning)) return meaning;
        return meaning + "\n\n" + cause;
    }

    static String meaningMessage(String meaning) { return meaningMessage(meaning, null); }
    static String meaning(String meaning, String cause) { return meaningMessage(meaning, cause); }

    /** The log's block for an uncaught Java exception: "[RED] crash: " before every line of the trace, at most maxLines lines */
    static String crashBlock(String thread, String trace, int maxLines) {
        StringBuilder b = new StringBuilder("[RED] crash: uncaught exception on thread ").append(thread).append(Words.s("err_the_game_process_ends_n", ", the game process ends\n"));
        String[] l = trace == null ? new String[0] : trace.replace("\r", "").split("\n");
        int n = 0;
        for (String s : l) {
            if (s.trim().isEmpty()) continue;
            if (n++ == maxLines) { b.append("[RED] crash: ... ").append(l.length - maxLines).append(" more lines\n"); break; }
            b.append("[RED] crash: ").append(s).append('\n');
        }
        return b.toString();
    }

    /** The record's line for an uncaught exception: its class and message on one line, no line breaks */
    static String exceptionLine(String cls, String msg) {
        String s = msg == null ? cls : cls + ": " + msg;
        return s.replace('\n', ' ').replace('\r', ' ');
    }
}
