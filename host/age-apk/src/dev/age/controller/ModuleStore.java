package dev.age.controller;

import android.content.Context;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * 已安装模块的本地副本。
 *
 * AGE 常驻体不落盘，模块只存在于内存里，设备重启或重新 fastboot boot 之后会全部消失。
 * 这里把用户装过的 .xox 留在应用私有目录，并在新的 AGE 启动代次里自动重装，
 * 让“装一次就一直有”成立。索引是一行一个 “显示名\tab 文件名”。
 */
final class ModuleStore {
    static final class Entry {
        final String displayName;
        final File file;

        Entry(String displayName, File file) {
            this.displayName = displayName;
            this.file = file;
        }
    }

    private static final String INDEX_NAME = "index.tsv";
    private final Context context;
    private final File directory;

    ModuleStore(Context context) {
        this.context = context;
        this.directory = new File(context.getFilesDir(), "modules");
    }

    List<Entry> list() {
        List<Entry> entries = new ArrayList<>();
        File index = new File(directory, INDEX_NAME);
        if (!index.isFile()) {
            return entries;
        }
        try (InputStream input = new FileInputStream(index)) {
            byte[] raw = new byte[(int) index.length()];
            int read = input.read(raw);
            if (read <= 0) {
                return entries;
            }
            String text = new String(raw, 0, read, StandardCharsets.UTF_8);
            for (String line : text.split("\n")) {
                int tab = line.indexOf('\t');
                if (tab <= 0) {
                    continue;
                }
                String name = line.substring(0, tab).trim();
                String fileName = line.substring(tab + 1).trim();
                File file = new File(directory, fileName);
                if (file.isFile()) {
                    entries.add(new Entry(name, file));
                }
            }
        } catch (IOException ignored) {
            // 索引损坏时按空处理，下次保存会重建。
        }
        return entries;
    }

    int count() {
        return list().size();
    }

    /** 把模块复制进存储目录，同名覆盖。 */
    Entry save(File source, String displayName) throws IOException {
        if (!directory.isDirectory() && !directory.mkdirs()) {
            throw new IOException("cannot create " + directory);
        }
        String safe = displayName.replaceAll("[^A-Za-z0-9._-]", "_");
        if (safe.isEmpty()) {
            safe = "module";
        }
        String fileName = safe + ".xox";
        File target = new File(directory, fileName);
        try (InputStream input = new FileInputStream(source);
             OutputStream output = new FileOutputStream(target)) {
            byte[] buffer = new byte[64 * 1024];
            int read;
            while ((read = input.read(buffer)) > 0) {
                output.write(buffer, 0, read);
            }
        }
        List<Entry> entries = list();
        StringBuilder index = new StringBuilder();
        boolean replaced = false;
        for (Entry entry : entries) {
            if (entry.file.getName().equals(fileName)) {
                index.append(displayName).append('\t').append(fileName).append('\n');
                replaced = true;
            } else {
                index.append(entry.displayName).append('\t')
                        .append(entry.file.getName()).append('\n');
            }
        }
        if (!replaced) {
            index.append(displayName).append('\t').append(fileName).append('\n');
        }
        try (OutputStream output = new FileOutputStream(new File(directory, INDEX_NAME))) {
            output.write(index.toString().getBytes(StandardCharsets.UTF_8));
        }
        return new Entry(displayName, target);
    }

    /** 按显示名或文件名移除条目和文件。 */
    void remove(String displayName, File file) {
        List<Entry> entries = list();
        StringBuilder index = new StringBuilder();
        for (Entry entry : entries) {
            if (entry.file.getName().equals(file.getName())) {
                //noinspection ResultOfMethodCallIgnored
                entry.file.delete();
                continue;
            }
            index.append(entry.displayName).append('\t')
                    .append(entry.file.getName()).append('\n');
        }
        try (OutputStream output = new FileOutputStream(new File(directory, INDEX_NAME))) {
            output.write(index.toString().getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
            // 下次保存会覆盖索引。
        }
    }

    File exportDir() {
        File dir = context.getExternalFilesDir(null);
        return dir != null ? dir : context.getFilesDir();
    }
}
