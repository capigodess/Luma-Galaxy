package com.lumagalaxy.port;

import android.Manifest;
import android.app.NativeActivity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.Settings;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * The activity the native host talks to.
 *
 * The game itself runs in libgame.so through NativeActivity; this class adds
 * the few things only Java can do: the system file picker for the player's own
 * disc image, the "all files" permission that lets the port keep its cooked
 * data in /storage/emulated/0/LumaGalaxy, and unpacking the embedded Python
 * (standard library + cooker scripts) used for the on-device conversion.
 *
 * Every method here is called from the native side by name (see
 * android_install.cpp); the names and signatures must stay in step.
 */
public class MainActivity extends NativeActivity {
    private static final int REQUEST_PICK_ROM = 1007;
    private static final int REQUEST_PERMISSIONS = 1008;

    // 0 idle, 1 the picker is up, 2 a file is open, 3 cancelled, 4 failed.
    private volatile int pickState = 0;
    private volatile int pickedFd = -1;
    private volatile String pickedName = "";
    private volatile String pickError = "";

    // 0 not started, 1 unpacking, 2 ready, 3 failed.
    private volatile int cookerState = 0;
    private volatile String cookerError = "";

    // Bump when the contents of assets/python314.zip or assets/cook change, so
    // an already extracted interpreter is replaced.
    private static final String PYTHON_STAMP = "3.14-android-1";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= 28) {
            // Draw over the notch/cutout: the picture keeps the whole screen.
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        hideSystemBars();
    }

    // -----------------------------------------------------------------------
    // The whole screen for the game: no status bar, no navigation bar (back,
    // home, recent apps). A swipe from the edge brings them back for a moment,
    // then they hide again (immersive sticky), so the player cannot lose them
    // for good, and the game keeps every pixel.
    // -----------------------------------------------------------------------
    private void hideSystemBars() {
        Window window = getWindow();
        if (Build.VERSION.SDK_INT >= 30) {
            window.setDecorFitsSystemWindows(false);
            WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        }
        View decor = window.getDecorView();
        decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemBars();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        // The system restores its bars whenever the window loses the focus
        // (the file picker, the permission screen): hide them again on return.
        if (hasFocus) hideSystemBars();
    }

    // -----------------------------------------------------------------------
    // Shared storage
    // -----------------------------------------------------------------------
    public String installSharedRoot() {
        try {
            File root = Environment.getExternalStorageDirectory();
            if (root != null) return new File(root, "LumaGalaxy").getAbsolutePath();
        } catch (Throwable ignored) {
        }
        return "/storage/emulated/0/LumaGalaxy";
    }

    public boolean installHasAllFiles() {
        try {
            if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager();
            return checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
        } catch (Throwable error) {
            return false;
        }
    }

    public void installRequestAllFiles() {
        // Called through JNI from the native installer thread.
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    if (Build.VERSION.SDK_INT >= 30) {
                        Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                                Uri.parse("package:" + getPackageName()));
                        startActivity(intent);
                    } else {
                        requestPermissions(new String[]{Manifest.permission.WRITE_EXTERNAL_STORAGE,
                                Manifest.permission.READ_EXTERNAL_STORAGE}, REQUEST_PERMISSIONS);
                    }
                } catch (Throwable error) {
                    try {
                        startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                    } catch (Throwable ignored) {
                    }
                }
            }
        });
    }

    // -----------------------------------------------------------------------
    // Picking the disc image
    // -----------------------------------------------------------------------
    public void pickRom() {
        pickState = 1;
        pickedName = "";
        pickError = "";
        final Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        // The native thread calls this through JNI: the picker itself has to
        // start on the activity's UI thread.
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    startActivityForResult(intent, REQUEST_PICK_ROM);
                } catch (Throwable error) {
                    pickState = 4;
                    pickError = error.toString();
                }
            }
        });
    }

    public int installPickState() {
        return pickState;
    }

    public String installPickedName() {
        return pickedName;
    }

    public String installPickError() {
        return pickError;
    }

    public int installTakePickedFd() {
        int fd = pickedFd;
        pickedFd = -1;
        return fd;
    }

    public void installResetPick() {
        pickState = 0;
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQUEST_PICK_ROM) {
            if (resultCode != RESULT_OK || data == null || data.getData() == null) {
                pickState = 3;
                return;
            }
            final Uri uri = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (Throwable ignored) {
            }
            try {
                ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(uri, "r");
                if (descriptor == null) {
                    pickState = 4;
                    pickError = "El sistema no pudo abrir el archivo.";
                    return;
                }
                pickedFd = descriptor.detachFd();
                String name = uri.getLastPathSegment();
                pickedName = name != null ? name : "";
                pickState = 2;
            } catch (Throwable error) {
                pickState = 4;
                pickError = error.toString();
            }
            return;
        }
        super.onActivityResult(requestCode, resultCode, data);
    }

    // -----------------------------------------------------------------------
    // The embedded Python
    // -----------------------------------------------------------------------
    public String installPythonHome() {
        return new File(getFilesDir(), "python").getAbsolutePath();
    }

    public String installCookDir() {
        return new File(getFilesDir(), "cook").getAbsolutePath();
    }

    public int installCookerState() {
        return cookerState;
    }

    public String installCookerError() {
        return cookerError;
    }

    /**
     * Starts unpacking the cooker scripts and the Python standard library in
     * the background (the phone's first install takes a few seconds). The
     * native side polls installCookerState().
     */
    public boolean installPrepareCooker() {
        if (cookerState == 2) return true;
        if (cookerState == 1) return true;
        cookerState = 1;
        cookerError = "";
        Thread worker = new Thread(new Runnable() {
            @Override
            public void run() {
                boolean ok = false;
                String why = "";
                try {
                    File cook = new File(getFilesDir(), "cook");
                    File python = new File(getFilesDir(), "python");
                    ok = extractAssetTree("cook", cook);
                    if (!ok) {
                        why = "no se pudo copiar assets/cook";
                    } else {
                        ok = extractPython(python);
                        if (!ok) why = "no se pudo extraer python314.zip";
                    }
                } catch (Throwable error) {
                    why = error.toString();
                    ok = false;
                }
                cookerError = why;
                cookerState = ok ? 2 : 3;
            }
        }, "luma-cooker");
        worker.start();
        return true;
    }

    private boolean extractAssetTree(String path, File target) throws IOException {
        AssetManager assets = getAssets();
        String[] children = assets.list(path);
        if (children != null && children.length > 0) {
            if (!target.isDirectory() && !target.mkdirs()) return false;
            for (String child : children) {
                if (!extractAssetTree(path + "/" + child, new File(target, child))) return false;
            }
            return true;
        }
        File parent = target.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) return false;
        InputStream in = assets.open(path);
        try {
            OutputStream out = new FileOutputStream(target);
            try {
                byte[] buffer = new byte[1 << 16];
                int n;
                while ((n = in.read(buffer)) > 0) out.write(buffer, 0, n);
            } finally {
                out.close();
            }
        } finally {
            in.close();
        }
        return true;
    }

    /** Unpacks assets/python314.zip (entries lib/python3.14/...) into home. */
    private boolean extractPython(File home) throws IOException {
        File marker = new File(home, "lib/python3.14/os.py");
        File stamp = new File(home, ".ready");
        if (marker.isFile() && PYTHON_STAMP.equals(readSmall(stamp))) return true;

        deleteTree(home);
        if (!home.isDirectory() && !home.mkdirs()) return false;

        ZipInputStream zip = new ZipInputStream(getAssets().open("python314.zip"));
        try {
            ZipEntry entry;
            byte[] buffer = new byte[1 << 16];
            while ((entry = zip.getNextEntry()) != null) {
                File target = new File(home, entry.getName());
                if (entry.isDirectory()) {
                    target.mkdirs();
                    continue;
                }
                File parent = target.getParentFile();
                if (parent != null && !parent.isDirectory()) parent.mkdirs();
                OutputStream out = new FileOutputStream(target);
                try {
                    int n;
                    while ((n = zip.read(buffer)) > 0) out.write(buffer, 0, n);
                } finally {
                    out.close();
                }
                // Android 14 (targetSdk 34) only lets an app dlopen files that
                // are not writable; the extension modules are .so files.
                if (entry.getName().endsWith(".so")) target.setReadOnly();
            }
        } finally {
            zip.close();
        }
        try {
            FileOutputStream out = new FileOutputStream(stamp);
            try {
                out.write(PYTHON_STAMP.getBytes("UTF-8"));
            } finally {
                out.close();
            }
        } catch (IOException ignored) {
        }
        return marker.isFile();
    }

    private static String readSmall(File file) {
        if (!file.isFile()) return "";
        InputStream in = null;
        try {
            in = new java.io.FileInputStream(file);
            byte[] buffer = new byte[128];
            int n = in.read(buffer);
            return n > 0 ? new String(buffer, 0, n, "UTF-8") : "";
        } catch (Throwable ignored) {
            return "";
        } finally {
            if (in != null) {
                try {
                    in.close();
                } catch (IOException ignored) {
                }
            }
        }
    }

    private static void deleteTree(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) deleteTree(child);
        }
        //noinspection ResultOfMethodCallIgnored
        file.delete();
    }
}
