package dev.age.controller;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.TimeUnit;

/**
 * AGE 控制通道的客户端。
 *
 * 本进程从不 mmap /dev/ageipc，也不持有任何特权：所有寄存器读写都由原生
 * bridge（asset 里打包的可执行文件）以 root 身份完成，这里只负责把它部署到
 * /data/local/tmp、通过 su 调用它，并解析它输出的 k=v 结果。
 */
final class AgeBridge {
    static final String DEVICE_PATH = "/data/local/tmp/age_bridge";
    static final String RINGMAP_ASSET = "age_ring_map.ko";
    static final String RINGMAP_PATH = "/data/local/tmp/age/age_ring_map.ko";
    private static final int TIMEOUT_SECONDS = 20;

    /** 一次 su 执行的结果。 */
    static final class Result {
        final int code;
        final String output;

        Result(int code, String output) {
            this.code = code;
            this.output = output;
        }

        boolean ok() {
            return code == 0;
        }
    }

    /** 首页展示需要的运行信息，字段与 bridge status 输出一一对应。 */
    static final class Status {
        final Map<String, String> values = new LinkedHashMap<>();

        long number(String key) {
            String raw = values.get(key);
            if (raw == null || raw.isEmpty()) {
                return 0L;
            }
            try {
                return Long.decode(raw);
            } catch (NumberFormatException error) {
                return 0L;
            }
        }

        String text(String key, String fallback) {
            String raw = values.get(key);
            return raw == null || raw.isEmpty() ? fallback : raw;
        }

        boolean has(String key) {
            return values.containsKey(key);
        }
    }

    /** 已加载的 XOX 模块。 */
    static final class Module {
        final long id;
        final int state;
        final String name;

        Module(long id, int state, String name) {
            this.id = id;
            this.state = state;
            this.name = name;
        }

        String stateLabel() {
            switch (state) {
                case 1:
                    return "装载中";
                case 2:
                    return "运行中";
                case 3:
                    return "静止中";
                case 4:
                    return "已隔离";
                default:
                    return "空";
            }
        }

        boolean running() {
            return state == 2;
        }
    }

    private final Context context;

    AgeBridge(Context context) {
        this.context = context;
    }

    /** 当前是否拿到 root（KernelSU / Magisk 授权后才为真）。 */
    boolean hasRoot() {
        Result result = su("id");
        return result.output != null && result.output.contains("uid=0");
    }

    /** 读取 su 身份中的 uid 字段，未授权时返回空串。 */
    String readIdentity() {
        Result result = su("id");
        for (String part : result.output.trim().split("\\s+")) {
            if (part.startsWith("uid=")) {
                return part;
            }
        }
        return "";
    }

    /** 部署 bridge：把 asset 复制到缓存目录，由 root 搬到 /data/local/tmp，并确保内核模块已加载。 */
    void deploy() throws IOException {
        File cached = new File(context.getCacheDir(), "age_bridge");
        copyAsset("age_bridge", cached, true);
        String command = "cp '" + cached.getAbsolutePath() + "' " + DEVICE_PATH
                + " && chmod 755 " + DEVICE_PATH;
        Result result = su(command);
        if (!result.ok()) {
            throw new IOException(result.output.trim());
        }
        ensureRingMap();
    }

    boolean ringMapLoaded() {
        return su("grep -q '233 msm_smem' /proc/devices && echo yes").output.contains("yes");
    }

    /** 检查 233 msm_smem 设备是否已注册；若重启后未加载则自动释放并 insmod age_ring_map.ko。 */
    void ensureRingMap() throws IOException {
        if (ringMapLoaded()) {
            return;
        }
        if (hasAsset(RINGMAP_ASSET)) {
            File cachedKo = new File(context.getCacheDir(), RINGMAP_ASSET);
            copyAsset(RINGMAP_ASSET, cachedKo, false);
            Result stage = su("mkdir -p /data/local/tmp/age && cp '"
                    + cachedKo.getAbsolutePath() + "' " + RINGMAP_PATH
                    + " && chmod 644 " + RINGMAP_PATH);
            if (!stage.ok()) {
                throw new IOException("释放内核模块失败：" + stage.output.trim());
            }
        }
        Result check = su("test -f " + RINGMAP_PATH + " && echo yes");
        if (!check.output.contains("yes")) {
            throw new IOException("缺少内核模块 " + RINGMAP_PATH);
        }
        Result load = su("insmod " + RINGMAP_PATH);
        if (!load.ok() && !ringMapLoaded()) {
            throw new IOException("insmod 失败：" + load.output.trim());
        }
        if (!ringMapLoaded()) {
            throw new IOException("age_ring_map.ko 已加载但未发现 233 msm_smem");
        }
    }

    boolean deployed() {
        return su("test -x " + DEVICE_PATH + " && echo yes").output.contains("yes");
    }

    /** 模块通过 service_publish 对外提供的 API。 */
    static final class Service {
        final String uuid;
        final int version;
        final long provider;
        final int methods;
        final long flags;
        String name = "";
        String description = "";

        Service(String uuid, int version, long provider, int methods, long flags) {
            this.uuid = uuid;
            this.version = version;
            this.provider = provider;
            this.methods = methods;
            this.flags = flags;
        }
    }

    List<Service> services() throws IOException {
        Result result = su(DEVICE_PATH + " services");
        List<Service> services = new ArrayList<>();
        Service pending = null;
        for (String line : result.output.split("\n")) {
            String trimmed = line.trim();
            if (trimmed.startsWith("name=") && pending != null) {
                pending.name = trimmed.substring(5).trim();
                continue;
            }
            if (trimmed.startsWith("doc=") && pending != null) {
                pending.description = trimmed.substring(4).trim();
                continue;
            }
            if (!trimmed.startsWith("api=")) {
                continue;
            }
            String uuid = "";
            int version = 0;
            long provider = 0L;
            int methods = 0;
            long flags = 0L;
            String name = "";
            String description = "";
            for (String field : trimmed.split(" ")) {
                int split = field.indexOf('=');
                if (split <= 0) {
                    continue;
                }
                String key = field.substring(0, split);
                String value = field.substring(split + 1);
                try {
                    switch (key) {
                        case "api":
                            uuid = value;
                            break;
                        case "ver":
                            version = Integer.decode(value);
                            break;
                        case "provider":
                            provider = Long.decode(value);
                            break;
                        case "methods":
                            methods = Integer.decode(value);
                            break;
                        case "flags":
                            flags = Long.decode(value);
                            break;
                        default:
                            break;
                    }
                } catch (NumberFormatException ignored) {
                    // 保留已解析到的字段
                }
            }
            Service service = new Service(uuid, version, provider, methods, flags);
            services.add(service);
            pending = service;
        }
        return services;
    }

    Status status() throws IOException {
        Result result = su(DEVICE_PATH + " status");
        Status status = new Status();
        for (String line : result.output.split("\n")) {
            int split = line.indexOf('=');
            if (split <= 0) {
                continue;
            }
            status.values.put(line.substring(0, split).trim(),
                    line.substring(split + 1).trim());
        }
        if (!result.ok() || !status.has("runtime")) {
            throw new IOException(status.text("error", result.output.trim()));
        }
        return status;
    }

    List<Module> modules() throws IOException {
        Result result = su(DEVICE_PATH + " list");
        List<Module> modules = new ArrayList<>();
        for (String line : result.output.split("\n")) {
            String trimmed = line.trim();
            if (!trimmed.startsWith("id=") || !trimmed.contains("name=")) {
                continue;
            }
            long id = 0L;
            int state = 0;
            String name = trimmed.substring(trimmed.indexOf("name=") + 5);
            for (String field : trimmed.split(" ")) {
                int split = field.indexOf('=');
                if (split <= 0) {
                    continue;
                }
                String key = field.substring(0, split);
                String value = field.substring(split + 1);
                try {
                    if ("id".equals(key)) {
                        id = Long.decode(value);
                    } else if ("state".equals(key)) {
                        state = Integer.decode(value);
                    }
                } catch (NumberFormatException ignored) {
                    // 保留默认值，UI 上仍会显示模块名。
                }
            }
            modules.add(new Module(id, state, name));
        }
        if (!result.ok() && modules.isEmpty()) {
            throw new IOException(result.output.trim());
        }
        return modules;
    }

    /** 上传模块镜像并让 AGE 校验签名、装载、启动。 */
    String load(File image) throws IOException {
        File cached = new File(context.getCacheDir(), "age_upload.xox");
        copyFile(image, cached);
        String staged = "/data/local/tmp/age_upload.xox";
        Result copy = su("cp '" + cached.getAbsolutePath() + "' " + staged
                + " && chmod 644 " + staged);
        if (!copy.ok()) {
            throw new IOException(copy.output.trim());
        }
        return loadPath(staged);
    }

    /** 让 bridge 直接从设备路径装载模块（路径需 root 可读）。 */
    String loadPath(String devicePath) throws IOException {
        Result result = su(DEVICE_PATH + " load " + devicePath);
        String output = result.output.trim();
        if (!result.ok() || !output.startsWith("load status=0")) {
            throw new IOException(explain(output));
        }
        return output;
    }

    /** 由 root 把任意路径的文件暂存到 /data/local/tmp，绕开应用的存储权限。 */
    String stageForRoot(String sourcePath, String stagedPath) throws IOException {
        Result result = su("cp '" + sourcePath + "' " + stagedPath
                + " && chmod 644 " + stagedPath);
        if (!result.ok()) {
            throw new IOException(result.output.trim());
        }
        return stagedPath;
    }

    /** 把 bridge 输出里的 status=-N 换成 AGE 状态码名字，便于人读。 */
    static String explain(String output) {
        int marker = output.indexOf("status=");
        if (marker < 0) {
            return output;
        }
        int start = marker + 7;
        int end = start;
        if (end < output.length() && output.charAt(end) == '-') {
            end++;
        }
        while (end < output.length() && Character.isDigit(output.charAt(end))) {
            end++;
        }
        try {
            int code = Integer.parseInt(output.substring(start, end));
            return code == 0 ? output : "AGE 返回 " + statusName(code) + " (" + code + ")";
        } catch (NumberFormatException error) {
            return output;
        }
    }

    /** 与 include/age/types.h 的 age_status 枚举一致。 */
    static String statusName(int code) {
        switch (code) {
            case 0:
                return "OK";
            case -1:
                return "EINVAL";
            case -2:
                return "ENOMEM";
            case -3:
                return "ENOENT";
            case -4:
                return "EEXIST";
            case -5:
                return "EBUSY";
            case -6:
                return "EPERM";
            case -7:
                return "EVERSION";
            case -8:
                return "EQUARANTINED";
            case -9:
                return "ESTALE";
            case -10:
                return "ENOSPC";
            case -11:
                return "ESTATE";
            case -12:
                return "ETIMEOUT";
            case -13:
                return "EPANIC";
            case -14:
                return "ENOTSUP";
            case -15:
                return "ECORRUPT";
            default:
                return "E" + code;
        }
    }

    /** 从 bridge 的 load 输出里取出模块 id，提取不到时返回 0。 */
    static long moduleIdFrom(String output) {
        int marker = output.indexOf("id=");
        if (marker < 0) {
            return 0L;
        }
        int start = marker + 3;
        int end = start;
        while (end < output.length() && Character.isDigit(output.charAt(end))) {
            end++;
        }
        if (end == start) {
            return 0L;
        }
        try {
            return Long.parseLong(output.substring(start, end));
        } catch (NumberFormatException error) {
            return 0L;
        }
    }

    File cacheDir() {
        return context.getCacheDir();
    }

    /** 把任意本地文件（含 content 已落地的缓存文件）再复制一份。 */
    void copyFileToCache(File source, File target) throws IOException {
        copyFile(source, target);
    }

    String unload(long moduleId) throws IOException {
        Result result = su(DEVICE_PATH + " unload " + moduleId);
        String output = result.output.trim();
        if (!result.ok() || !output.contains("unload status=0")) {
            throw new IOException(output);
        }
        return output;
    }

    /** 从 content:// 选中的文件复制到缓存，供 load() 使用。 */
    void copyFromUri(android.net.Uri uri, File target) throws IOException {
        try (InputStream input = context.getContentResolver().openInputStream(uri)) {
            if (input == null) {
                throw new IOException("无法读取所选文件");
            }
            try (OutputStream output = new FileOutputStream(target)) {
                byte[] buffer = new byte[64 * 1024];
                int read;
                while ((read = input.read(buffer)) > 0) {
                    output.write(buffer, 0, read);
                }
            }
        }
    }

    Result su(String command) {
        Process process = null;
        try {
            process = new ProcessBuilder("su", "-c", command)
                    .redirectErrorStream(true)
                    .start();
            ByteArrayOutputStream buffer = new ByteArrayOutputStream();
            try (InputStream input = process.getInputStream()) {
                byte[] chunk = new byte[8192];
                int read;
                while ((read = input.read(chunk)) > 0) {
                    buffer.write(chunk, 0, read);
                }
            }
            if (!process.waitFor(TIMEOUT_SECONDS, TimeUnit.SECONDS)) {
                process.destroyForcibly();
                return new Result(-1, "su 超时（" + TIMEOUT_SECONDS + "s）");
            }
            return new Result(process.exitValue(),
                    buffer.toString(StandardCharsets.UTF_8.name()));
        } catch (IOException error) {
            return new Result(-1, "su 不可用：" + error.getMessage());
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
            return new Result(-1, "执行被中断");
        } finally {
            if (process != null) {
                process.destroy();
            }
        }
    }

    private boolean hasAsset(String name) {
        try (InputStream ignored = context.getAssets().open(name)) {
            return true;
        } catch (IOException error) {
            return false;
        }
    }

    private void copyAsset(String name, File target, boolean executable) throws IOException {
        try (InputStream input = context.getAssets().open(name);
             OutputStream output = new FileOutputStream(target)) {
            byte[] buffer = new byte[64 * 1024];
            int read;
            while ((read = input.read(buffer)) > 0) {
                output.write(buffer, 0, read);
            }
        }
        if (executable && !target.setExecutable(true)) {
            throw new IOException("无法设置 bridge 可执行权限");
        }
    }

    private void copyFile(File source, File target) throws IOException {
        try (InputStream input = new java.io.FileInputStream(source);
             OutputStream output = new FileOutputStream(target)) {
            byte[] buffer = new byte[64 * 1024];
            int read;
            while ((read = input.read(buffer)) > 0) {
                output.write(buffer, 0, read);
            }
        }
    }
}
