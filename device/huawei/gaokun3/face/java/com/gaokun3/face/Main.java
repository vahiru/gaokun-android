package com.gaokun3.face;

import java.io.File;
import java.io.FileWriter;

/**
 * app_process入口：注册IFace/default并常驻。
 *
 * 只做服务本身的事，没有调试子命令：识别参数的调整靠改源码重新编译，不靠命令行开关。
 */
public final class Main {
    /** 模型目录，由Android.bp的prebuilt_etc装到/vendor/etc/facehal/models。 */
    private static final String ASSETS = "/vendor/etc/facehal";
    /** 模板与日志，父目录由init.gaokun3.rc在post-fs-data创建。 */
    private static final String DATA = "/data/vendor/gaokun3/facehal";
    /** TFLite原生库，按cc_prebuilt_library_shared装到/vendor/lib64。 */
    private static final String TFLITE = "/vendor/etc/facehal/lib/libtensorflowlite_jni.so";

    private Main() {}

    public static void main(String[] args) {
        Log.init(DATA + "/facehal.log");
        Log.i("starting facehal");

        File dir = new File(DATA);
        //noinspection ResultOfMethodCallIgnored
        dir.mkdirs();

        // 开机阶段框架或相机服务可能还没就绪：先重试一分钟，再决定不注册。
        Engine engine = null;
        for (int i = 0; i < 30 && engine == null; i++) {
            engine = buildEngine(dir);
            if (engine == null) {
                if (i % 10 == 0) {
                    Log.w("engine not ready, retrying (attempt " + (i + 1) + ")");
                }
                try {
                    Thread.sleep(2000);
                } catch (InterruptedException e) {
                    return;
                }
            }
        }
        if (engine == null) {
            // 模型或相机不可用：不注册服务，设置里显示人脸不可用，而不是假装成功。
            write(dir, "fail");
            Log.e("no engine, IFace not registered");
            while (true) {
                try {
                    Thread.sleep(60000);
                } catch (InterruptedException e) {
                    return;
                }
            }
        }

        Hal hal = new Hal(new File(dir, "templates"), engine);
        Reflect.markVintfStability(hal);

        // servicemanager可能还没起来，也可能VINTF尚未就绪：一直重试。
        boolean ok = false;
        for (int i = 0; i < 120 && !ok; i++) {
            ok = Reflect.addService(Hal.NAME, hal);
            if (ok) {
                break;
            }
            if (i % 10 == 0) {
                Log.w("register failed, attempt " + (i + 1) + ", retrying in 2s");
            }
            try {
                Thread.sleep(2000);
            } catch (InterruptedException e) {
                return;
            }
        }
        Log.i("registered " + Hal.NAME + " -> " + ok);
        write(dir, ok ? "ok" : "fail");

        // 常驻
        while (true) {
            try {
                Thread.sleep(60000);
            } catch (InterruptedException e) {
                Log.w("interrupted, exiting");
                return;
            }
        }
    }

    /** 有模型、原生库和系统Context就建引擎；失败返回null，由调用方决定不注册服务。 */
    private static Engine buildEngine(File dataDir) {
        try {
            Embedder embedder = new Embedder();
            boolean ok = embedder.load(TFLITE, ASSETS + "/models/MobileFaceNet.tflite");
            Object ctx = Reflect.systemContext();
            if (!ok || !(ctx instanceof android.content.Context)) {
                Log.e("engine: embedder unavailable (ok=" + ok + ", ctx=" + ctx + ")");
                return null;
            }
            AntiSpoof antiSpoof = new AntiSpoof();
            boolean live = antiSpoof.load(TFLITE, ASSETS + "/models/FaceAntiSpoofing.tflite");
            Log.i("engine: camera face recognition, liveness=" + live);
            return new FaceEngine(dataDir, embedder, live ? antiSpoof : null,
                    new CameraSource((android.content.Context) ctx));
        } catch (Throwable t) {
            Log.e("engine: init failed: " + t);
            return null;
        }
    }

    /** 供init拉起后的自检：ok/fail。 */
    private static void write(File dir, String text) {
        try (FileWriter w = new FileWriter(new File(dir, "status"))) {
            w.write(text + "\n");
        } catch (Throwable ignored) {
        }
    }
}
