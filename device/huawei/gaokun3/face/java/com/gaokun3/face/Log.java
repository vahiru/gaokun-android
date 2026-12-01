package com.gaokun3.face;

import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/** 同时写logcat和文件，方便在锁屏/后台场景排查。 */
final class Log {
    static final String TAG = "FaceHal";
    private static final SimpleDateFormat FMT =
            new SimpleDateFormat("MM-dd HH:mm:ss.SSS", Locale.US);
    private static java.io.PrintWriter file;

    private Log() {}

    static synchronized void init(String path) {
        try {
            file = new java.io.PrintWriter(new java.io.FileWriter(path, true), true);
        } catch (Throwable ignored) {
        }
    }

    static void i(String msg) { out("I", msg); }
    static void w(String msg) { out("W", msg); }
    static void e(String msg) { out("E", msg); }

    private static void out(String level, String msg) {
        String line = FMT.format(new Date()) + " " + level + " " + msg;
        if (file != null) {
            file.println(line);
        }
        try {
            android.util.Log.println(level.equals("E") ? android.util.Log.ERROR
                    : level.equals("W") ? android.util.Log.WARN : android.util.Log.INFO, TAG, msg);
        } catch (Throwable ignored) {
        }
    }
}
