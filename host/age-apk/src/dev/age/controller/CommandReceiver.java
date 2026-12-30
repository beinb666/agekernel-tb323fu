package dev.age.controller;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.List;

/**
 * adb / 脚本侧的入口，用来在不点屏幕的情况下驱动控制器。
 *
 * 接收器在清单里声明了 android.permission.DUMP，这个权限只有 shell(uid 2000)、
 * root 和系统持有，普通应用无法发送，因此不需要额外加 token 就能挡住第三方 App。
 * 命令通过有序广播的原生结果回传 JSON：
 *
 *   adb shell am broadcast -a dev.age.controller.STATUS \
 *       -n dev.age.controller/.CommandReceiver
 *   adb shell am broadcast -a dev.age.controller.INSTALL \
 *       -n dev.age.controller/.CommandReceiver --es path /data/local/tmp/minimal.xox
 *   adb shell am broadcast -a dev.age.controller.UNLOAD \
 *       -n dev.age.controller/.CommandReceiver --ei id 3
 *
 * 这些动作全部由 root 侧 bridge 执行，接收器本身不接触 /dev/ageipc。
 */
public final class CommandReceiver extends BroadcastReceiver {
    public static final String ACTION_STATUS = "dev.age.controller.STATUS";
    public static final String ACTION_LIST = "dev.age.controller.LIST";
    public static final String ACTION_INSTALL = "dev.age.controller.INSTALL";
    public static final String ACTION_UNLOAD = "dev.age.controller.UNLOAD";
    public static final String ACTION_DEPLOY = "dev.age.controller.DEPLOY";
    public static final String ACTION_PING = "dev.age.controller.PING";
    public static final String ACTION_RESTORE = "dev.age.controller.RESTORE";
    public static final String ACTION_EXPORT = "dev.age.controller.EXPORT";

    @Override
    public void onReceive(Context context, Intent intent) {
        final PendingResult pending = goAsync();
        final Context appContext = context.getApplicationContext();
        final String action = intent == null ? null : intent.getAction();
        final String path = intent == null ? null : intent.getStringExtra("path");
        final long moduleId = readModuleId(intent);

        // su + bridge 是阻塞调用，不能占着广播接收器的主线程。
        new Thread(() -> {
            String payload;
            try {
                payload = execute(appContext, action, path, moduleId);
            } catch (Throwable error) {
                payload = failure(error.getClass().getSimpleName() + ": "
                        + error.getMessage());
            }
            pending.setResultData(payload);
            pending.finish();
        }, "age-command").start();
    }

    private String execute(Context context, String action, String path, long moduleId) {
        AgeBridge bridge = new AgeBridge(context);
        if (action == null) {
            return failure("缺少 action");
        }
        switch (action) {
            case ACTION_STATUS:
                return status(bridge);
            case ACTION_LIST:
                return list(bridge);
            case ACTION_INSTALL:
                return install(bridge, path);
            case ACTION_UNLOAD:
                return unload(bridge, moduleId);
            case ACTION_DEPLOY:
                return deploy(bridge);
            case ACTION_PING:
                return ping(bridge);
            case ACTION_RESTORE:
                return restore(context, bridge);
            case ACTION_EXPORT:
                return export(context);
            default:
                return failure("未知 action: " + action);
        }
    }

    private String status(AgeBridge bridge) {
        try {
            AgeBridge.Status status = bridge.status();
            JSONObject json = new JSONObject();
            json.put("ok", true);
            json.put("runtime", status.number("runtime"));
            json.put("abi", status.number("abi"));
            json.put("generation", status.number("generation"));
            json.put("mpidr", status.text("mpidr", ""));
            json.put("modules", status.number("modules"));
            json.put("arena", status.number("arena_available"));
            json.put("arena_size", status.number("arena_size"));
            json.put("xox_pool", status.number("xox_pool_available"));
            json.put("xox_pool_size", status.number("xox_pool_size"));
            json.put("heap", status.number("heap_available"));
            json.put("heap_size", status.number("heap_size"));
            json.put("module_timeouts", status.number("module_timeouts"));
            json.put("module_exceptions", status.number("module_exceptions"));
            json.put("root", !bridge.readIdentity().isEmpty());
            json.put("module_list", modules(bridge));
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    private String list(AgeBridge bridge) {
        try {
            JSONObject json = new JSONObject();
            json.put("ok", true);
            json.put("module_list", modules(bridge));
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    private String install(AgeBridge bridge, String path) {
        if (path == null || path.isEmpty()) {
            return failure("缺少 path");
        }
        try {
            // 统一由 root 暂存：/sdcard 对应用本身受 scoped storage 限制，
            // 而 su 能直接读，且 /data/local/tmp 也走同一条路径。
            String staged = bridge.stageForRoot(path, "/data/local/tmp/age_upload.xox");
            String result = bridge.loadPath(staged);
            JSONObject json = new JSONObject();
            json.put("ok", true);
            json.put("id", AgeBridge.moduleIdFrom(result));
            json.put("result", result);
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    private String unload(AgeBridge bridge, long moduleId) {
        if (moduleId <= 0L) {
            return failure("缺少 id");
        }
        try {
            JSONObject json = new JSONObject();
            json.put("ok", true);
            json.put("result", bridge.unload(moduleId));
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    private String deploy(AgeBridge bridge) {
        try {
            bridge.deploy();
            JSONObject json = new JSONObject();
            json.put("ok", true);
            json.put("bridge", AgeBridge.DEVICE_PATH);
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    private String ping(AgeBridge bridge) {
        AgeBridge.Result result = bridge.su(AgeBridge.DEVICE_PATH + " ping");
        JSONObject json = new JSONObject();
        try {
            json.put("ok", result.ok());
            json.put("result", result.output.trim());
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    /** 把本地保存的模块全部重装回 AGE。 */
    private String restore(Context context, AgeBridge bridge) {
        ModuleStore store = new ModuleStore(context);
        List<ModuleStore.Entry> entries = store.list();
        int loaded = 0;
        int failed = 0;
        for (ModuleStore.Entry entry : entries) {
            try {
                bridge.load(entry.file);
                loaded++;
            } catch (IOException error) {
                failed++;
            }
        }
        JSONObject json = new JSONObject();
        try {
            json.put("ok", failed == 0);
            json.put("loaded", loaded);
            json.put("failed", failed);
            json.put("stored", entries.size());
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    /** 导出一份当前 API 清单到外部文件目录。 */
    private String export(Context context) {
        ModuleStore store = new ModuleStore(context);
        AgeBridge bridge = new AgeBridge(context);
        StringBuilder doc = new StringBuilder("# AGE API\n\n");
        try {
            AgeBridge.Status status = bridge.status();
            doc.append("- ABI: 0x").append(Long.toHexString(status.number("abi")))
                    .append('\n');
            doc.append("- boot generation: g")
                    .append(status.number("generation")).append('\n');
        } catch (IOException error) {
            doc.append("- AGE not connected\n");
        }
        doc.append('\n');
        try {
            List<AgeBridge.Service> services = bridge.services();
            doc.append("## module provided API (").append(services.size())
                    .append(")\n\n");
            for (AgeBridge.Service service : services) {
                doc.append("### ").append(service.name.isEmpty()
                                ? service.uuid : service.name)
                        .append("\n\n- uuid: `").append(service.uuid).append("`\n");
                doc.append("- provider: #").append(service.provider).append('\n');
                doc.append("- methods: ").append(service.methods).append('\n');
                if (!service.description.isEmpty()) {
                    doc.append("- description: ").append(service.description)
                            .append('\n');
                }
                doc.append('\n');
            }
        } catch (IOException error) {
            doc.append("service list failed: ").append(describe(error)).append('\n');
        }
        File target = new File(store.exportDir(), "age-api.md");
        try (OutputStream output = new FileOutputStream(target)) {
            output.write(doc.toString().getBytes(StandardCharsets.UTF_8));
            JSONObject json = new JSONObject();
            json.put("ok", true);
            json.put("path", target.getAbsolutePath());
            return json.toString();
        } catch (Exception error) {
            return failure(describe(error));
        }
    }

    private JSONArray modules(AgeBridge bridge) throws Exception {
        List<AgeBridge.Module> modules = bridge.modules();
        JSONArray array = new JSONArray();
        for (AgeBridge.Module module : modules) {
            JSONObject entry = new JSONObject();
            entry.put("id", module.id);
            entry.put("name", module.name);
            entry.put("state", module.state);
            entry.put("running", module.running());
            array.put(entry);
        }
        return array;
    }

    private static String describe(Throwable error) {
        String message = error.getMessage();
        return message == null || message.isEmpty()
                ? error.getClass().getSimpleName()
                : message;
    }

    /** am broadcast 的 --ei 是 int，--el 才是 long；两种都接受，字符串也能解析。 */
    private static long readModuleId(Intent intent) {
        if (intent == null || intent.getExtras() == null) {
            return 0L;
        }
        Object raw = intent.getExtras().get("id");
        if (raw instanceof Number) {
            return ((Number) raw).longValue();
        }
        if (raw instanceof String) {
            try {
                return Long.parseLong((String) raw);
            } catch (NumberFormatException ignored) {
                return 0L;
            }
        }
        return 0L;
    }

    private static String failure(String message) {
        JSONObject json = new JSONObject();
        try {
            json.put("ok", false);
            json.put("error", message);
        } catch (Exception ignored) {
            return "{\"ok\":false}";
        }
        return json.toString();
    }
}
