package com.gaokun3.face;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Size;

import java.util.Collections;

/** 前置摄像头取帧（JPEG，直接解码成RGB_565位图，便于FaceDetector使用）。 */
final class CameraSource {
    interface FrameListener {
        void onFrame(Bitmap bitmap);
    }

    private final Context context;
    private HandlerThread thread;
    private Handler handler;
    private CameraDevice device;
    private CameraCaptureSession session;
    private ImageReader reader;
    private FrameListener listener;
    private volatile boolean running;
    private String cameraId;
    private int sampleSize = 1;
    private boolean useYuv;
    private volatile Bitmap pending;
    private Thread worker;
    private volatile boolean workerRunning;

    CameraSource(Context context) {
        this.context = context;
    }

    boolean start(FrameListener l) {
        if (running) {
            this.listener = l;
            return true;
        }
        this.listener = l;
        thread = new HandlerThread("facecam");
        thread.start();
        handler = new Handler(thread.getLooper());
        try {
            CameraManager cm = (CameraManager) context.getSystemService(Context.CAMERA_SERVICE);
            String front = null;
            for (String id : cm.getCameraIdList()) {
                Integer facing = cm.getCameraCharacteristics(id)
                        .get(CameraCharacteristics.LENS_FACING);
                if (facing != null && facing == CameraCharacteristics.LENS_FACING_FRONT) {
                    front = id;
                    break;
                }
            }
            if (front == null) {
                Log.e("camera: no front camera");
                return false;
            }
            cameraId = front;
            Size size = pickSize(cm.getCameraCharacteristics(front));
            Log.i("camera: using " + front + " " + size);
            // 只用JPEG：本机相机HAL的JPEG编码走libjpeg-turbo，取一帧即可结束会话释放相机；
            // YUV_420_888在本机上未验证，不启用。
            int fmt = android.graphics.ImageFormat.JPEG;
            Log.i("camera: capture format " + (fmt == android.graphics.ImageFormat.JPEG ? "JPEG" : "YUV"));
            useYuv = fmt == android.graphics.ImageFormat.YUV_420_888;
            reader = ImageReader.newInstance(size.getWidth(), size.getHeight(), fmt, 3);
            reader.setOnImageAvailableListener(r -> {
                try (Image img = r.acquireLatestImage()) {
                    if (img == null) {
                        return;
                    }
                    Bitmap bmp;
                    if (useYuv) {
                        bmp = yuvToBitmap(img);
                    } else {
                        java.nio.ByteBuffer buf = img.getPlanes()[0].getBuffer();
                        byte[] data = new byte[buf.remaining()];
                        buf.get(data);
                        BitmapFactory.Options opt = new BitmapFactory.Options();
                        opt.inPreferredConfig = Bitmap.Config.RGB_565;
                        opt.inSampleSize = sampleSize;
                        bmp = BitmapFactory.decodeByteArray(data, 0, data.length, opt);
                    }
                    if (bmp != null) {
                        Bitmap old = pending;
                        pending = bmp;
                        if (old != null) {
                            old.recycle();
                        }
                    }
                } catch (Throwable t) {
                    Log.w("camera: frame handler exception: " + t);
                }
            }, handler);

            workerRunning = true;
            worker = new Thread(() -> {
                while (workerRunning) {
                    Bitmap b = pending;
                    if (b == null) {
                        try {
                            Thread.sleep(5);
                        } catch (InterruptedException e) {
                            break;
                        }
                        continue;
                    }
                    pending = null;
                    FrameListener fl = listener;
                    try {
                        if (fl != null) {
                            fl.onFrame(b);
                        }
                    } catch (Throwable t) {
                        Log.w("camera: process frame exception: " + t);
                    } finally {
                        b.recycle();
                    }
                }
            }, "faceproc");
            worker.start();

            cm.openCamera(front, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    device = camera;
                    try {
                        camera.createCaptureSession(
                                Collections.singletonList(reader.getSurface()),
                                new CameraCaptureSession.StateCallback() {
                                    @Override
                                    public void onConfigured(CameraCaptureSession s) {
                                        session = s;
                                        try {
                                            CaptureRequest.Builder b = camera.createCaptureRequest(
                                                    CameraDevice.TEMPLATE_PREVIEW);
                                            b.addTarget(reader.getSurface());
                                            b.set(CaptureRequest.CONTROL_AF_MODE,
                                                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
                                            s.setRepeatingRequest(b.build(), null, handler);
                                            running = true;
                                            Log.i("camera: preview started");
                                        } catch (Throwable t) {
                                            Log.e("camera: start preview failed: " + t);
                                        }
                                    }

                                    @Override
                                    public void onConfigureFailed(CameraCaptureSession s) {
                                        Log.e("camera: session configuration failed");
                                    }
                                }, handler);
                    } catch (Throwable t) {
                        Log.e("camera: create session exception: " + t);
                    }
                }

                @Override
                public void onDisconnected(CameraDevice camera) {
                    Log.w("camera: disconnected");
                }

                @Override
                public void onError(CameraDevice camera, int error) {
                    Log.e("camera: open error " + error);
                }
            }, handler);
            //最多等2秒打开
            for (int i = 0; i < 20 && !running; i++) {
                Thread.sleep(100);
            }
            return running;
        } catch (Throwable t) {
            Log.e("camera: start exception: " + t);
            return false;
        }
    }

    void stop() {
        if (!running && device == null && reader == null && thread == null) {
            return;
        }
        running = false;
        workerRunning = false;
        Bitmap b = pending;
        pending = null;
        if (b != null) {
            b.recycle();
        }
        listener = null;
        try {
            if (session != null) {
                session.close();
            }
        } catch (Throwable ignored) {
        }
        session = null;
        try {
            if (device != null) {
                device.close();
            }
        } catch (Throwable ignored) {
        }
        device = null;
        try {
            if (reader != null) {
                reader.close();
            }
        } catch (Throwable ignored) {
        }
        reader = null;
        if (thread != null) {
            thread.quitSafely();
        }
        thread = null;
        handler = null;
        Log.i("camera: closed");
    }

    /** YUV_420_888 → RGB_565位图（按行步长处理，兼容stride不为宽的情况）。 */
    private static Bitmap yuvToBitmap(Image img) {
        int w = img.getWidth();
        int h = img.getHeight();
        byte[] y = planeBytes(img.getPlanes()[0]);
        byte[] u = planeBytes(img.getPlanes()[1]);
        byte[] v = planeBytes(img.getPlanes()[2]);
        int yRow = img.getPlanes()[0].getRowStride();
        int uvRow = img.getPlanes()[1].getRowStride();
        int uvPix = img.getPlanes()[1].getPixelStride();
        int[] px = new int[w * h];
        for (int j = 0; j < h; j++) {
            int yOff = j * yRow;
            int uvOff = (j / 2) * uvRow;
            for (int i = 0; i < w; i++) {
                int Y = y[yOff + i] & 0xff;
                int uvIdx = uvOff + (i / 2) * uvPix;
                int U = (u[uvIdx] & 0xff) - 128;
                int V = (v[uvIdx] & 0xff) - 128;
                int r = Y + (int) (1.402f * V);
                int g = Y - (int) (0.344136f * U + 0.714136f * V);
                int b = Y + (int) (1.772f * U);
                r = r < 0 ? 0 : (r > 255 ? 255 : r);
                g = g < 0 ? 0 : (g > 255 ? 255 : g);
                b = b < 0 ? 0 : (b > 255 ? 255 : b);
                px[j * w + i] = (r & 0xf8) << 8 | (g & 0xfc) << 3 | (b >> 3);
            }
        }
        Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.RGB_565);
        bmp.setPixels(px, 0, w, 0, 0, w, h);
        return bmp;
    }

    private static byte[] planeBytes(Image.Plane p) {
        java.nio.ByteBuffer b = p.getBuffer();
        byte[] out = new byte[b.remaining()];
        b.get(out);
        return out;
    }

    private static Size pickSize(CameraCharacteristics cc) {
        StreamConfigurationMap map0 = cc.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        Size[] all = map0 == null ? null : map0.getOutputSizes(android.graphics.ImageFormat.JPEG);
        if (all != null) {
            StringBuilder sb = new StringBuilder();
            for (Size s : all) {
                sb.append(s.getWidth()).append('x').append(s.getHeight()).append(' ');
            }
            Log.i("camera: JPEG sizes " + sb);
        }
        StreamConfigurationMap map = cc.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        Size[] sizes = map == null ? null : map.getOutputSizes(android.graphics.ImageFormat.JPEG);
        if (sizes == null) {
            return new Size(640, 480);
        }
        //用1280x960：人脸像素多，活体模型才判得准（处理已与采集解耦，不会拖慢帧率）
        for (Size s : sizes) {
            if (s.getWidth() == 1280 && s.getHeight() == 960) {
                return s;
            }
        }
        Size best = null;
        for (Size s : sizes) {
            if (s.getWidth() <= 1600 && (best == null || s.getWidth() > best.getWidth())) {
                best = s;
            }
        }
        return best == null ? sizes[0] : best;
    }
}
