package io.github.crabsmack.xmen2;

import android.app.Activity;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Rect;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.util.Log;

import org.libsdl.app.SDLActivity;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * The app's one activity: SDL2's (the window, input, sound), plus what the native code asks Android for
 * (platform/native/android_host.cpp calls these by name): the file picker for the ROM, HTTPS for
 * achievements, the share sheet for the log, a restart into the launcher.
 */
public class GameActivity extends SDLActivity {
    private static final String TAG = "xmen2";
    private static final int PICK_ROM = 7001;
    static final String EXTRA_LAUNCHER = "launcher";
    /* the dump's size, and that plus a copier header's room. Anything larger isn't one */
    private static final int ROM_MIN = 0x200000, ROM_MAX = 0x204000;

    private volatile String mPicked;      /* null: still choosing; "": cancelled; "!why"; else the copy's path */
    private boolean mWantLauncher;
    private WifiManager.WifiLock mWifiLock;

    @Override
    protected void onCreate(Bundle state) {
        Intent i = getIntent();
        mWantLauncher = i != null && i.getBooleanExtra(EXTRA_LAUNCHER, false);
        super.onCreate(state);
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "main" };
    }

    /* ---- called from native code (its own thread) ---- */

    public boolean wantLauncher() { return mWantLauncher; }

    public String versionName() {
        try {
            return getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "";
        }
    }

    public String osName() {
        return "Android " + Build.VERSION.RELEASE + "; " + Build.MANUFACTURER + " " + Build.MODEL;
    }

    /** Opens Android's file picker; pickResult() then says how it went. */
    public void pickRom() {
        mPicked = null;
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");   /* no type is registered for .md and .bin dumps */
            /* open at the storage's top, not at "Recent", which is empty for files copied over */
            i.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                       DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:"));
            try {
                startActivityForResult(i, PICK_ROM);
            } catch (Exception e) {
                try {   /* a device without the system's document picker (some handhelds' and TVs' builds) */
                    Intent g = new Intent(Intent.ACTION_GET_CONTENT);
                    g.addCategory(Intent.CATEGORY_OPENABLE);
                    g.setType("*/*");
                    startActivityForResult(g, PICK_ROM);
                } catch (Exception e2) {
                    mPicked = "!This device has no file picker. Copy the ROM into the app's folder instead: "
                            + getExternalFilesDir(null);
                }
            }
        });
    }

    public String pickResult() { return mPicked; }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_ROM) return;
        final Uri uri = result == Activity.RESULT_OK && data != null ? data.getData() : null;
        if (uri == null) { mPicked = ""; return; }
        new Thread(() -> mPicked = importRom(uri)).start();
    }

    private static byte[] readAtMost(InputStream in, int max) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream(ROM_MIN);
        byte[] b = new byte[65536];
        for (int n; (n = in.read(b)) > 0; ) {
            out.write(b, 0, n);
            if (out.size() > max) return null;
        }
        return out.toByteArray();
    }

    /* The chosen file (or the dump inside a zip), copied to the app's folder as rom.md: the game then never
       needs the original again. Which cartridge it is, the native code checks (runner.cpp, rom_check). */
    private String importRom(Uri uri) {
        try {
            byte[] rom = null;
            boolean zip;
            try (BufferedInputStream in = new BufferedInputStream(open(uri))) {
                in.mark(8);
                zip = in.read() == 'P' && in.read() == 'K' && in.read() == 3 && in.read() == 4;
                in.reset();
                if (!zip) {
                    rom = readAtMost(in, ROM_MAX);
                } else {
                    ZipInputStream z = new ZipInputStream(in);
                    for (ZipEntry e; rom == null && (e = z.getNextEntry()) != null; ) {
                        if (e.isDirectory()) continue;
                        byte[] b = readAtMost(z, ROM_MAX);
                        if (b != null && b.length >= ROM_MIN) rom = b;
                    }
                    if (rom == null) return "!That zip has no ROM of this game's size in it.";
                }
            }
            if (rom == null || rom.length < ROM_MIN)
                return "!That file isn't X-Men 2: Clone Wars (USA cartridge): it is too "
                        + (rom == null ? "large" : "small") + ".";
            File dir = getExternalFilesDir(null);
            if (dir == null) dir = getFilesDir();
            /* not over a ROM that works until this one is known to: the native code renames it */
            File out = new File(dir, "rom.new");
            try (OutputStream o = new FileOutputStream(out)) { o.write(rom); }
            return out.getAbsolutePath();
        } catch (Exception e) {
            Log.w(TAG, "ROM import", e);
            return "!That file can't be read (" + e.getClass().getSimpleName() + ").";
        }
    }

    private InputStream open(Uri uri) throws IOException {
        InputStream in = getContentResolver().openInputStream(uri);
        if (in == null) throw new IOException("no stream");
        return in;
    }

    /** One HTTP request (achievements). The answer: 4 bytes of status (big-endian) and the body; status 0:
     *  the body says what went wrong. */
    public byte[] http(String url, String post, String type, String agent, int timeoutMs) {
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(timeoutMs / 2);
            c.setReadTimeout(timeoutMs);
            c.setRequestProperty("User-Agent", agent);
            if (!post.isEmpty()) {
                byte[] b = post.getBytes(StandardCharsets.UTF_8);
                c.setRequestMethod("POST");
                c.setDoOutput(true);
                c.setRequestProperty("Content-Type", type);
                c.setFixedLengthStreamingMode(b.length);
                try (OutputStream o = c.getOutputStream()) { o.write(b); }
            }
            int status = c.getResponseCode();
            InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
            byte[] body = in == null ? new byte[0] : readAtMost(in, 32 << 20);
            if (body == null) return answer(0, "the answer is too large".getBytes(StandardCharsets.UTF_8));
            return answer(status, body);
        } catch (Exception e) {
            String why = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
            return answer(0, why.getBytes(StandardCharsets.UTF_8));
        } finally {
            if (c != null) c.disconnect();
        }
    }

    private static byte[] answer(int status, byte[] body) {
        return ByteBuffer.allocate(4 + body.length).putInt(status).put(body).array();
    }

    /** The share sheet with TEXT (the log): the player picks where it goes. */
    public void shareText(String subject, String text) {
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_SEND);
            i.setType("text/plain");
            i.putExtra(Intent.EXTRA_SUBJECT, subject);
            i.putExtra(Intent.EXTRA_TEXT, text);
            i.setClipData(ClipData.newPlainText(subject, text));
            try {
                startActivity(Intent.createChooser(i, subject));
            } catch (Exception e) {
                Log.w(TAG, "share", e);
            }
        });
    }

    /** Online play: Wi-Fi's power saving holds packets back for up to 100 ms and more. */
    public void lowLatencyWifi(boolean on) {
        runOnUiThread(() -> {
            try {
                if (on && mWifiLock == null) {
                    WifiManager w = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
                    mWifiLock = w.createWifiLock(Build.VERSION.SDK_INT >= 29 ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                                                                            : WifiManager.WIFI_MODE_FULL_HIGH_PERF, TAG);
                    mWifiLock.setReferenceCounted(false);
                }
                if (mWifiLock != null) { if (on) mWifiLock.acquire(); else mWifiLock.release(); }
            } catch (Exception e) {
                Log.w(TAG, "wifi lock", e);
            }
        });
    }

    public boolean hasTouch() {
        return getPackageManager().hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN);
    }

    /** On-screen buttons: a thumb on the D-pad that slides in from the screen's side isn't the Back gesture. The
     *  upper part of the sides stays Android's. */
    public void touchEdges(boolean on) {
        if (Build.VERSION.SDK_INT < 29) return;
        runOnUiThread(() -> {
            if (mSurface == null) return;
            int w = mSurface.getWidth(), h = mSurface.getHeight();
            int side = (int) (48 * getResources().getDisplayMetrics().density);
            mSurface.setSystemGestureExclusionRects(!on ? Collections.emptyList()
                    : Arrays.asList(new Rect(0, h * 2 / 5, side, h), new Rect(w - side, h * 2 / 5, w, h)));
        });
    }

    /** The app started again with the launcher shown; the native side ends this process next. */
    public void relaunch() {
        Intent i = new Intent(this, RestartActivity.class);
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        i.putExtra(RestartActivity.EXTRA_PID, android.os.Process.myPid());
        startActivity(i);
    }

    /** Out of the recents too: the process ends with the game. */
    public void leave() {
        runOnUiThread(this::finishAndRemoveTask);
    }
}
