package com.gaokun3.face;

import android.graphics.Bitmap;
import android.graphics.Rect;
import android.media.FaceDetector;

import java.io.File;

/**
 * 真引擎：前置相机 + FaceDetector定位 + MobileFaceNet特征比对，
 * 并用被动反欺诈模型做保守的活体判断。
 *
 * 活体策略（目标是"不降低真人解锁成功率"）：
 *  - 相似度够且spoof分低 → 立即放行；
 *  - 相似度够但spoof分不低 → 继续等到超时；
 *  - 超时仍不低：只有平均spoof分很高（明显是照片/屏幕）才拒绝，否则放行并记日志。
 */
final class FaceEngine implements Engine {
    private static final int ENROLL_SAMPLES = 4;
    private static final float MATCH_THRESHOLD = 0.62f;
    private static final long ENROLL_TIMEOUT_MS = 12000;
    private static final long AUTH_TIMEOUT_MS = 6000;

    /** spoof分低于此值视为“明确的真人”。 */
    private static final float SPOOF_LIVE = 0.45f;
    /** spoof分高于此值视为“高怀疑假脸”。 */
    private static final float SPOOF_REJECT = 0.75f;
    /** 连续多少帧“相似度够 + 活体分低”才立即放行（防单帧误判）。 */
    private static final int LIVE_FRAMES = 2;
    /** 参与统计的最少帧数。 */
    private static final int SPOOF_MIN_SAMPLES = 3;

    private final File dataDir;
    private final Embedder embedder;
    private final AntiSpoof antiSpoof;
    private final CameraSource camera;
    private volatile boolean canceled;
    private volatile Listener listener;
    private final Object lock = new Object();

    FaceEngine(File dataDir, Embedder embedder, AntiSpoof antiSpoof, CameraSource camera) {
        this.dataDir = dataDir;
        this.embedder = embedder;
        this.antiSpoof = antiSpoof;
        this.camera = camera;
    }

    @Override
    public void prepare() {
        if (embedder.ready()) {
            Thread t = new Thread(() -> embedder.embed(
                    Bitmap.createBitmap(112, 112, Bitmap.Config.ARGB_8888)), "warmup");
            t.setDaemon(true);
            t.start();
        }
    }

    @Override
    public void enroll(int userId, Listener l) {
        synchronized (lock) {
            listener = l;
            canceled = false;
            Store store = new Store(new File(dataDir, "templates"), userId);
            int[] collected = {0};
            float[][] samples = new float[ENROLL_SAMPLES][];
            long deadline = System.currentTimeMillis() + ENROLL_TIMEOUT_MS;
            boolean ok = camera.start(bmp -> {
                if (canceled || collected[0] >= ENROLL_SAMPLES) {
                    return;
                }
                Bitmap crop = cropFace(bmp);
                if (crop == null) {
                    return;
                }
                float[] v = embedder.embed(crop);
                crop.recycle();
                if (v == null) {
                    return;
                }
                if (collected[0] < samples.length) {
                    samples[collected[0]] = v;
                }
                collected[0]++;
                Listener ls = listener;
                if (ls != null) {
                    ls.onEnrollProgress(Math.min(90, collected[0] * 90 / ENROLL_SAMPLES), 0);
                }
                if (collected[0] >= ENROLL_SAMPLES) {
                    float[] avg = average(samples, collected[0]);
                    int id = store.newEnrollmentId();
                    store.saveEmbedding(id, avg);
                    Log.i("enroll: template saved id=" + id + " samples=" + collected[0]);
                    if (ls != null) {
                        ls.onEnrollProgress(100, 0);
                        ls.onEnrollDone(id, 0);
                    }
                    camera.stop();
                }
            });
            if (!ok) {
                Log.e("enroll: camera start failed");
                if (l != null) {
                    l.onEnrollDone(0, 1);
                }
                return;
            }
            while (!canceled && collected[0] < ENROLL_SAMPLES
                    && System.currentTimeMillis() < deadline) {
                try {
                    Thread.sleep(100);
                } catch (InterruptedException e) {
                    break;
                }
            }
            if (collected[0] < ENROLL_SAMPLES) {
                Log.w("enroll: timeout, collected " + collected[0] + " samples");
                if (l != null) {
                    l.onError(2);
                }
            }
            camera.stop();
        }
    }

    @Override
    public void authenticate(int userId, Listener l) {
        synchronized (lock) {
            listener = l;
            canceled = false;
            Store store = new Store(new File(dataDir, "templates"), userId);
            java.util.Map<Integer, float[]> templates = store.loadEmbeddings();
            if (templates.isEmpty()) {
                Log.w("auth: no enrolled template");
                if (l != null) {
                    l.onAuthFailed();
                }
                return;
            }
            float[] best = {-1f};
            int[] bestId = {-1};
            int[] spoofSamples = {0};
            int[] spoofHigh = {0};
            int[] liveStreak = {0};
            int[] frameCount = {0};
            long deadline = System.currentTimeMillis() + AUTH_TIMEOUT_MS;
            boolean[] unlocked = {false};
            boolean ok = camera.start(bmp -> {
                if (canceled || unlocked[0]) {
                    return;
                }
                Bitmap crop = cropFace(bmp);
                if (crop == null) {
                    return;
                }
                float[] v = embedder.embed(crop);
                if (v == null) {
                    crop.recycle();
                    return;
                }
                int id = -1;
                float sim = -1f;
                for (java.util.Map.Entry<Integer, float[]> e : templates.entrySet()) {
                    float s = Embedder.cosine(v, e.getValue());
                    if (s > sim) {
                        sim = s;
                        id = e.getKey();
                    }
                }
                if (sim > best[0]) {
                    best[0] = sim;
                    bestId[0] = id;
                }
                float spoof = -1f;
                frameCount[0]++;
                boolean trustworthy = crop.getWidth() >= 160 && meanLuma(crop) >= 45;
                boolean wantSpoof = antiSpoof != null && antiSpoof.ready() && sim >= 0.5f
                        && trustworthy
                        && (frameCount[0] % 2 == 0 || liveStreak[0] == LIVE_FRAMES - 1);
                if (wantSpoof) {
                    spoof = antiSpoof.spoofScore(crop);
                    if (spoof >= 0) {
                        spoofSamples[0]++;
                        if (spoof >= SPOOF_REJECT) {
                            spoofHigh[0]++;
                        }
                    }
                    Log.i("auth: sim=" + fmt(sim) + " spoof=" + fmt(spoof)
                            + " live frames=" + liveStreak[0]);
                }
                crop.recycle();
                boolean live = spoof < 0 || spoof <= SPOOF_LIVE;
                if (sim >= MATCH_THRESHOLD && live) {
                    liveStreak[0]++;
                } else {
                    liveStreak[0] = 0;
                }
                if (liveStreak[0] >= LIVE_FRAMES) {
                    unlocked[0] = true;
                    Listener ls = listener;
                    if (ls != null) {
                        Log.i("auth: " + liveStreak[0] + " consecutive frames passed, accept");
                        ls.onAuthSuccess(bestId[0]);
                    }
                    camera.stop();
                }
            });
            if (!ok) {
                Log.e("auth: camera start failed");
                if (l != null) {
                    l.onAuthFailed();
                }
                return;
            }
            while (!canceled && !unlocked[0] && System.currentTimeMillis() < deadline) {
                try {
                    Thread.sleep(100);
                } catch (InterruptedException e) {
                    break;
                }
            }
            camera.stop();
            if (unlocked[0] || canceled) {
                return;
            }
            if (best[0] < MATCH_THRESHOLD) {
                Log.i("auth: timeout, no match, best similarity " + fmt(best[0]));
                if (l != null) {
                    l.onAuthFailed();
                }
                return;
            }
            //相似度够，但一直没有“连续真人帧”
            boolean strongSpoof = spoofSamples[0] >= SPOOF_MIN_SAMPLES
                    && spoofHigh[0] * 2 >= spoofSamples[0];
            Log.i("auth: timeout, similarity " + fmt(best[0]) + ", liveness samples " + spoofSamples[0]
                    + " high suspicion " + spoofHigh[0] + " -> " + (strongSpoof ? "reject" : "accept"));
            if (strongSpoof) {
                if (l != null) {
                    l.onAuthFailed();
                }
            } else {
                Listener ls = listener;
                if (ls != null) {
                    ls.onAuthSuccess(bestId[0]);
                }
            }
        }
    }

    @Override
    public void detectInteraction(Listener l) {
        synchronized (lock) {
            listener = l;
            canceled = false;
            long deadline = System.currentTimeMillis() + 3000;
            boolean[] found = {false};
            boolean ok = camera.start(bmp -> {
                if (canceled || found[0]) {
                    return;
                }
                Bitmap crop = cropFace(bmp);
                if (crop != null) {
                    crop.recycle();
                    found[0] = true;
                    Listener ls = listener;
                    if (ls != null) {
                        ls.onInteractionDetected();
                    }
                    camera.stop();
                }
            });
            if (!ok) {
                return;
            }
            while (!canceled && !found[0] && System.currentTimeMillis() < deadline) {
                try {
                    Thread.sleep(100);
                } catch (InterruptedException e) {
                    break;
                }
            }
            camera.stop();
        }
    }

    @Override
    public void cancel() {
        canceled = true;
        camera.stop();
    }

    /** 检测人脸并裁成正方形；没有脸返回null。检测在320宽的小图做，裁切回原图。 */
    private static Bitmap cropFace(Bitmap src) {
        try {
            int dw = 320;
            int dh = Math.max(1, src.getHeight() * dw / src.getWidth());
            Bitmap small = Bitmap.createScaledBitmap(src, dw, dh, true);
            Bitmap bmp = small;
            if (bmp.getConfig() != Bitmap.Config.RGB_565) {
                Bitmap copy = bmp.copy(Bitmap.Config.RGB_565, false);
                if (copy == null) {
                    return null;
                }
                bmp = copy;
            }
            FaceDetector detector = new FaceDetector(bmp.getWidth(), bmp.getHeight(), 1);
            FaceDetector.Face[] faces = new FaceDetector.Face[1];
            int n = detector.findFaces(bmp, faces);
            if (bmp != small) {
                bmp.recycle();
            }
            small.recycle();
            if (n < 1 || faces[0] == null) {
                return null;
            }
            float scale = src.getWidth() / (float) dw;
            android.graphics.PointF mid = new android.graphics.PointF();
            faces[0].getMidPoint(mid);
            mid.x *= scale;
            mid.y *= scale;
            float eyes = faces[0].eyesDistance() * scale;
            Rect rect = cropRect(mid, eyes, src.getWidth(), src.getHeight());
            if (rect == null) {
                return null;
            }
            return Bitmap.createBitmap(src, rect.left, rect.top, rect.width(), rect.height());
        } catch (Throwable t) {
            Log.w("cropFace exception: " + t);
            return null;
        }
    }

    private static Rect cropRect(android.graphics.PointF mid, float eyes, int w, int h) {
        if (eyes < 4) {
            return null;
        }
        float half = eyes * 2.2f;
        int cx = (int) mid.x;
        int cy = (int) (mid.y + eyes * 0.2f);
        int left = Math.max(0, (int) (cx - half));
        int top = Math.max(0, (int) (cy - half));
        int right = Math.min(w, (int) (cx + half));
        int bottom = Math.min(h, (int) (cy + half));
        int size = Math.min(right - left, bottom - top);
        if (size < 40) {
            return null;
        }
        return new Rect(left, top, left + size, top + size);
    }

    private static float[] average(float[][] samples, int n) {
        int dim = 0;
        int count = 0;
        for (int i = 0; i < n; i++) {
            if (samples[i] != null) {
                dim = samples[i].length;
                count++;
            }
        }
        float[] out = new float[dim];
        for (int i = 0; i < n; i++) {
            if (samples[i] == null) {
                continue;
            }
            for (int j = 0; j < dim; j++) {
                out[j] += samples[i][j];
            }
        }
        double norm = 0;
        for (int j = 0; j < dim; j++) {
            out[j] /= count;
            norm += out[j] * (double) out[j];
        }
        norm = Math.sqrt(norm);
        if (norm > 1e-6) {
            for (int j = 0; j < dim; j++) {
                out[j] /= (float) norm;
            }
        }
        return out;
    }

    /** 人脸裁剪的平均亮度，用来判断活体分数是否可信。 */
    private static int meanLuma(Bitmap bmp) {
        try {
            int w = bmp.getWidth();
            int h = bmp.getHeight();
            int[] px = new int[w * h];
            bmp.getPixels(px, 0, w, 0, 0, w, h);
            long sum = 0;
            for (int p : px) {
                int r = (p >> 16) & 0xff;
                int g = (p >> 8) & 0xff;
                int b = p & 0xff;
                sum += (r * 299 + g * 587 + b * 114) / 1000;
            }
            return (int) (sum / px.length);
        } catch (Throwable t) {
            return 0;
        }
    }

    private static String fmt(float v) {
        return String.format(java.util.Locale.US, "%.3f", v);
    }
}
