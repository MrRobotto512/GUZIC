package io.github.mrrobotto512.guzic;

import android.content.pm.PackageInfo;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * GuZic on Android. SDL's activity does the work; this adds one thing: the
 * app's fonts, presets and textures travel in the APK as a single zip, and
 * are unpacked into the app's own storage the first time (and after an
 * update), because the C code reads them as ordinary files.
 */
public class GuzicActivity extends SDLActivity {

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL2", "main"};
    }

    /** Called from main.c before anything is drawn. True when the files are in place. */
    public boolean prepareAssets() {
        File dir = new File(getFilesDir(), "assets");
        File mark = new File(dir, ".unpacked");
        String want = "?";
        try {
            PackageInfo info = getPackageManager().getPackageInfo(getPackageName(), 0);
            want = info.versionName + " " + info.lastUpdateTime;
        } catch (Exception e) {
            // keep "?": the files are unpacked every time, which still works
        }
        if (!want.equals("?") && want.equals(read(mark))) return true;

        runOnUiThread(() -> Toast.makeText(this, "Getting GuZic ready. This takes a moment the first time.",
                Toast.LENGTH_LONG).show());
        delete(dir);
        try {
            String root = dir.getCanonicalPath() + File.separator;
            byte[] buf = new byte[1 << 16];
            try (ZipInputStream zip = new ZipInputStream(
                    new BufferedInputStream(getAssets().open("guzic-assets.zip"), 1 << 16))) {
                for (ZipEntry e; (e = zip.getNextEntry()) != null; ) {
                    File out = new File(dir, e.getName());
                    if (!out.getCanonicalPath().startsWith(root)) continue; // never outside our folder
                    if (e.isDirectory()) {
                        out.mkdirs();
                        continue;
                    }
                    out.getParentFile().mkdirs();
                    try (OutputStream o = new BufferedOutputStream(new FileOutputStream(out), 1 << 16)) {
                        for (int n; (n = zip.read(buf)) > 0; ) o.write(buf, 0, n);
                    }
                }
            }
            try (OutputStream o = new FileOutputStream(mark)) {
                o.write(want.getBytes(StandardCharsets.UTF_8));
            }
            return true;
        } catch (Exception e) {
            android.util.Log.e("GuZic", "could not unpack the app's files", e);
            return false;
        }
    }

    private static String read(File f) {
        try (InputStream in = new FileInputStream(f)) {
            byte[] b = new byte[256];
            int n = in.read(b);
            return n > 0 ? new String(b, 0, n, StandardCharsets.UTF_8) : "";
        } catch (Exception e) {
            return "";
        }
    }

    private static void delete(File f) {
        File[] inside = f.listFiles();
        if (inside != null) for (File c : inside) delete(c);
        f.delete();
    }
}
