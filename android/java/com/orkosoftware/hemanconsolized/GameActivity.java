package com.orkosoftware.hemanconsolized;

import android.content.pm.ApplicationInfo;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import org.libsdl.app.SDLActivity;

/** The game itself (src/main.cpp, in libmain.so). */
public class GameActivity extends SDLActivity {
    @Override
    protected String[] getArguments() {
        // development builds only: test switches passed on from "am start --es args ..."
        boolean dev = (getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        String a = dev ? getIntent().getStringExtra("args") : null;
        return a == null || a.trim().isEmpty() ? new String[0] : a.trim().split("\\s+");
    }

    /** Buzzes the device itself; called from src/gamepad.cpp when the controller has no motor. */
    static boolean vibrate(int ms, int strength) {
        Vibrator v = getContext() == null ? null : getContext().getSystemService(Vibrator.class);
        if (v == null || !v.hasVibrator()) return false;
        v.vibrate(VibrationEffect.createOneShot(ms, v.hasAmplitudeControl() ? strength : VibrationEffect.DEFAULT_AMPLITUDE));
        return true;
    }

    /** SDL would let the screen turn freely; the manifest's landscape-only setting stays instead. */
    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint) {
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        // should the bars ever show, they must not paint a black strip over the picture
        getWindow().setStatusBarColor(Color.TRANSPARENT);
        getWindow().setNavigationBarColor(Color.TRANSPARENT);
        if (Build.VERSION.SDK_INT >= 29) getWindow().setNavigationBarContrastEnforced(false);
    }

    @Override
    public void onWindowFocusChanged(boolean has) {
        super.onWindowFocusChanged(has);
        if (!has) return;
        hideBars();
        // again once the switch from the setup screen or the home screen has settled
        getWindow().getDecorView().postDelayed(this::hideBars, 700);
        getWindow().getDecorView().postDelayed(this::hideBars, 2000);
    }

    @SuppressWarnings("deprecation")
    void hideBars() {
        View v = getWindow().getDecorView();
        v.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                c.hide(WindowInsets.Type.systemBars());
            }
        }
    }
}
