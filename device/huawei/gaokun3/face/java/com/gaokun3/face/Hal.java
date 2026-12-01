package com.gaokun3.face;

import android.hardware.biometrics.face.IFace;
import android.hardware.biometrics.face.ISessionCallback;
import android.hardware.biometrics.face.SensorProps;
import android.hardware.biometrics.common.CommonProps;
import android.hardware.biometrics.common.ComponentInfo;
import android.hardware.biometrics.common.SensorStrength;

import java.io.File;

/** IFace实现：只报一个RGB、Class 2（WEAK）的人脸传感器。 */
final class Hal extends IFace.Stub {
    static final String NAME = "android.hardware.biometrics.face.IFace/default";
    static final int SENSOR_ID = 4;

    private final File dataDir;
    private final Engine engine;

    Hal(File dataDir, Engine engine) {
        this.dataDir = dataDir;
        this.engine = engine;
    }

    /** 接口版本：与VINTF里声明的1保持一致，让框架只走V1路径。 */
    public int getInterfaceVersion() {
        return 1;
    }

    public String getInterfaceHash() {
        return "3b10f5094c5af9fe551093597fab007d1e148256";
    }

    @Override
    public SensorProps[] getSensorProps() {
        CommonProps common = new CommonProps();
        common.sensorId = SENSOR_ID;
        common.sensorStrength = SensorStrength.WEAK;
        common.maxEnrollmentsPerUser = 5;
        ComponentInfo ci = new ComponentInfo();
        ci.componentId = "com.gaokun3.face";
        ci.hardwareVersion = "software";
        ci.firmwareVersion = "1";
        ci.serialNumber = "";
        ci.softwareVersion = "0.1";
        common.componentInfo = new ComponentInfo[]{ci};

        SensorProps props = new SensorProps();
        props.commonProps = common;
        props.sensorType = android.hardware.biometrics.face.FaceSensorType.RGB;
        props.halControlsPreview = false;
        props.previewDisplayId = -1;
        props.enrollPreviewWidth = 0;
        props.enrollPreviewHeight = 0;
        props.enrollTranslationX = 0;
        props.enrollTranslationY = 0;
        props.enrollPreviewScale = 1;
        props.supportsDetectInteraction = false;
        Log.i("getSensorProps -> sensorId=" + SENSOR_ID + " strength=WEAK");
        return new SensorProps[]{props};
    }

    @Override
    public android.hardware.biometrics.face.ISession createSession(int sensorId, int userId,
                                                                  ISessionCallback cb) {
        Log.i("createSession(sensorId=" + sensorId + ", userId=" + userId + ")");
        engine.prepare();
        return new Session(cb, userId, new Store(dataDir, userId), engine);
    }
}
