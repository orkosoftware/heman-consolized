package com.orkosoftware.hemanconsolized;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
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
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

/** First start: the player picks their own APK, game data and (optionally) a title song. Later starts go straight to the game. */
public class SetupActivity extends Activity {
    static final int APK = 0, OBB = 1, SONG = 2;
    static final String[] TITLES = {"Game APK", "Game data", "Title music (optional)"};
    static final String[] HINTS = {"He-Man 1.0.3 (.apk)", "The .obb file that goes with it", "Your own song for the title screen"};
    static final String[] SONG_TYPES = {"mp3", "m4a", "wav", "flac"};
    static final int GOOD = Color.rgb(120, 230, 150), BAD = Color.rgb(255, 128, 118), DIM = Color.rgb(168, 182, 212);

    static native String check(int kind, String path);  // "1" or "0", then the message
    static native String install(String apk, String obb, String dir);  // "" when it worked
    static native float progress();

    final Handler ui = new Handler(Looper.getMainLooper());
    final TextView[] note = new TextView[3];
    final Button[] choose = new Button[3];
    final boolean[] ok = new boolean[3];
    TextView message;
    ProgressBar bar;
    Button start;
    boolean busy;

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
    }

    void pick(int kind) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType(kind == SONG ? "audio/*" : "*/*");
        try {
            startActivityForResult(i, kind);
        } catch (android.content.ActivityNotFoundException e) {
            say(kind, false, "This device has no file chooser. Install its Files app.");
        }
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
        final File to = kind == SONG ? new File(getFilesDir(), "picked." + ext) : picked(kind);
        busy(true, "Checking " + name + "...");
        final long size = sizeOf(uri);
        new Thread(() -> {
            String r;
            long done = 0;
            try (InputStream in = getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(to)) {
                byte[] b = new byte[1 << 18];
                for (int n; (n = in.read(b)) > 0; ) {
                    out.write(b, 0, n);
                    done += n;
                    final int p = size > 0 ? (int) (1000 * done / size) : 0;
                    ui.post(() -> bar.setProgress(p));
                }
                r = null;
            } catch (Exception e) {
                r = "0Could not read this file. Is there enough free space?";
            }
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
