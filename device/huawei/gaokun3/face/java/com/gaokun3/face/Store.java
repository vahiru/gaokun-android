package com.gaokun3.face;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.Properties;

/** 极简模板索引存储：只记enrollmentId / authenticatorId / createdAt。 */
final class Store {
    private final File file;
    private final Properties props = new Properties();

    Store(File dir, int userId) {
        this.file = new File(dir, "user" + userId + ".properties");
        try {
            if (file.exists()) {
                try (FileInputStream in = new FileInputStream(file)) {
                    props.load(in);
                }
            }
        } catch (Throwable t) {
            Log.w("read template index failed: " + t);
        }
    }

    synchronized int[] enrollmentIds() {
        String raw = props.getProperty("ids", "");
        if (raw.isEmpty()) {
            return new int[0];
        }
        String[] parts = raw.split(",");
        int[] out = new int[parts.length];
        int n = 0;
        for (String p : parts) {
            try {
                out[n++] = Integer.parseInt(p.trim());
            } catch (Throwable ignored) {
            }
        }
        if (n != out.length) {
            int[] trim = new int[n];
            System.arraycopy(out, 0, trim, 0, n);
            return trim;
        }
        return out;
    }

    synchronized int newEnrollmentId() {
        int id = Integer.parseInt(props.getProperty("next", "1"));
        props.setProperty("next", String.valueOf(id + 1));
        addId(id);
        return id;
    }

    synchronized void addId(int id) {
        int[] ids = enrollmentIds();
        StringBuilder sb = new StringBuilder();
        for (int i : ids) {
            if (i == id) {
                return;
            }
            if (sb.length() > 0) {
                sb.append(',');
            }
            sb.append(i);
        }
        if (sb.length() > 0) {
            sb.append(',');
        }
        sb.append(id);
        props.setProperty("ids", sb.toString());
        save();
    }

    synchronized void remove(int id) {
        int[] ids = enrollmentIds();
        StringBuilder sb = new StringBuilder();
        for (int i : ids) {
            if (i == id) {
                continue;
            }
            if (sb.length() > 0) {
                sb.append(',');
            }
            sb.append(i);
        }
        props.setProperty("ids", sb.toString());
        save();
    }

    synchronized long authenticatorId() {
        return Long.parseLong(props.getProperty("aid", "1"));
    }

    synchronized void invalidateAuthenticatorId() {
        props.setProperty("aid", String.valueOf(authenticatorId() + 1));
        save();
    }

    synchronized void saveEmbedding(int id, float[] vec) {
        try {
            File f = new File(dirOf(), "vec" + id + ".bin");
            try (java.io.DataOutputStream out =
                         new java.io.DataOutputStream(new FileOutputStream(f))) {
                out.writeInt(vec.length);
                for (float v : vec) {
                    out.writeFloat(v);
                }
            }
        } catch (Throwable t) {
            Log.w("save template failed: " + t);
        }
    }

    /** @return id -> 特征向量 */
    synchronized java.util.Map<Integer, float[]> loadEmbeddings() {
        java.util.Map<Integer, float[]> map = new java.util.TreeMap<>();
        for (int id : enrollmentIds()) {
            File f = new File(dirOf(), "vec" + id + ".bin");
            if (!f.exists()) {
                continue;
            }
            try (java.io.DataInputStream in =
                         new java.io.DataInputStream(new FileInputStream(f))) {
                int n = in.readInt();
                float[] v = new float[n];
                for (int i = 0; i < n; i++) {
                    v[i] = in.readFloat();
                }
                map.put(id, v);
            } catch (Throwable t) {
                Log.w("read template failed: " + t);
            }
        }
        return map;
    }

    private File dirOf() {
        return file.getParentFile();
    }

    private void save() {
        try {
            File parent = file.getParentFile();
            if (parent != null && !parent.exists()) {
                //noinspection ResultOfMethodCallIgnored
                parent.mkdirs();
            }
            // 先写临时文件再改名：掉电或崩溃时不会留下半份索引。
            File tmp = new File(file.getPath() + ".tmp");
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                props.store(out, "gaokun3 facehal");
                out.getFD().sync();
            }
            if (!tmp.renameTo(file)) {
                Log.w("rename template index failed");
            }
        } catch (Throwable t) {
            Log.w("write template index failed: " + t);
        }
    }
}

