package com.orkosoftware.hemanconsolized;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.ContentValues;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

/** First start: the player picks their own APK, game data and (optionally) a title song. If the original game is installed,
    its APK is used by itself and the data chooser opens at its folder. Later starts go straight to the game. */
public class SetupActivity extends Activity {
    static final int APK = 0, OBB = 1, SONG = 2;
    static final String[] TITLES = {"Game APK", "Game data", "Title music (optional)"};
    static final String[] HINTS = {"He-Man 1.0.3 (.apk)", "The .obb file that goes with it", "Your own song for the title screen"};
    static final String[] ORIGINALS = {"com.chillingo.heman.android.ajagplay", "com.chillingo.heman.android.rowgplay"};
    static final String[] SONG_TYPES = {"mp3", "m4a", "wav", "flac"};
    static final int GOOD = Color.rgb(120, 230, 150), BAD = Color.rgb(255, 128, 118), DIM = Color.rgb(168, 182, 212);

    // where "Save files for Windows" puts them: in one folder, so Windows setup finds the data beside the APK
    static final String SAVE_DIR = "He-Man for Windows";
    static final String[] SAVE_NAMES = {"He-Man-1.0.3.apk", "main.103.com.chillingo.heman.android.ajagplay.obb"};

    static native String check(int kind, String path);  // "1" or "0", then the message
    static native String install(String apk, String obb, String dir);  // "" when it worked
    static native float progress();

    final Handler ui = new Handler(Looper.getMainLooper());
    final TextView[] note = new TextView[3];
    final Button[] choose = new Button[3];
    final boolean[] ok = new boolean[3];
    TextView message;
    ProgressBar bar;
    Button start, save;
    boolean busy;
    String original;  // the installed original game's package, once its APK has been checked

    File gameDir() { return new File(getFilesDir(), "game"); }
    File picked(int kind) { return new File(getCacheDir(), kind == APK ? "picked.apk" : "picked.obb"); }
    boolean installed() {
        return new File(gameDir(), "lib/libnative-activity.so").isFile() && new File(gameDir(), "data/sounds").isDirectory();
    }
    File song() {
        for (String e : SONG_TYPES) {
            File f = new File(getFilesDir(), "alt_title_theme." + e);
            if (f.isFile()) return f;
        }
        return null;
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (installed() && !getIntent().hasExtra("files")) { play(); return; }
        System.loadLibrary("SDL3");
        System.loadLibrary("main");
        build();
        if (installed()) {
            for (int k = APK; k <= OBB; k++) { ok[k] = true; say(k, true, "Already set up"); }
        } else {
            for (int k = APK; k <= OBB; k++) picked(k).delete();
        }
        if (song() != null) { ok[SONG] = true; say(SONG, true, "Ready"); }
        refresh();
        (installed() ? choose[SONG] : choose[APK]).requestFocus();
        if (!installed()) useOriginal();
    }

    File originalObb(String p) {
        return new File(Environment.getExternalStorageDirectory(), "Android/obb/" + p + "/main.103." + p + ".obb");
    }

    /** The installed original game (either edition, version 1.0.3), or null. */
    android.content.pm.PackageInfo installedOriginal() {
        for (String p : ORIGINALS) {
            try {
                android.content.pm.PackageInfo i = getPackageManager().getPackageInfo(p, 0);
                if ("1.0.3".equals(i.versionName)) return i;
            } catch (android.content.pm.PackageManager.NameNotFoundException e) { /* not this edition */ }
        }
        return null;
    }

    /** The original's file, to save for Windows; null when it can't be read. */
    File source(int kind) {
        android.content.pm.PackageInfo i = installedOriginal();
        if (i == null) return null;
        original = i.packageName;
        File f = kind == APK ? new File(i.applicationInfo.sourceDir) : originalObb(i.packageName);
        if (f.canRead()) return f;
        return kind == OBB && picked(OBB).isFile() ? picked(OBB) : null;  // guarded data that the player picked for us
    }

    void complain(String s) {
        message.setText(s);
        message.setTextColor(BAD);
    }

    void saveForWindows() {
        if (Build.VERSION.SDK_INT < 29 && checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE)
                != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {android.Manifest.permission.WRITE_EXTERNAL_STORAGE}, 1);
            return;
        }
        final File[] from = {source(APK), source(OBB)};
        for (int k = APK; k <= OBB; k++) if (from[k] == null) {
            complain(k == APK ? "Could not read the original game." : "Choose the game data first.");
            choose[k].requestFocus();
            return;
        }
        busy(true, "Saving the files for Windows...");
        new Thread(() -> {
            String r = null;
            for (int k = APK; k <= OBB && r == null; k++) r = saveOne(from[k], SAVE_NAMES[k]);
            final String err = r;
            ui.post(() -> {
                busy(false, "");
                if (err != null) { complain(err.substring(1)); return; }
                message.setText("Saved. Copy the folder Download/" + SAVE_DIR + " to your PC, then choose the APK in the Windows setup.");
                message.setTextColor(GOOD);
            });
        }).start();
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] names, int[] got) {
        if (got.length == 0) return;
        boolean yes = got[0] == android.content.pm.PackageManager.PERMISSION_GRANTED;
        if (code == 1) {
            if (yes) saveForWindows();
            else complain("Android needs your permission to save to the Download folder.");
        } else if (code == READ_ORIGINAL) {
            if (yes) originalData(false);
            else note[OBB].setText(ASK_DATA);
        } else if (code >= READ_FILES) {
            if (yes) lookInDownload(code - READ_FILES);
            else say(code - READ_FILES, false, "Allow storage access so setup can look for the file");
        }
    }

    // Up to Android 10 an app that may read storage can read the original's data and the Download folder by itself.
    static final int READ_ORIGINAL = 2, READ_FILES = 10;
    static final String ASK_DATA = "Tap Choose, then the main.103 file";
    static boolean storageReadable() { return Build.VERSION.SDK_INT <= 29; }

    /** True when storage can be read now; otherwise asks the player, and the answer comes back with this code. */
    boolean mayRead(int code) {
        String[] p = {android.Manifest.permission.READ_EXTERNAL_STORAGE};
        if (checkSelfPermission(p[0]) == android.content.pm.PackageManager.PERMISSION_GRANTED) return true;
        requestPermissions(p, code);
        return false;
    }

    /** Takes the installed original's data if this device lets us read it, asking for storage access where that helps. */
    void originalData(boolean ask) {
        final File obb = originalObb(original);
        if (obb.canRead()) take(OBB, "from the game on this device", obb.length(), () -> new FileInputStream(obb), "");
        else if (!ask || !storageReadable() || mayRead(READ_ORIGINAL)) note[OBB].setText(ASK_DATA);
    }

    /** For devices with no file chooser, such as TV boxes: takes the file from the original game or the Download folder. */
    void lookInDownload(int kind) {
        if (kind == OBB && original != null && originalObb(original).canRead()) { originalData(false); return; }
        File[] all = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS).listFiles();
        if (all != null) for (final File f : all) {
            String n = f.getName().toLowerCase(java.util.Locale.ROOT), ext = n.substring(n.lastIndexOf('.') + 1);
            boolean fits;
            if (kind == OBB) fits = n.startsWith("main.103") && ext.equals("obb");
            else if (kind == SONG) fits = n.startsWith("alt_title_theme.") && java.util.Arrays.asList(SONG_TYPES).contains(ext);
            else {
                android.content.pm.PackageInfo i = ext.equals("apk") ? getPackageManager().getPackageArchiveInfo(f.getPath(), 0) : null;
                fits = i != null && java.util.Arrays.asList(ORIGINALS).contains(i.packageName);
            }
            if (fits && f.canRead()) { take(kind, f.getName(), f.length(), () -> new FileInputStream(f), ext); return; }
        }
        say(kind, false, kind == APK ? "Put the He-Man 1.0.3 APK in the Download folder, then press Choose"
                : kind == OBB ? "Put the main.103 .obb file in the Download folder, then press Choose"
                : "Name your song alt_title_theme.mp3, put it in the Download folder, then press Choose");
    }

    /** Copies one file into the Download folder, in place of one saved earlier; null when it worked, else the message. */
    String saveOne(File from, String name) {
        final String bad = "0Could not save the files. Is there enough free space?";
        if (Build.VERSION.SDK_INT < 29) {
            File dir = new File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), SAVE_DIR), to = new File(dir, name);
            dir.mkdirs();
            if (copy(() -> new FileInputStream(from), () -> new FileOutputStream(to), from.length()) != null) { to.delete(); return bad; }
            android.media.MediaScannerConnection.scanFile(this, new String[] {to.getPath()}, null, null);
            return null;
        }
        ContentResolver cr = getContentResolver();
        Uri all = MediaStore.Downloads.EXTERNAL_CONTENT_URI, made = null;
        String dir = Environment.DIRECTORY_DOWNLOADS + "/" + SAVE_DIR + "/";
        try {
            // only finds files this app saved itself
            try (Cursor c = cr.query(all, new String[] {MediaStore.MediaColumns._ID}, MediaStore.MediaColumns.RELATIVE_PATH + "=? AND "
                    + MediaStore.MediaColumns.DISPLAY_NAME + "=? AND " + MediaStore.MediaColumns.OWNER_PACKAGE_NAME + "=?",
                    new String[] {dir, name, getPackageName()}, null)) {
                while (c != null && c.moveToNext()) cr.delete(ContentUris.withAppendedId(all, c.getLong(0)), null, null);
            }
            ContentValues v = new ContentValues();
            v.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
            v.put(MediaStore.MediaColumns.MIME_TYPE, name.endsWith(".apk") ? "application/vnd.android.package-archive" : "application/octet-stream");
            v.put(MediaStore.MediaColumns.RELATIVE_PATH, dir);
            v.put(MediaStore.MediaColumns.IS_PENDING, 1);
            final Uri u = made = cr.insert(all, v);
            if (u != null && copy(() -> new FileInputStream(from), () -> cr.openOutputStream(u), from.length()) == null) {
                v.clear();
                v.put(MediaStore.MediaColumns.IS_PENDING, 0);
                cr.update(u, v, null, null);
                return null;
            }
        } catch (Exception e) { /* told below */ }
        try { if (made != null) cr.delete(made, null, null); } catch (Exception e) { /* nothing left to tidy */ }
        return bad;
    }

    /** Android lets any app read an installed app's APK, so that one needs no picking. */
    void useOriginal() {
        for (final String p : ORIGINALS) {
            final File apk;
            try {
                apk = new File(getPackageManager().getApplicationInfo(p, 0).sourceDir);
            } catch (android.content.pm.PackageManager.NameNotFoundException e) {
                continue;
            }
            busy(true, "Checking the He-Man game on this device...");
            new Thread(() -> {
                String r = copy(() -> new FileInputStream(apk), () -> new FileOutputStream(picked(APK)), apk.length());
                if (r == null) r = check(APK, picked(APK).getPath());
                final boolean good = r.startsWith("1");
                if (!good) picked(APK).delete();  // another version, say: the player picks one as usual
                final String m = r.substring(1);
                ui.post(() -> {
                    busy(false, "");
                    if (!good) return;
                    original = p;
                    ok[APK] = true;
                    say(APK, true, m + "  -  from the game on this device");
                    refresh();
                    choose[OBB].requestFocus();
                    originalData(true);
                });
            }).start();
            return;
        }
    }

    void play() {
        Intent i = new Intent(this, GameActivity.class);
        if (getIntent().getExtras() != null) i.putExtras(getIntent().getExtras());
        startActivity(i);
        finish();
        overridePendingTransition(0, 0);
    }

    int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    GradientDrawable box(int fill, int edge, float width) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(8));
        if (width > 0) d.setStroke(dp(width), edge);
        return d;
    }

    TextView text(String s, float size, int color, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(size);
        t.setTextColor(color);
        if (bold) t.setTypeface(Typeface.DEFAULT_BOLD);
        return t;
    }

    void style(Button b, boolean strong) {
        int fill = strong ? Color.rgb(34, 160, 150) : Color.rgb(52, 72, 112), light = Color.rgb(150, 240, 255);
        StateListDrawable d = new StateListDrawable();
        d.addState(new int[] {-android.R.attr.state_enabled}, box(Color.rgb(38, 48, 74), 0, 0));
        d.addState(new int[] {android.R.attr.state_focused}, box(fill, light, 3));
        d.addState(new int[] {android.R.attr.state_pressed}, box(fill, light, 3));
        d.addState(new int[] {}, box(fill, 0, 0));
        b.setBackground(d);
        b.setTextColor(b.isEnabled() ? Color.WHITE : Color.rgb(110, 122, 150));
    }

    Button button(String label, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setStateListAnimator(null);
        b.setOnClickListener(l);
        return b;
    }

    LinearLayout row(final int kind) {
        LinearLayout r = new LinearLayout(this);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(dp(16), dp(7), dp(12), dp(7));
        LinearLayout t = new LinearLayout(this);
        t.setOrientation(LinearLayout.VERTICAL);
        t.addView(text(TITLES[kind], 17, Color.WHITE, true));
        note[kind] = text(HINTS[kind], 13, DIM, false);
        t.addView(note[kind]);
        r.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        choose[kind] = button("Choose...", v -> pick(kind));
        r.addView(choose[kind], new LinearLayout.LayoutParams(dp(130), dp(44)));
        return r;
    }

    void build() {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(dp(28), dp(14), dp(28), dp(14));
        page.setGravity(Gravity.CENTER_VERTICAL);

        LinearLayout head = new LinearLayout(this);
        head.setGravity(Gravity.CENTER_VERTICAL);
        ImageView logo = new ImageView(this);
        logo.setImageResource(R.drawable.logo);
        head.addView(logo, new LinearLayout.LayoutParams(dp(56), dp(56)));
        LinearLayout names = new LinearLayout(this);
        names.setOrientation(LinearLayout.VERTICAL);
        names.setPadding(dp(14), 0, 0, 0);
        names.addView(text("He-Man", 24, Color.rgb(255, 214, 92), true));
        names.addView(text("The Most Powerful Game in the Universe - Consolized", 14, Color.rgb(205, 214, 236), false));
        head.addView(names);
        page.addView(head);

        LinearLayout files = new LinearLayout(this);
        files.setOrientation(LinearLayout.VERTICAL);
        files.setBackground(box(Color.rgb(34, 46, 78), Color.rgb(56, 74, 114), 1));
        files.addView(row(APK));
        files.addView(row(OBB));
        LinearLayout music = row(SONG);
        music.setBackground(box(Color.rgb(34, 46, 78), Color.rgb(56, 74, 114), 1));
        for (View v : new View[] {files, music}) {
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-1, -2);
            p.topMargin = dp(10);
            page.addView(v, p);
        }

        LinearLayout foot = new LinearLayout(this);
        foot.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout status = new LinearLayout(this);
        status.setOrientation(LinearLayout.VERTICAL);
        message = text("", 13, DIM, false);
        status.addView(message);
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setVisibility(View.GONE);
        status.addView(bar, new LinearLayout.LayoutParams(-1, dp(14)));
        LinearLayout.LayoutParams sp = new LinearLayout.LayoutParams(0, -2, 1);
        sp.rightMargin = dp(16);
        foot.addView(status, sp);
        save = button("Save files for Windows", v -> saveForWindows());
        LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(dp(196), dp(46));
        wp.rightMargin = dp(12);
        foot.addView(save, wp);
        start = button("Install and play", v -> go());
        foot.addView(start, new LinearLayout.LayoutParams(dp(180), dp(46)));
        LinearLayout.LayoutParams fp = new LinearLayout.LayoutParams(-1, -2);
        fp.topMargin = dp(12);
        page.addView(foot, fp);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        scroll.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] {Color.rgb(40, 32, 78), Color.rgb(18, 26, 48)}));
        scroll.addView(page);
        setContentView(scroll);
    }

    @Override
    public void onWindowFocusChanged(boolean has) {
        super.onWindowFocusChanged(has);
        if (has) getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    void say(int kind, boolean good, String s) {
        note[kind].setText((good ? "\u2713  " : "\u2717  ") + s);
        note[kind].setTextColor(good ? GOOD : BAD);
    }

    void refresh() {
        for (int k = 0; k < 3; k++) {
            choose[k].setText(ok[k] ? "Change..." : "Choose...");
            choose[k].setEnabled(!busy);
            style(choose[k], !ok[k]);
        }
        boolean fresh = picked(APK).isFile() || picked(OBB).isFile();
        start.setText(installed() && !fresh ? "Play" : "Install and play");
        start.setEnabled(!busy && ok[APK] && ok[OBB]);
        style(start, true);
        save.setVisibility(installedOriginal() != null ? View.VISIBLE : View.GONE);
        save.setEnabled(!busy);
        style(save, false);
    }

    void pick(int kind) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType(kind == SONG ? "audio/*" : "*/*");
        // straight to the original's data folder, which looks empty when browsed to from above
        if (kind == OBB && original != null) i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri(
                "com.android.externalstorage.documents", "primary:Android/obb/" + original));
        try {
            startActivityForResult(i, kind);
            return;
        } catch (android.content.ActivityNotFoundException e) { /* a file manager may still offer to pick one */ }
        i.setAction(Intent.ACTION_GET_CONTENT);
        try {
            startActivityForResult(i, kind);
            return;
        } catch (android.content.ActivityNotFoundException e) { /* no chooser at all */ }
        if (!storageReadable()) say(kind, false, "This device has no file chooser. Install a file manager app and try again.");
        else if (mayRead(READ_FILES + kind)) lookInDownload(kind);
    }

    String nameOf(Uri u) {
        try (Cursor c = getContentResolver().query(u, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
        } catch (Exception e) { /* the name is only for show */ }
        return "";
    }
    long sizeOf(Uri u) {
        try (Cursor c = getContentResolver().query(u, new String[] {OpenableColumns.SIZE}, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getLong(0);
        } catch (Exception e) { /* only for the progress bar */ }
        return 0;
    }

    @Override
    protected void onActivityResult(final int kind, int result, Intent data) {
        if (result != RESULT_OK || data == null || data.getData() == null || kind > SONG) return;
        final Uri uri = data.getData();
        final String name = nameOf(uri);
        String ext = name.substring(name.lastIndexOf('.') + 1).toLowerCase(java.util.Locale.ROOT);
        if (kind == SONG && !java.util.Arrays.asList(SONG_TYPES).contains(ext)) {
            say(SONG, ok[SONG] = false, "Pick an MP3, M4A, WAV or FLAC file");
            refresh();
            return;
        }
        take(kind, name, sizeOf(uri), () -> getContentResolver().openInputStream(uri), ext);
    }

    interface Source { InputStream open() throws Exception; }
    interface Target { OutputStream open() throws Exception; }

    /** Copies with the progress bar moving; null when it worked, else the message. */
    String copy(Source from, Target to, long size) {
        long done = 0;
        try (InputStream in = from.open(); OutputStream out = to.open()) {
            byte[] b = new byte[1 << 18];
            for (int n; (n = in.read(b)) > 0; ) {
                out.write(b, 0, n);
                done += n;
                final int p = size > 0 ? (int) (1000 * done / size) : 0;
                ui.post(() -> bar.setProgress(p));
            }
            return null;
        } catch (Exception e) {
            return "0Could not read this file. Is there enough free space?";
        }
    }

    /** Copies a chosen file in and checks it. */
    void take(final int kind, final String name, final long size, final Source from, final String ext) {
        final File to = kind == SONG ? new File(getFilesDir(), "picked." + ext) : picked(kind);
        busy(true, kind == OBB ? "Checking the game data..." : "Checking " + name + "...");
        new Thread(() -> {
            String r = copy(from, () -> new FileOutputStream(to), size);
            if (r == null) r = kind == SONG ? "1Ready" : check(kind, to.getPath());
            final boolean good = r.startsWith("1");
            if (!good) to.delete();
            else if (kind == SONG) {
                for (String e : SONG_TYPES) new File(getFilesDir(), "alt_title_theme." + e).delete();
                to.renameTo(new File(getFilesDir(), "alt_title_theme." + ext));
            }
            final String m = r.substring(1);
            ui.post(() -> {
                ok[kind] = good;
                say(kind, good, m + (good && !name.isEmpty() ? "  -  " + name : ""));
                busy(false, "");
                View next = !ok[APK] ? choose[APK] : !ok[OBB] ? choose[OBB] : start;
                if (!good) next = choose[kind];
                next.requestFocus();
            });
        }).start();
    }

    void busy(boolean on, String what) {
        busy = on;
        message.setText(what);
        message.setTextColor(DIM);
        bar.setProgress(0);
        bar.setVisibility(on ? View.VISIBLE : View.GONE);
        refresh();
    }

    void go() {
        if (installed() && !picked(APK).isFile() && !picked(OBB).isFile()) { play(); return; }
        if (!picked(APK).isFile() || !picked(OBB).isFile()) {
            message.setText("Choose both the game APK and the game data.");
            message.setTextColor(BAD);
            return;
        }
        busy(true, "Installing...");
        final Runnable tick = new Runnable() {
            @Override public void run() {
                if (!busy) return;
                bar.setProgress((int) (1000 * progress()));
                ui.postDelayed(this, 100);
            }
        };
        ui.post(tick);
        new Thread(() -> {
            final String err = install(picked(APK).getPath(), picked(OBB).getPath(), gameDir().getPath());
            if (err.isEmpty()) { picked(APK).delete(); picked(OBB).delete(); }
            ui.post(() -> {
                busy(false, "");
                if (err.isEmpty()) { play(); return; }
                message.setText(err);
                message.setTextColor(BAD);
            });
        }).start();
    }

    // the A button presses, the B button leaves (Android's own meaning of the pad buttons varies between devices)
    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        if (e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_A)
            return super.dispatchKeyEvent(new KeyEvent(e.getDownTime(), e.getEventTime(), e.getAction(), KeyEvent.KEYCODE_DPAD_CENTER, e.getRepeatCount()));
        if (e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_B) {
            if (e.getAction() == KeyEvent.ACTION_UP && !busy) finish();
            return true;
        }
        if (e.getKeyCode() == KeyEvent.KEYCODE_BACK && busy) return true;
        return super.dispatchKeyEvent(e);
    }
}
