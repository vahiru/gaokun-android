package com.gaokun3.face;

import android.os.IBinder;

import java.lang.reflect.Method;

/** 访问SDK里没有的隐藏/系统API。 */
public final class Reflect {
    private static Method sAddService;
    private static Method sMarkVintf;
    private static Method sSystemMain;

    private Reflect() {}

    /** 把binder注册成名为name的服务（AIDL HAL用 "android.hardware.x.IFoo/default"）。 */
    static boolean addService(String name, IBinder binder) {
        try {
            if (sAddService == null) {
                Class<?> sm = Class.forName("android.os.ServiceManager");
                sAddService = sm.getMethod("addService", String.class, IBinder.class);
            }
            sAddService.invoke(null, name, binder);
            return true;
        } catch (Throwable t) {
            Throwable c = t;
            while (c.getCause() != null && c.getCause() != c) {
                c = c.getCause();
            }
            Log.w("addService(" + name + ") failed: " + c);
            return false;
        }
    }

    /** AIDL生成代码里的markVintfStability()，SDK编译时不存在，运行时反射调用。 */
    static IBinder getService(String name) {
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            Object b = sm.getMethod("getService", String.class).invoke(null, name);
            return b instanceof IBinder ? (IBinder) b : null;
        } catch (Throwable t) {
            Log.w("getService failed: " + t);
            return null;
        }
    }

    public static void markVintfStability(IBinder binder) {
        try {
            if (sMarkVintf == null) {
                sMarkVintf = Class.forName("android.os.Binder")
                        .getMethod("markVintfStability");
            }
            sMarkVintf.invoke(binder);
        } catch (Throwable t) {
            Log.w("markVintfStability unavailable: " + t);
        }
    }

    /** 拿到一个系统Context（app_process里没有ActivityThread）。 */
    static Object systemContext() {
        try {
            if (sSystemMain == null) {
                // app_process里没有Looper，systemMain会抛 "has not called Looper.prepare()"
                Class<?> looper = Class.forName("android.os.Looper");
                looper.getMethod("prepareMainLooper").invoke(null);
                Class<?> at = Class.forName("android.app.ActivityThread");
                sSystemMain = at.getMethod("systemMain");
            }
            Object at = sSystemMain.invoke(null);
            return at.getClass().getMethod("getSystemContext").invoke(at);
        } catch (Throwable t) {
            Throwable c = t;
            while (c.getCause() != null && c.getCause() != c) {
                c = c.getCause();
            }
            Log.w("systemMain failed: " + c);
            return null;
        }
    }
}
