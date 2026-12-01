package com.gaokun3.face;

import android.hardware.biometrics.common.ICancellationSignal;
import android.hardware.biometrics.face.AcquiredInfo;
import android.hardware.biometrics.face.Cell;
import android.hardware.biometrics.face.EnrollmentStage;
import android.hardware.biometrics.face.EnrollmentStageConfig;
import android.hardware.biometrics.face.ISession;
import android.hardware.biometrics.face.ISessionCallback;
import android.hardware.common.NativeHandle;
import android.hardware.keymaster.HardwareAuthToken;
import android.os.RemoteException;

import java.util.ArrayList;
import java.util.List;

/** 一次HAL session：把框架的enroll / authenticate调用转给Engine。 */
final class Session extends ISession.Stub {
    private final ISessionCallback cb;
    private final int userId;
    private final Store store;
    private final Engine engine;
    private final ICancellationSignal cancelSignal = new ICancellationSignal.Stub() {
        @Override
        public void cancel() {
            engine.cancel();
        }
    };
    private volatile boolean closed;

    Session(ISessionCallback cb, int userId, Store store, Engine engine) {
        this.cb = cb;
        this.userId = userId;
        this.store = store;
        this.engine = engine;
    }

    @Override
    public void generateChallenge() {
        try {
            cb.onChallengeGenerated(0);
        } catch (RemoteException e) {
            Log.w("onChallengeGenerated: " + e);
        }
    }

    @Override
    public void revokeChallenge(long challenge) {
        try {
            cb.onChallengeRevoked(challenge);
        } catch (RemoteException e) {
            Log.w("onChallengeRevoked: " + e);
        }
    }

    @Override
    public EnrollmentStageConfig[] getEnrollmentConfig(byte enrollmentType) {
        EnrollmentStageConfig cfg = new EnrollmentStageConfig();
        cfg.stage = EnrollmentStage.HOLD_STILL_IN_CENTER;
        List<Cell> cells = new ArrayList<>();
        Cell cell = new Cell();
        cells.add(cell);
        cfg.cells = cells;
        return new EnrollmentStageConfig[]{cfg};
    }

    @Override
    public ICancellationSignal enroll(HardwareAuthToken hat, byte type, byte[] features,
                                      NativeHandle previewSurface) {
        Log.i("enroll(user=" + userId + ")");
        engine.enroll(userId, new ListenerBridge() {
            @Override
            public void onEnrollProgress(int progress, int errorCode) {
                try {
                    if (errorCode != 0) {
                        cb.onError((byte) errorCode, 0);
                        return;
                    }
                    //进度用「已录入的enrollmentId, remaining」表达；录入完成时remaining=0
                    if (progress >= 100) {
                        int id = store.newEnrollmentId();
                        cb.onEnrollmentProgress(id, 0);
                        cb.onEnrollmentFrame(enrollFrame(AcquiredInfo.GOOD));
                        engine.cancel();
                    } else {
                        cb.onEnrollmentFrame(enrollFrame(AcquiredInfo.SENSOR_DIRTY));
                    }
                } catch (RemoteException e) {
                    Log.w("onEnrollment: " + e);
                }
            }

            @Override
            public void onEnrollDone(int enrollmentId, int errorCode) {
                //完成回调已在进度回调里处理
            }
        });
        return cancelSignal;
    }

    private android.hardware.biometrics.face.EnrollmentFrame enrollFrame(byte acquiredInfo) {
        android.hardware.biometrics.face.EnrollmentFrame f =
                new android.hardware.biometrics.face.EnrollmentFrame();
        f.stage = EnrollmentStage.HOLD_STILL_IN_CENTER;
        f.cell = new Cell();
        f.data = baseFrame(acquiredInfo);
        return f;
    }

    private android.hardware.biometrics.face.BaseFrame baseFrame(byte acquiredInfo) {
        android.hardware.biometrics.face.BaseFrame b =
                new android.hardware.biometrics.face.BaseFrame();
        b.acquiredInfo = acquiredInfo;
        b.isCancellable = true;
        return b;
    }

    @Override
    public ICancellationSignal authenticate(long operationId) {
        Log.i("authenticate(op=" + operationId + ", user=" + userId + ")");
        engine.authenticate(userId, new ListenerBridge() {
            @Override
            public void onAuthAcquired(int acquiredInfo) {
                try {
                    android.hardware.biometrics.face.AuthenticationFrame f =
                            new android.hardware.biometrics.face.AuthenticationFrame();
                    f.data = baseFrame((byte) acquiredInfo);
                    cb.onAuthenticationFrame(f);
                } catch (RemoteException e) {
                    Log.w("onAuthenticationFrame: " + e);
                }
            }

            @Override
            public void onAuthSuccess(int enrollmentId) {
                try {
                    int[] ids = store.enrollmentIds();
                    int id = enrollmentId != 0 ? enrollmentId : (ids.length > 0 ? ids[0] : 1);
                    cb.onAuthenticationSucceeded(id, authToken());
                } catch (RemoteException e) {
                    Log.w("onAuthenticationSucceeded: " + e);
                }
            }

            @Override
            public void onAuthFailed() {
                try {
                    cb.onAuthenticationFailed();
                } catch (RemoteException e) {
                    Log.w("onAuthenticationFailed: " + e);
                }
            }
        });
        return cancelSignal;
    }

    @Override
    public ICancellationSignal detectInteraction() {
        engine.detectInteraction(new ListenerBridge() {
            @Override
            public void onInteractionDetected() {
                try {
                    cb.onInteractionDetected();
                } catch (RemoteException e) {
                    Log.w("onInteractionDetected: " + e);
                }
            }
        });
        return cancelSignal;
    }

    @Override
    public void enumerateEnrollments() {
        try {
            cb.onEnrollmentsEnumerated(store.enrollmentIds());
        } catch (RemoteException e) {
            Log.w("onEnrollmentsEnumerated: " + e);
        }
    }

    @Override
    public void removeEnrollments(int[] enrollmentIds) {
        if (enrollmentIds != null) {
            for (int id : enrollmentIds) {
                store.remove(id);
            }
        }
        try {
            cb.onEnrollmentsRemoved(enrollmentIds == null ? new int[0] : enrollmentIds);
        } catch (RemoteException e) {
            Log.w("onEnrollmentsRemoved: " + e);
        }
    }

    @Override
    public void getFeatures() {
        try {
            cb.onFeaturesRetrieved(new byte[0]);
        } catch (RemoteException e) {
            Log.w("onFeaturesRetrieved: " + e);
        }
    }

    @Override
    public void setFeature(HardwareAuthToken hat, byte feature, boolean enabled) {
        try {
            cb.onFeatureSet(feature);
        } catch (RemoteException e) {
            Log.w("onFeatureSet: " + e);
        }
    }

    @Override
    public void getAuthenticatorId() {
        try {
            cb.onAuthenticatorIdRetrieved(store.authenticatorId());
        } catch (RemoteException e) {
            Log.w("onAuthenticatorIdRetrieved: " + e);
        }
    }

    @Override
    public void invalidateAuthenticatorId() {
        store.invalidateAuthenticatorId();
        try {
            cb.onAuthenticatorIdInvalidated(store.authenticatorId());
        } catch (RemoteException e) {
            Log.w("onAuthenticatorIdInvalidated: " + e);
        }
    }

    @Override
    public void resetLockout(HardwareAuthToken hat) {
        try {
            cb.onLockoutCleared();
        } catch (RemoteException e) {
            Log.w("onLockoutCleared: " + e);
        }
    }

    // ---- V2+ 方法：框架按接口版本决定是否调用，这里补齐以免AbstractMethodError ----

    public int getInterfaceVersion() {
        return 1;
    }

    public String getInterfaceHash() {
        return "3b10f5094c5af9fe551093597fab007d1e148256";
    }

    @Override
    public ICancellationSignal authenticateWithContext(long operationId,
                                                       android.hardware.biometrics.common.OperationContext context) {
        return authenticate(operationId);
    }

    @Override
    public ICancellationSignal enrollWithContext(HardwareAuthToken hat, byte type, byte[] features,
                                                 NativeHandle previewSurface,
                                                 android.hardware.biometrics.common.OperationContext context) {
        return enroll(hat, type, features, previewSurface);
    }

    @Override
    public ICancellationSignal detectInteractionWithContext(
            android.hardware.biometrics.common.OperationContext context) {
        return detectInteraction();
    }

    @Override
    public void onContextChanged(android.hardware.biometrics.common.OperationContext context) {
        Log.i("session.onContextChanged");
    }

    @Override
    public ICancellationSignal enrollWithOptions(
            android.hardware.biometrics.face.FaceEnrollOptions options) {
        Log.i("session.enrollWithOptions");
        return enroll(null, (byte) 1, new byte[0], null);
    }

    @Override
    public void close() {
        closed = true;
        engine.cancel();
        try {
            cb.onSessionClosed();
        } catch (RemoteException e) {
            Log.w("onSessionClosed: " + e);
        }
    }

    boolean isClosed() {
        return closed;
    }

    /** V1里弱强度传感器不需要真HAT，但要给框架一个结构完整的对象。 */
    private HardwareAuthToken authToken() {
        HardwareAuthToken hat = new HardwareAuthToken();
        hat.challenge = 0;
        hat.userId = userId;
        hat.authenticatorId = store.authenticatorId();
        hat.authenticatorType = android.hardware.keymaster.HardwareAuthenticatorType.PASSWORD;
        hat.timestamp = new android.hardware.keymaster.Timestamp();
        hat.timestamp.milliSeconds = System.currentTimeMillis();
        hat.mac = new byte[0];
        return hat;
    }

    /** 只需要覆盖关心的回调。 */
    private abstract static class ListenerBridge implements Engine.Listener {
        @Override
        public void onEnrollProgress(int progress, int errorCode) {
        }

        @Override
        public void onEnrollDone(int enrollmentId, int errorCode) {
        }

        @Override
        public void onAuthAcquired(int acquiredInfo) {
        }

        @Override
        public void onAuthSuccess(int enrollmentId) {
        }

        @Override
        public void onAuthFailed() {
        }

        @Override
        public void onInteractionDetected() {
        }

        @Override
        public void onError(int error) {
        }
    }
}
