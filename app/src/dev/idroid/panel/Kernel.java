package dev.idroid.panel;

import android.content.Context;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.Socket;

/**
 * iOS on this device: ikernel (the native library libikernel.so of this package, an
 * executable) running the firmware in the app's data directory, launchd first. Its
 * processes are children of the app's process and share its identity and sandbox. So is
 * the GPU's host (Gpu), started before them where the device has a GPU for it.
 */
final class Kernel {
    private static final String TAG = "iDroid";
    private static Process process;  // the first ikernel process (launchd), if this app process started it

    enum State { NO_FIRMWARE, RUNNING, FAILED }

    private Kernel() { }

    static File home(Context c) {
        return c.getFilesDir();
    }

    /**
     * iDroid-Lite: a shared cache prepared before corecrypto was kept as built (lite.4 and
     * earlier) fails corecrypto's self test at boot; without this mark (tools/fwprep cache.go)
     * the firmware counts as absent, and the guide downloads and prepares it again.
     */
    static final String LITE_CACHE_MARK =
            "root/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld/idroid-lite-cache-2";

    /**
     * iDroid-Lite: fixes to a prepared cache made in place (`fwprep cache -patch-only`), once,
     * at the next boot, with no new download: lite.11 makes the auth checks after xpac pass
     * for sentinels again (SpringBoard's libdispatch brk loop).
     */
    static final String LITE_PATCH_MARK =
            "root/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld/idroid-lite-patch-3";

    private static void patchCache(Context c, File home) {
        File mark = new File(home, LITE_PATCH_MARK);
        if (mark.exists()) return;
        File fwprep = new File(c.getApplicationInfo().nativeLibraryDir, "libfwprep.so");
        try {
            Process p = new ProcessBuilder(fwprep.getPath(), "cache", "-patch-only", mark.getParent())
                    .redirectErrorStream(true)
                    .redirectOutput(new File(home, "fwprep-patch.log"))
                    .start();
            if (p.waitFor(10, java.util.concurrent.TimeUnit.MINUTES) && p.exitValue() == 0) mark.createNewFile();
            else Log.w(TAG, "cache patch failed (files/fwprep-patch.log)");
        } catch (IOException e) {
            Log.w(TAG, "cannot patch the cache", e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    /**
     * iDroid-Lite: iconservicesagent's icon store (index and data, mmapped) is left
     * inconsistent by a crash or a failed reset (lite.11: a crash loop on a bad bucket count,
     * blank icons). Removed at every boot, before iOS starts; iOS builds it again.
     */
    private static void resetIconCache(File var, StringBuilder report) {
        java.util.List<File> parents = new java.util.ArrayList<>();
        parents.add(new File(var, "mobile/Library/Caches"));
        parents.add(new File(var, "root/Library/Caches"));
        File[] groups = new File(var, "containers/Shared/SystemGroup").listFiles();
        if (groups != null) for (File g : groups) parents.add(new File(g, "Library/Caches"));
        for (File p : parents) {
            File[] kids = p.listFiles();
            if (kids == null) continue;
            for (File k : kids) {
                String n = k.getName();
                if (n.equals("com.apple.IconsCache") || n.startsWith("com.apple.iconservices")) {
                    boolean ok = deleteTree(k);
                    report.append("lite: icon cache reset: ").append(k.getPath().substring(var.getPath().length()))
                            .append(ok ? "" : " (not all removed)").append('\n');
                }
            }
        }
    }

    private static boolean deleteTree(File f) {
        boolean ok = true;
        if (f.isDirectory() && !isLink(f)) {
            File[] kids = f.listFiles();
            if (kids != null) for (File k : kids) ok &= deleteTree(k);
        }
        return f.delete() && ok;
    }

    private static boolean isLink(File f) {
        try {
            return android.system.Os.lstat(f.getPath()).st_mode / 0010000 == 012;
        } catch (ErrnoException e) {
            return false;
        }
    }

    /**
     * iDroid-Lite: drawing on the CPU, the blur (Reduce Transparency) and the motion
     * (Reduce Motion) cost the most. Both on by default, as a managed preference of the user
     * (as fwprep sets SBDontLockEver); the file "lite-effects" beside the root keeps iOS's own.
     */
    private static void writeLiteDefaults(File var, StringBuilder report) {
        File f = new File(var, "Managed Preferences/mobile/com.apple.Accessibility.plist");
        if (new File(var.getParentFile().getParentFile().getParentFile(), "lite-effects").exists()) {
            if (f.delete()) report.append("lite: effects as iOS sets them\n");
            return;
        }
        String xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                + "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                + "<plist version=\"1.0\">\n<dict>\n"
                + "\t<key>EnhancedBackgroundContrastEnabled</key>\n\t<true/>\n"
                + "\t<key>ReduceMotionEnabled</key>\n\t<true/>\n"
                + "</dict>\n</plist>\n";
        f.getParentFile().mkdirs();
        try (java.io.FileWriter w = new java.io.FileWriter(f, false)) {
            w.write(xml);
            report.append("lite: Reduce Transparency and Reduce Motion on\n");
        } catch (IOException e) {
            report.append("lite: cannot write ").append(f.getName()).append(": ").append(e.getMessage()).append('\n');
        }
    }

    /** Is the firmware's root file system in place (scripts/demo.sh puts it there)? */
    static boolean hasFirmware(Context c) {
        return new File(home(c), "root/sbin/launchd").exists() && new File(home(c), LITE_CACHE_MARK).exists();
    }

    /** Boots iOS unless it is running already (from this or an earlier app process). */
    static synchronized State boot(Context c) {
        if (!hasFirmware(c)) return State.NO_FIRMWARE;
        if (process != null && process.isAlive()) return State.RUNNING;
        if (panelAnswers()) return State.RUNNING;
        killAll();  // what is left of a boot that no longer serves the panel
        File home = home(c);
        HomeReady.forget(c);  // the new system says again when its Home Screen is up
        String ikernel = c.getApplicationInfo().nativeLibraryDir + "/libikernel.so";
        java.util.List<String> cmd = new java.util.ArrayList<>();
        cmd.add(ikernel);
        cmd.add("--root");
        cmd.add(new File(home, "root").getPath());
        patchCache(c, home);  // before anything maps the cache
        StringBuilder report = new StringBuilder();
        resetIconCache(new File(home, "root/private/var"), report);
        writeLiteDefaults(new File(home, "root/private/var"), report);
        GuestFiles.install(c, new File(home, "root"));  // the speaker's driver, the app installer
        java.util.List<String> gpu = Gpu.start(c, home);  // hardware rendering, where the GPU's host starts
        cmd.addAll(gpu);
        // iDroid-Lite: drawing on the CPU, 30 pictures a second leave the processor to the
        // rest of iOS (ikernel.args, after this, may say otherwise: the last --refresh wins).
        if (gpu.isEmpty()) java.util.Collections.addAll(cmd, "--refresh", "30");
        cmd.addAll(lines(new File(home, "ikernel.args")));
        java.util.List<String> program = lines(new File(home, "ikernel.run"));
        if (program.isEmpty()) cmd.add("/sbin/launchd"); else cmd.addAll(program);
        try {
            File log = new File(home, "ikernel.log");
            try (java.io.FileWriter w = new java.io.FileWriter(log, false)) {
                w.write(report.toString());
            }
            process = new ProcessBuilder(cmd)
                    .directory(home)
                    .redirectErrorStream(true)
                    .redirectOutput(ProcessBuilder.Redirect.appendTo(log))
                    .start();
            Log.i(TAG, "booted: " + ikernel);
            return State.RUNNING;
        } catch (IOException e) {
            Log.e(TAG, "cannot start ikernel", e);
            return State.FAILED;
        }
    }

    /**
     * For debugging, two files beside the root, absent normally, one argument per line:
     * ikernel.args, options for ikernel (tracing and the like), and ikernel.run, a guest
     * program and its arguments to run instead of launchd (a test, in the app's sandbox).
     * (A third, gpu-host.args, is the GPU's host's: Gpu.)
     */
    static java.util.List<String> lines(File f) {
        java.util.List<String> args = new java.util.ArrayList<>();
        if (!f.exists()) return args;
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(f))) {
            for (String line; (line = r.readLine()) != null; )
                if (!line.trim().isEmpty()) args.add(line.trim());
        } catch (IOException e) {
            Log.w(TAG, "cannot read " + f, e);
        }
        return args;
    }

    /** iDroid-Lite: the exit code of the ikernel this app process started, once it has ended; else null. */
    static synchronized Integer exitCode() {
        if (process == null || process.isAlive()) return null;
        return process.exitValue();
    }

    /** Powers the phone off: ends every guest process. */
    static synchronized void shutdown() {
        killAll();
        process = null;
    }

    private static boolean panelAnswers() {
        try (Socket s = new Socket()) {
            s.connect(new InetSocketAddress("127.0.0.1", PanelLink.PORT), 300);
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    /**
     * Every guest process is an ikernel process of this app (others are not visible in
     * /proc); the GPU's host and its helpers go with them.
     */
    private static void killAll() {
        File[] entries = new File("/proc").listFiles();
        if (entries == null) return;
        int self = android.os.Process.myPid();
        for (File e : entries) {
            int pid;
            try {
                pid = Integer.parseInt(e.getName());
            } catch (NumberFormatException x) {
                continue;
            }
            if (pid == self) continue;
            try {
                String exe = Os.readlink("/proc/" + pid + "/exe");
                boolean ours = exe.endsWith("/libikernel.so");
                for (String program : Gpu.PROGRAMS) ours |= exe.endsWith("/" + program);
                if (ours) android.os.Process.killProcess(pid);
            } catch (ErrnoException x) {
                // not ours, or gone
            }
        }
    }
}
