package dev.idroid.panel;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.RandomAccessFile;

/**
 * iDroid-Lite: while iOS is not on the panel, the last lines of ikernel.log under it, whether
 * ikernel is still running, and a Share logs button (the logs as text, to any app), so a
 * boot that hangs or ends can be told apart and sent on without root or adb.
 * Once iOS is on the panel a small Logs chip stays in the top corner: a tap pins the
 * log over iOS (and unpins it), so logs can still be read and shared after iOS shows.
 */
final class LogPanel {
    private static final long SHOW_AFTER_MS = 15_000, EVERY_MS = 2_000;
    private static final int TAIL_LINES = 14;

    private final Activity activity;
    private final PanelView panel;
    private final LinearLayout box;
    private final TextView state, tail;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private long startedAt;
    private final Button chip;
    private boolean running, pinned;

    LogPanel(Activity a, PanelView panel, FrameLayout root) {
        this.activity = a;
        this.panel = panel;
        box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackgroundColor(0xCC000000);
        int pad = dp(12);
        box.setPadding(pad, pad, pad, pad);
        state = new TextView(a);
        state.setTextColor(0xFFFFD54F);
        state.setTextSize(13);
        tail = new TextView(a);
        tail.setTextColor(0xFFBDBDBD);
        tail.setTextSize(10);
        tail.setTypeface(Typeface.MONOSPACE);
        tail.setMaxLines(TAIL_LINES);
        Button share = new Button(a);
        share.setText(R.string.share_logs);
        share.setAllCaps(false);
        share.setOnClickListener(v -> share());
        Button save = new Button(a);
        save.setText("\u25BC");  // the full log, uncut, as a .txt in Downloads
        save.setContentDescription("Save full log to Downloads");
        save.setOnClickListener(v -> saveFull());
        LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.addView(share, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        row.addView(save, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        box.addView(state);
        box.addView(tail);
        box.addView(row, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        box.setVisibility(View.GONE);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        root.addView(box, lp);
        chip = new Button(a);
        chip.setText("Logs");
        chip.setAllCaps(false);
        chip.setTextSize(11);
        chip.setTextColor(0xFFFFD54F);
        chip.setBackgroundColor(0x99000000);
        chip.setMinHeight(0);
        chip.setMinimumHeight(0);
        chip.setPadding(dp(10), dp(4), dp(10), dp(4));
        chip.setOnClickListener(v -> { pinned = !pinned; tick(); });
        chip.setVisibility(View.GONE);
        FrameLayout.LayoutParams cp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
        cp.topMargin = dp(36);
        cp.rightMargin = dp(8);
        root.addView(chip, cp);
    }

    void start() {
        startedAt = System.currentTimeMillis();
        running = true;
        handler.post(this::tick);
    }

    void stop() {
        running = false;
        handler.removeCallbacksAndMessages(null);
    }

    private void tick() {
        if (!running) return;
        handler.removeCallbacksAndMessages(null);
        boolean ios = panel.showsIos();
        boolean late = System.currentTimeMillis() - startedAt >= SHOW_AFTER_MS;
        boolean show = late && (!ios || pinned);
        box.setVisibility(show ? View.VISIBLE : View.GONE);
        chip.setVisibility(late && ios ? View.VISIBLE : View.GONE);
        if (show) box.bringToFront();
        chip.setText(show ? "Hide logs" : "Logs");
        chip.bringToFront();
        if (show) {
            File log = new File(Kernel.home(activity), "ikernel.log");
            Integer exit = Kernel.exitCode();
            long secs = (System.currentTimeMillis() - startedAt) / 1000;
            String s = exit != null
                    ? activity.getString(R.string.log_kernel_ended, exit)
                    : activity.getString(R.string.log_kernel_running, secs / 60, secs % 60, log.length() / 1024);
            state.setText(s);
            tail.setText(lastLines(log, TAIL_LINES, 8 * 1024));
        }
        handler.postDelayed(this::tick, EVERY_MS);
    }

    /** The whole ikernel.log, uncut, after the same header and event summary as Share logs. */
    private void saveFull() {
        File home = Kernel.home(activity);
        File log = new File(home, "ikernel.log");
        String name = "idroid-lite-log-" + new java.text.SimpleDateFormat("yyyyMMdd-HHmmss", java.util.Locale.US)
                .format(new java.util.Date()) + ".txt";
        String where;
        try {
            java.io.OutputStream out;
            if (android.os.Build.VERSION.SDK_INT >= 29) {
                android.content.ContentValues cv = new android.content.ContentValues();
                cv.put(android.provider.MediaStore.MediaColumns.DISPLAY_NAME, name);
                cv.put(android.provider.MediaStore.MediaColumns.MIME_TYPE, "text/plain");
                cv.put(android.provider.MediaStore.MediaColumns.RELATIVE_PATH, android.os.Environment.DIRECTORY_DOWNLOADS);
                android.net.Uri uri = activity.getContentResolver().insert(
                        android.provider.MediaStore.Downloads.EXTERNAL_CONTENT_URI, cv);
                if (uri == null) throw new java.io.IOException("no Downloads entry");
                out = activity.getContentResolver().openOutputStream(uri);
                where = "Downloads/" + name;
            } else {
                File dir = activity.getExternalFilesDir(android.os.Environment.DIRECTORY_DOWNLOADS);
                File f = new File(dir, name);
                out = new java.io.FileOutputStream(f);
                where = f.getPath();
            }
            try (java.io.OutputStream o = out) {
                StringBuilder b = new StringBuilder();
                header(b, home);
                b.append("\n=== ikernel events, whole log (count x first seen) ===\n").append(events(log, 200));
                b.append("\n=== ikernel.log, whole (").append(log.length()).append(" bytes) ===\n");
                o.write(b.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
                if (log.exists()) {
                    try (java.io.FileInputStream in = new java.io.FileInputStream(log)) {
                        byte[] buf = new byte[1 << 16];
                        for (int n; (n = in.read(buf)) > 0; ) o.write(buf, 0, n);
                    }
                }
            }
        } catch (Exception e) {
            where = null;
            android.widget.Toast.makeText(activity, "Could not save the log: " + e.getMessage(),
                    android.widget.Toast.LENGTH_LONG).show();
        }
        if (where != null)
            android.widget.Toast.makeText(activity, "Saved " + where, android.widget.Toast.LENGTH_LONG).show();
    }

    private void header(StringBuilder b, File home) {
        String version = "?";
        try {
            version = activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0).versionName;
        } catch (Exception ignored) { }
        b.append("iDroid Lite ").append(version)
                .append(" | ").append(android.os.Build.MANUFACTURER).append(' ').append(android.os.Build.MODEL)
                .append(" | SoC ").append(android.os.Build.VERSION.SDK_INT >= 31 ? android.os.Build.SOC_MODEL : "?")
                .append(" | Android ").append(android.os.Build.VERSION.RELEASE)
                .append(" | kernel ").append(System.getProperty("os.version"))
                .append('\n');
        Integer exit = Kernel.exitCode();
        b.append("ikernel: ").append(exit == null ? "running" : "ended, exit " + exit)
                .append(" | uptime of app ").append((System.currentTimeMillis() - startedAt) / 1000).append(" s\n");
        String[] marks = { "gpu-refused", "ikernel.args", "ikernel.run" };
        for (String m : marks) if (new File(home, m).exists()) b.append("present: ").append(m).append('\n');
        File gpu = new File(home, "gpu-probe.log");
        if (gpu.exists()) b.append("\n=== gpu-probe.log (tail) ===\n").append(tailBytes(gpu, 4 * 1024));
    }

    private void share() {
        File home = Kernel.home(activity);
        StringBuilder b = new StringBuilder();
        header(b, home);
        File log = new File(home, "ikernel.log");
        b.append("\n=== ikernel events, whole log (count x first seen) ===\n").append(events(log, 200));
        b.append("\n=== ikernel.log (").append(log.length()).append(" bytes) ===\n");
        if (log.length() <= 72 * 1024) {
            b.append(tailBytes(log, 72 * 1024));
        } else {
            b.append(headBytes(log, 12 * 1024)).append("\n[... ").append(log.length() - 72 * 1024).append(" bytes cut ...]\n")
                    .append(tailBytes(log, 60 * 1024));
        }
        Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("text/plain");
        send.putExtra(Intent.EXTRA_SUBJECT, "iDroid Lite logs");
        send.putExtra(Intent.EXTRA_TEXT, b.toString());
        activity.startActivity(Intent.createChooser(send, activity.getString(R.string.share_logs)));
    }

    /**
     * Every ikernel line (crashes, aborts, refusals) and each crash's own message from the
     * whole log, however big, with repeats folded: pids, addresses and thread numbers are
     * ignored when telling two lines apart.
     */
    static String events(File f, int max) {
        if (!f.exists()) return "(no file)\n";
        java.util.LinkedHashMap<String, String> first = new java.util.LinkedHashMap<>();
        java.util.HashMap<String, Integer> count = new java.util.HashMap<>();
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.InputStreamReader(
                new java.io.FileInputStream(f), java.nio.charset.StandardCharsets.UTF_8), 1 << 16)) {
            String line;
            while ((line = r.readLine()) != null) {
                boolean keep = line.startsWith("ikernel:") || line.contains("'s message:") || line.contains("'s abort cause:") || line.startsWith("  pc in ") || line.startsWith("  lr in ")
                        || (line.startsWith("[pid ") && (line.contains("rror") || line.contains("ail") || line.contains("abort")));
                if (!keep) continue;
                if (line.length() > 300) line = line.substring(0, 300);
                String key = line.replaceAll("0x[0-9a-fA-F]+", "#").replaceAll("\\d+", "#");
                Integer c = count.get(key);
                if (c == null) {
                    if (first.size() >= max) { count.merge("(more kinds left out)", 1, Integer::sum); continue; }
                    first.put(key, line);
                    count.put(key, 1);
                } else count.put(key, c + 1);
            }
        } catch (Exception e) {
            return "(cannot read: " + e + ")\n";
        }
        StringBuilder b = new StringBuilder();
        for (java.util.Map.Entry<String, String> e : first.entrySet())
            b.append(count.get(e.getKey())).append(" x ").append(e.getValue()).append('\n');
        Integer more = count.get("(more kinds left out)");
        if (more != null) b.append("(").append(more).append(" more lines of other kinds left out)\n");
        return b.length() == 0 ? "(none)\n" : b.toString();
    }

    static String lastLines(File f, int n, int maxBytes) {
        String t = tailBytes(f, maxBytes);
        String[] lines = t.split("\n");
        StringBuilder b = new StringBuilder();
        for (int i = Math.max(0, lines.length - n); i < lines.length; i++) {
            String l = lines[i];
            b.append(l.length() > 160 ? l.substring(0, 160) : l).append('\n');
        }
        return b.toString();
    }

    static String tailBytes(File f, int max) {
        if (!f.exists()) return "(no file)\n";
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long len = r.length();
            int n = (int) Math.min(len, max);
            byte[] buf = new byte[n];
            r.seek(len - n);
            r.readFully(buf);
            return new String(buf, java.nio.charset.StandardCharsets.UTF_8);
        } catch (Exception e) {
            return "(cannot read: " + e + ")\n";
        }
    }

    static String headBytes(File f, int max) {
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            int n = (int) Math.min(r.length(), max);
            byte[] buf = new byte[n];
            r.readFully(buf);
            return new String(buf, java.nio.charset.StandardCharsets.UTF_8);
        } catch (Exception e) {
            return "(cannot read: " + e + ")\n";
        }
    }

    private int dp(int v) {
        return Math.round(v * activity.getResources().getDisplayMetrics().density);
    }
}
