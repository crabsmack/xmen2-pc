package io.github.crabsmack.xmen2;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Process;

import java.io.File;

/**
 * The game started again with its launcher (the in-game menu's). The runner's state is made once per
 * process, so the old process has to be gone first: this runs in one of its own (the manifest's
 * android:process), waits for that, and starts the game.
 */
public class RestartActivity extends Activity {
    static final String EXTRA_PID = "pid";

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final int pid = getIntent().getIntExtra(EXTRA_PID, -1);
        new Thread(() -> {
            File proc = new File("/proc/" + pid);
            for (int i = 0; i < 100 && pid > 0 && proc.exists(); i++) {
                try { Thread.sleep(30); } catch (InterruptedException e) { break; }
            }
            if (pid > 0 && proc.exists()) Process.killProcess(pid);
            runOnUiThread(() -> {
                Intent i = new Intent(this, GameActivity.class);
                i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                i.putExtra(GameActivity.EXTRA_LAUNCHER, true);
                startActivity(i);
                finish();
                Runtime.getRuntime().exit(0);
            });
        }).start();
    }
}
