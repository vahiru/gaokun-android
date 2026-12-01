package com.gaokun3.face;

/** 人脸识别引擎接口：enroll/authenticate由具体实现驱动，结果经Listener回到ISession。 */
interface Engine {
    interface Listener {
        /** 录入进度，0~100；-1表示失败并附带错误码。 */
        void onEnrollProgress(int progress, int errorCode);

        void onEnrollDone(int enrollmentId, int errorCode);

        void onAuthAcquired(int acquiredInfo);

        void onAuthSuccess(int enrollmentId);

        void onAuthFailed();

        void onInteractionDetected();

        void onError(int error);
    }

    /** 预留：需要用户做动作时把提示发出去。 */
    void prepare();

    void enroll(int userId, Listener listener);

    void authenticate(int userId, Listener listener);

    void detectInteraction(Listener listener);

    void cancel();
}
