package com.gaokun3.face;

import android.graphics.Bitmap;

import org.tensorflow.lite.DataType;
import org.tensorflow.lite.Interpreter;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;

/** MobileFaceNet特征提取（112×112输入，输出做L2归一化后的余弦相似度可直接比）。 */
final class Embedder {
    private Interpreter interp;
    private int inW = 112;
    private int inH = 112;
    private int batch = 1;
    private int outDim = 128;
    private boolean floatInput = true;
    private boolean floatOutput = true;

    boolean load(String libPath, String modelPath) {
        try {
            System.load(libPath);
        } catch (Throwable t) {
            Log.e("tflite: load library failed: " + t);
            return false;
        }
        try {
            interp = new Interpreter(new File(modelPath));
            int[] in = interp.getInputTensor(0).shape();
            android.util.Log.i("EtaFaceHal", "tflite: input shape=" + java.util.Arrays.toString(in)
                    + " numBytes=" + interp.getInputTensor(0).numBytes()
                    + " inputCount=" + interp.getInputTensorCount());
            // [1, H, W, 3]
            batch = in.length == 4 ? in[0] : 1;
            inH = in[in.length - 3];
            inW = in[in.length - 2];
            floatInput = interp.getInputTensor(0).dataType() == DataType.FLOAT32;
            int[] out = interp.getOutputTensor(0).shape();
            outDim = out[out.length - 1];
            floatOutput = interp.getOutputTensor(0).dataType() == DataType.FLOAT32;
            Log.i("tflite: model loaded, input=" + inH + "x" + inW
                    + " floatIn=" + floatInput + " outDim=" + outDim + " floatOut=" + floatOutput);
            return true;
        } catch (Throwable t) {
            Log.e("tflite: load model failed: " + t);
            return false;
        }
    }

    boolean ready() {
        return interp != null;
    }

    /** @return L2归一化的特征向量；失败返回null */
    synchronized float[] embed(Bitmap face) {
        if (interp == null || face == null) {
            return null;
        }
        try {
            Bitmap scaled = Bitmap.createScaledBitmap(face, inW, inH, true);
            int[] pixels = new int[inW * inH];
            scaled.getPixels(pixels, 0, inW, 0, 0, inW, inH);
            if (scaled != face) {
                scaled.recycle();
            }
            if (floatInput) {
                ByteBuffer buf = ByteBuffer.allocateDirect(4 * batch * inW * inH * 3)
                        .order(ByteOrder.nativeOrder());
                FloatBuffer fb = buf.asFloatBuffer();
                for (int i = 0; i < batch; i++) {
                    for (int p : pixels) {
                        int r = (p >> 16) & 0xff;
                        int g = (p >> 8) & 0xff;
                        int b = p & 0xff;
                        fb.put((r - 127.5f) / 128f);
                        fb.put((g - 127.5f) / 128f);
                        fb.put((b - 127.5f) / 128f);
                    }
                }
                fb.rewind();
                float[][] out = new float[batch][outDim];
                interp.run(buf, out);
                return l2(out[0]);
            } else {
                ByteBuffer buf = ByteBuffer.allocateDirect(inW * inH * 3)
                        .order(ByteOrder.nativeOrder());
                for (int p : pixels) {
                    buf.put((byte) ((p >> 16) & 0xff));
                    buf.put((byte) ((p >> 8) & 0xff));
                    buf.put((byte) (p & 0xff));
                }
                buf.rewind();
                byte[][] out = new byte[1][outDim];
                interp.run(buf, out);
                float[] f = new float[outDim];
                for (int i = 0; i < outDim; i++) {
                    f[i] = (out[0][i] & 0xff) / 255f;
                }
                return l2(f);
            }
        } catch (Throwable t) {
            Log.e("tflite: inference failed: " + t);
            return null;
        }
    }

    static float cosine(float[] a, float[] b) {
        if (a == null || b == null || a.length != b.length) {
            return -1f;
        }
        float s = 0;
        for (int i = 0; i < a.length; i++) {
            s += a[i] * b[i];
        }
        return s;
    }

    private static float[] l2(float[] v) {
        double n = 0;
        for (float x : v) {
            n += x * x;
        }
        n = Math.sqrt(n);
        if (n < 1e-6) {
            return v;
        }
        float[] out = new float[v.length];
        for (int i = 0; i < v.length; i++) {
            out[i] = (float) (v[i] / n);
        }
        return out;
    }
}
