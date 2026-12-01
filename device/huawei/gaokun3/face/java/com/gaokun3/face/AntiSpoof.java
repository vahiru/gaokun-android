package com.gaokun3.face;

import android.graphics.Bitmap;

import org.tensorflow.lite.Interpreter;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.HashMap;
import java.util.Map;

/** 被动2D反欺诈：输出spoof分数（越大越像攻击），判定阈值在FaceEngine里。 */
final class AntiSpoof {
    private static final int SIZE = 256;
    private Interpreter interp;
    private int outA = -1;
    private int outB = -1;

    boolean load(String libPath, String modelPath) {
        try {
            System.load(libPath);
        } catch (Throwable t) {
            Log.w("antispoof: System.load failed: " + t);
        }
        try {
            interp = new Interpreter(new File(modelPath), new Interpreter.Options());
            outA = interp.getOutputIndex("Identity");
            outB = interp.getOutputIndex("Identity_1");
            Log.i("antispoof: model loaded, outputIdx=" + outA + "," + outB
                    + " input=" + java.util.Arrays.toString(interp.getInputTensor(0).shape()));
            return outA >= 0 && outB >= 0;
        } catch (Throwable t) {
            Log.e("antispoof: model load failed: " + t);
            interp = null;
            return false;
        }
    }

    boolean ready() {
        return interp != null;
    }

    /** 暗光下模型会把真人判成假脸，先做一次亮度归一化（均值拉到约110，增益上限3倍）。 */
    static Bitmap normalizeBrightness(Bitmap src, int target) {
        int w = src.getWidth();
        int h = src.getHeight();
        int[] px = new int[w * h];
        src.getPixels(px, 0, w, 0, 0, w, h);
        long sum = 0;
        for (int p : px) {
            int r = (p >> 16) & 0xff;
            int g = (p >> 8) & 0xff;
            int b = p & 0xff;
            sum += (r * 299 + g * 587 + b * 114) / 1000;
        }
        float mean = (float) sum / px.length;
        if (mean < 1) {
            mean = 1;
        }
        float gain = Math.min(3.0f, target / mean);
        if (gain <= 1.02f) {
            return src;
        }
        for (int i = 0; i < px.length; i++) {
            int p = px[i];
            int r = Math.min(255, (int) (((p >> 16) & 0xff) * gain));
            int g = Math.min(255, (int) (((p >> 8) & 0xff) * gain));
            int b = Math.min(255, (int) ((p & 0xff) * gain));
            px[i] = 0xff000000 | (r << 16) | (g << 8) | b;
        }
        Bitmap out = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        out.setPixels(px, 0, w, 0, 0, w, h);
        return out;
    }

    /** @return spoof概率（0=真人，1=攻击）；失败返回 -1 */
    synchronized float spoofScore(Bitmap face) {
        if (interp == null || face == null) {
            return -1f;
        }
        try {
            Bitmap scaled = Bitmap.createScaledBitmap(face, SIZE, SIZE, true);
            int[] px = new int[SIZE * SIZE];
            scaled.getPixels(px, 0, SIZE, 0, 0, SIZE, SIZE);
            if (scaled != face) {
                scaled.recycle();
            }
            ByteBuffer buf = ByteBuffer.allocateDirect(4 * SIZE * SIZE * 3)
                    .order(ByteOrder.nativeOrder());
            for (int p : px) {
                buf.putFloat(((p >> 16) & 0xff) / 255f);
                buf.putFloat(((p >> 8) & 0xff) / 255f);
                buf.putFloat((p & 0xff) / 255f);
            }
            buf.rewind();
            float[][] cls = new float[1][8];
            float[][] mask = new float[1][8];
            Map<Integer, Object> outputs = new HashMap<>();
            outputs.put(outA, cls);
            outputs.put(outB, mask);
            interp.runForMultipleInputsOutputs(new Object[]{buf}, outputs);
            float score = 0;
            for (int i = 0; i < 8; i++) {
                score += Math.abs(cls[0][i]) * mask[0][i];
            }
            return score < 0 ? 0 : (score > 1 ? 1 : score);
        } catch (Throwable t) {
            Log.e("antispoof: inference failed: " + t);
            return -1f;
        }
    }
}
