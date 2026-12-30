package dev.age.controller;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * AGE 控制器。
 *
 * 三页：运行信息、模块、接口。界面文案全部走 res/values(-zh)，跟随系统语言。
 * 模块会存一份在自己的私有目录，AGE 重启（新的 boot generation）后自动重装。
 */
public final class MainActivity extends Activity {
    private static final int REQUEST_PICK_MODULE = 0x41;
    private static final String PREFS = "age";
    private static final String PREF_RESTORED_GENERATION = "restored_generation";

    /** 原生 IPC 操作码，与 age_ipc_opcode 一致。 */
    private static final String[] NATIVE_OPCODES = {
            "PING", "GET_INFO", "XOX_LOAD", "XOX_UNLOAD", "XOX_LIST",
            "MARK_STABLE", "SERVICE_CALL", "ASYNC_SERVICE_REGISTER",
            "ASYNC_SERVICE_UNREGISTER", "LOG_READ", "XOX_UPDATE",
    };
    /** 界面实测可用（控制器真的调用过）的前 5 个。 */
    private static final int NATIVE_VERIFIED = 5;

    /** struct age_xox_runtime 的 35 个成员，顺序与头文件一致。 */
    private static final String[][] XOX_GROUPS = {
            {"service", "service_publish", "service_acquire", "service_unpublish",
                    "service_call", "query_interface"},
            {"async", "async_submit", "async_submit_priority", "async_take",
                    "event_subscribe", "event_poll"},
            {"memory", "heartbeat", "memory_alloc", "memory_free", "memory_watch", "panic"},
            {"diagnostics", "agent_resolve", "phys_read", "phys_write", "translate",
                    "kernel_profile_install", "process_root", "vaddr_to_paddr",
                    "module_find", "module_iterate"},
            {"process", "process_self", "process_info", "snapshot_begin", "snapshot_end",
                    "task_open", "task_read", "task_write", "memory_regions"},
            {"thread", "thread_create", "thread_info", "thread_yield", "thread_sleep",
                    "thread_park", "thread_unpark", "thread_exit"},
            {"patch", "patch_begin", "patch_stage", "patch_commit", "patch_remove",
                    "handle_close"},
    };
    private static final int XOX_API_TOTAL = 35;
    /** 需要 kernel profile 才能工作的项（未安装时返回 EINVAL/ENOTSUP）。 */
    private static final String[] XOX_NEEDS_PROFILE = {
            "kernel_profile_install", "process_root", "task_open", "memory_regions",
    };

    private static final int STATE_OK = 0;
    private static final int STATE_OFF = 1;
    private static final int STATE_ERROR = 2;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final Handler ui = new Handler(Looper.getMainLooper());

    private Ui kit;
    private AgeBridge bridge;
    private ModuleStore store;
    private SharedPreferences prefs;

    private FrameLayout pageHost;
    private LinearLayout navBar;
    private final LinearLayout[] navPills = new LinearLayout[3];
    private final TextView[] navLabels = new TextView[3];
    private final View[] navIcons = new View[3];
    private View fab;

    private ScrollView homeScroll;
    private ScrollView modulesScroll;
    private ScrollView apiScroll;
    private LinearLayout homeContent;
    private LinearLayout modulesContent;
    private LinearLayout apiContent;

    private int currentTab = -1;
    private AgeBridge.Status lastStatus;
    private List<AgeBridge.Module> lastModules = new ArrayList<>();
    private List<AgeBridge.Service> lastServices = new ArrayList<>();
    private String lastError;
    private String rootUid = "";
    private boolean bridgeDeployed;
    private String lastAction = "";
    private boolean restoring;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        kit = new Ui(this);
        bridge = new AgeBridge(this);
        store = new ModuleStore(this);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        getWindow().setStatusBarColor(Ui.BG);
        getWindow().setNavigationBarColor(Ui.BG);

        setContentView(buildShell());
        buildPages();
        selectTab(0);
        refresh();
    }

    // ---------------------------------------------------------------- 外壳

    private View buildShell() {
        LinearLayout root = kit.vertical();
        root.setBackgroundColor(Ui.BG);
        root.addView(buildAppBar());

        pageHost = new FrameLayout(this);
        root.addView(pageHost, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        root.addView(buildNavBar());
        return root;
    }

    private View buildAppBar() {
        LinearLayout bar = kit.horizontal();
        bar.setPadding(kit.dp(20), kit.dp(18), kit.dp(20), kit.dp(10));
        bar.addView(kit.title(getString(R.string.app_title), 24f),
                new LinearLayout.LayoutParams(0,
                        LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        return bar;
    }

    private View buildNavBar() {
        navBar = kit.horizontal();
        navBar.setBackgroundColor(0xFF1A181D);
        navBar.setPadding(kit.dp(6), kit.dp(8), kit.dp(6), kit.dp(10));

        int[] icons = {Ui.ICON_HOME, Ui.ICON_MODULES, Ui.ICON_API};
        String[] labels = {getString(R.string.nav_home), getString(R.string.nav_modules),
                getString(R.string.nav_apis)};
        for (int index = 0; index < labels.length; index++) {
            final int target = index;

            LinearLayout item = kit.vertical();
            item.setGravity(Gravity.CENTER);
            item.setClickable(true);
            item.setOnClickListener(v -> selectTab(target));
            kit.pressable(item);

            LinearLayout pill = kit.horizontal();
            pill.setGravity(Gravity.CENTER);
            pill.setPadding(kit.dp(14), kit.dp(3), kit.dp(14), kit.dp(3));
            View icon = kit.icon(icons[index], Ui.MUTED, 22);
            pill.addView(icon);
            item.addView(pill);

            TextView label = kit.text(labels[index], 11.5f, Ui.MUTED);
            LinearLayout.LayoutParams labelParams = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT);
            labelParams.topMargin = kit.dp(4);
            label.setLayoutParams(labelParams);
            item.addView(label);

            navPills[index] = pill;
            navLabels[index] = label;
            navIcons[index] = icon;
            navBar.addView(item, new LinearLayout.LayoutParams(0,
                    LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        }
        return navBar;
    }

    private void selectTab(int tab) {
        currentTab = tab;
        for (int index = 0; index < navLabels.length; index++) {
            boolean selected = index == tab;
            android.graphics.drawable.GradientDrawable pillShape =
                    new android.graphics.drawable.GradientDrawable();
            pillShape.setCornerRadius(kit.dp(16));
            pillShape.setColor(selected ? 0xFF4A4458 : 0x00000000);
            navPills[index].setBackground(pillShape);
            navLabels[index].setTextColor(selected ? Ui.TEXT : Ui.MUTED);
            navIcons[index].invalidate();
        }

        pageHost.removeAllViews();
        ScrollView page = tab == 0 ? homeScroll : tab == 1 ? modulesScroll : apiScroll;
        pageHost.addView(page, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        if (tab == 1) {
            FrameLayout.LayoutParams fabParams = new FrameLayout.LayoutParams(
                    kit.dp(56), kit.dp(56), Gravity.END | Gravity.BOTTOM);
            fabParams.rightMargin = kit.dp(20);
            fabParams.bottomMargin = kit.dp(20);
            View fabView = buildFab();
            pageHost.addView(fabView, fabParams);
            fabView.setAlpha(0f);
            fabView.setScaleX(0.8f);
            fabView.setScaleY(0.8f);
            fabView.animate().alpha(1f).scaleX(1f).scaleY(1f)
                    .setStartDelay(60L).setDuration(240)
                    .setInterpolator(new android.view.animation.DecelerateInterpolator(1.6f))
                    .start();
        }
        kit.animatePageIn(page);
        renderCurrentPage();
    }

    private View buildFab() {
        if (fab == null) {
            fab = kit.fab(this::pickModule);
            fab.setContentDescription(getString(R.string.fab_install));
        }
        return fab;
    }

    private void buildPages() {
        homeScroll = buildScrollPage();
        homeContent = (LinearLayout) homeScroll.getChildAt(0);
        modulesScroll = buildScrollPage();
        modulesContent = (LinearLayout) modulesScroll.getChildAt(0);
        apiScroll = buildScrollPage();
        apiContent = (LinearLayout) apiScroll.getChildAt(0);
    }

    private ScrollView buildScrollPage() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout content = kit.vertical();
        content.setPadding(kit.dp(16), kit.dp(4), kit.dp(16), kit.dp(96));
        scroll.addView(content, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT));
        return scroll;
    }

    private void renderCurrentPage() {
        if (currentTab == 0) {
            renderHome();
        } else if (currentTab == 1) {
            renderModules();
        } else {
            renderApis();
        }
    }

    // ---------------------------------------------------------------- 首页

    private void renderHome() {
        LinearLayout content = homeContent;
        content.removeAllViews();

        boolean ready = lastStatus != null && lastStatus.number("runtime") == 2;
        LinearLayout statusCard = kit.card();
        LinearLayout body = kit.cardBody(statusCard, null);

        LinearLayout headline = kit.horizontal();
        headline.addView(kit.dot(ready ? Ui.OK : Ui.ERR, 10));
        LinearLayout.LayoutParams gap = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        gap.leftMargin = kit.dp(10);
        TextView headlineText = kit.title(getString(ready
                ? R.string.state_running : R.string.state_disconnected), 18f);
        headlineText.setLayoutParams(gap);
        headline.addView(headlineText);
        body.addView(headline);

        if (lastStatus != null) {
            kit.row(body, getString(R.string.label_abi),
                    abiLabel((int) lastStatus.number("abi")), Ui.TEXT);
            kit.row(body, getString(R.string.label_generation),
                    "g" + lastStatus.number("generation"), Ui.TEXT);
            kit.row(body, getString(R.string.label_cpu),
                    "0x" + Long.toHexString(lastStatus.number("mpidr")), Ui.TEXT);
            kit.row(body, getString(R.string.label_modules),
                    String.valueOf(lastStatus.number("modules")), Ui.TEXT);
        } else {
            kit.row(body, getString(R.string.state_error),
                    lastError == null ? getString(R.string.not_connected) : lastError,
                    Ui.ERR);
        }
        content.addView(statusCard);
        kit.animateItemIn(statusCard, 0);

        LinearLayout memoryCard = kit.card();
        LinearLayout memoryBody = kit.cardBody(memoryCard, getString(R.string.card_memory));
        if (lastStatus != null) {
            addUsage(memoryBody, getString(R.string.label_arena),
                    lastStatus.number("arena_available"), lastStatus.number("arena_size"));
            addUsage(memoryBody, getString(R.string.label_xox_pool),
                    lastStatus.number("xox_pool_available"), lastStatus.number("xox_pool_size"));
            addUsage(memoryBody, getString(R.string.label_module_heap),
                    lastStatus.number("heap_available"), lastStatus.number("heap_size"));
        } else {
            memoryBody.addView(kit.text("—", 13.5f, Ui.MUTED));
        }
        content.addView(memoryCard);
        kit.animateItemIn(memoryCard, 1);

        LinearLayout channelCard = kit.card();
        LinearLayout channelBody = kit.cardBody(channelCard,
                getString(R.string.card_channel));
        kit.statusRow(channelBody, getString(R.string.label_root),
                kit.chip(getString(rootUid.isEmpty()
                                ? R.string.value_denied : R.string.value_granted),
                        rootUid.isEmpty() ? Ui.ERR : Ui.OK,
                        rootUid.isEmpty() ? Ui.ERR_BG : Ui.OK_BG));
        kit.statusRow(channelBody, getString(R.string.label_bridge),
                kit.chip(getString(bridgeDeployed
                                ? R.string.value_deployed : R.string.value_missing),
                        bridgeDeployed ? Ui.OK : Ui.TEXT,
                        bridgeDeployed ? Ui.OK_BG : Ui.WARN_BG));
        if (!lastAction.isEmpty()) {
            kit.row(channelBody, "", lastAction, Ui.MUTED);
        }
        LinearLayout actions = kit.horizontal();
        LinearLayout.LayoutParams actionParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        actionParams.topMargin = kit.dp(10);
        actions.setLayoutParams(actionParams);
        actions.addView(kit.tonalButton(getString(R.string.action_deploy),
                this::deployBridge));
        LinearLayout.LayoutParams gapParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        gapParams.leftMargin = kit.dp(8);
        TextView refresh = kit.textButton(getString(R.string.action_refresh),
                this::refresh);
        refresh.setLayoutParams(gapParams);
        actions.addView(refresh);
        channelBody.addView(actions);
        content.addView(channelCard);
        kit.animateItemIn(channelCard, 2);
    }

    private void addUsage(LinearLayout parent, String label, long available, long total) {
        long used = Math.max(0, total - available);
        kit.row(parent, label, mib(used) + " / " + mib(total), Ui.TEXT);
        parent.addView(kit.bar(used, total));
    }

    // ---------------------------------------------------------------- 模块

    private void renderModules() {
        LinearLayout content = modulesContent;
        content.removeAllViews();

        int stored = store.count();
        LinearLayout toolbar = kit.card();
        LinearLayout body = kit.cardBody(toolbar, null);
        body.addView(kit.title(getString(R.string.stored_modules, stored), 14.5f));
        if (stored > 0) {
            body.addView(kit.text(getString(R.string.restore_hint), 12f, Ui.MUTED));
            LinearLayout actions = kit.horizontal();
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT);
            params.topMargin = kit.dp(8);
            actions.setLayoutParams(params);
            actions.addView(kit.textButton(getString(R.string.action_restore),
                    this::restoreAll));
            body.addView(actions);
        }
        content.addView(toolbar);
        kit.animateItemIn(toolbar, 0);

        if (lastError != null) {
            LinearLayout error = kit.card();
            LinearLayout errorBody = kit.cardBody(error, getString(R.string.state_error));
            errorBody.addView(kit.text(lastError, 13.5f, Ui.ERR));
            content.addView(error);
            return;
        }

        if (lastModules.isEmpty()) {
            LinearLayout empty = kit.card();
            LinearLayout emptyBody = kit.cardBody(empty, null);
            emptyBody.addView(kit.text(getString(R.string.modules_empty), 14f, Ui.MUTED));
            content.addView(empty);
            return;
        }

        int order = 1;
        for (AgeBridge.Module module : lastModules) {
            LinearLayout card = kit.card();
            LinearLayout body2 = kit.cardBody(card, null);

            LinearLayout head = kit.horizontal();
            head.addView(kit.title(module.name, 15.5f), new LinearLayout.LayoutParams(0,
                    LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
            head.addView(kit.chip(module.stateLabel(), module.running() ? Ui.OK : Ui.WARN,
                    module.running() ? Ui.OK_BG : Ui.WARN_BG));
            body2.addView(head);

            LinearLayout footer = kit.horizontal();
            LinearLayout.LayoutParams footerParams = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT);
            footerParams.topMargin = kit.dp(8);
            footer.setLayoutParams(footerParams);
            footer.addView(kit.mono("#" + module.id, 12.5f, Ui.MUTED),
                    new LinearLayout.LayoutParams(0,
                            LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
            footer.addView(kit.textButton(getString(R.string.action_uninstall),
                    () -> unloadModule(module)));
            body2.addView(footer);
            content.addView(card);
            kit.animateItemIn(card, order++);
        }
    }

    // ---------------------------------------------------------------- 接口

    private void renderApis() {
        LinearLayout content = apiContent;
        content.removeAllViews();

        int[] nativeStates = nativeStates();
        int[] xoxStates = xoxStates();

        content.addView(apiSummary(getString(R.string.api_native), nativeStates, 1));
        content.addView(apiSummary(getString(R.string.api_xox), xoxStates, 2));
        content.addView(moduleApis(0));

        LinearLayout exportCard = kit.card();
        LinearLayout exportBody = kit.cardBody(exportCard, null);
        exportBody.addView(kit.tonalButton(getString(R.string.action_export),
                this::exportApiDoc));
        content.addView(exportCard);
        kit.animateItemIn(exportCard, 4);

        LinearLayout listCard = kit.card();
        LinearLayout listBody = kit.cardBody(listCard, getString(R.string.api_native));
        for (int index = 0; index < NATIVE_OPCODES.length; index++) {
            kit.statusRow(listBody, NATIVE_OPCODES[index], stateChip(nativeStates[index]));
        }
        content.addView(listCard);
        kit.animateItemIn(listCard, 5);
    }

    private int[] nativeStates() {
        int[] states = new int[NATIVE_OPCODES.length];
        boolean connected = lastStatus != null;
        for (int index = 0; index < states.length; index++) {
            if (!connected) {
                states[index] = STATE_ERROR;
            } else {
                states[index] = index < NATIVE_VERIFIED ? STATE_OK : STATE_OFF;
            }
        }
        return states;
    }

    private int[] xoxStates() {
        int[] states = new int[XOX_API_TOTAL];
        for (int index = 0; index < states.length; index++) {
            states[index] = lastStatus != null ? STATE_OK : STATE_ERROR;
        }
        if (lastStatus == null) {
            return states;
        }
        // 需要 kernel profile 的项在未安装时不可用，按遍历顺序标记。
        int cursor = 0;
        for (String[] group : XOX_GROUPS) {
            for (int member = 1; member < group.length; member++) {
                String name = group[member];
                for (String needs : XOX_NEEDS_PROFILE) {
                    if (needs.equals(name) && cursor < states.length) {
                        states[cursor] = STATE_OFF;
                    }
                }
                cursor++;
            }
        }
        return states;
    }

    private View apiSummary(String label, int[] states, int order) {
        int ok = 0;
        int off = 0;
        int error = 0;
        for (int state : states) {
            if (state == STATE_OK) {
                ok++;
            } else if (state == STATE_OFF) {
                off++;
            } else {
                error++;
            }
        }
        LinearLayout card = kit.card();
        LinearLayout body = kit.cardBody(card, null);
        body.addView(kit.title(getString(R.string.api_count, label, states.length), 15.5f));

        LinearLayout chips = kit.horizontal();
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        params.topMargin = kit.dp(10);
        chips.setLayoutParams(params);
        chips.addView(stateChip(STATE_OK, getString(R.string.state_effective) + " " + ok));
        LinearLayout.LayoutParams gap = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        gap.leftMargin = kit.dp(8);
        TextView offChip = stateChip(STATE_OFF,
                getString(R.string.state_inactive) + " " + off);
        offChip.setLayoutParams(gap);
        chips.addView(offChip);
        LinearLayout.LayoutParams gap2 = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        gap2.leftMargin = kit.dp(8);
        TextView errChip = stateChip(STATE_ERROR,
                getString(R.string.state_error) + " " + error);
        errChip.setLayoutParams(gap2);
        chips.addView(errChip);
        body.addView(chips);
        kit.animateItemIn(card, order);
        return card;
    }

    private View moduleApis(int order) {
        LinearLayout card = kit.card();
        LinearLayout body = kit.cardBody(card, null);
        body.addView(kit.title(getString(R.string.api_count,
                getString(R.string.api_provided), lastServices.size()), 15.5f));
        if (lastServices.isEmpty()) {
            body.addView(kit.text(getString(R.string.api_none), 13f, Ui.MUTED));
            kit.animateItemIn(card, order);
            return card;
        }
        for (AgeBridge.Service service : lastServices) {
            LinearLayout line = kit.vertical();
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT);
            params.topMargin = kit.dp(10);
            line.setLayoutParams(params);

            LinearLayout header = kit.horizontal();
            header.addView(kit.title(TextUtils.isEmpty(service.name)
                    ? shortUuid(service.uuid) : service.name, 14f),
                    new LinearLayout.LayoutParams(0,
                            LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
            header.addView(kit.chip(providerName(service.provider),
                    providerRunning(service.provider) ? Ui.OK : Ui.WARN,
                    providerRunning(service.provider) ? Ui.OK_BG : Ui.WARN_BG));
            line.addView(header);

            if (!TextUtils.isEmpty(service.description)) {
                line.addView(kit.text(service.description, 12.5f, Ui.MUTED));
            }
            line.addView(kit.mono(shortUuid(service.uuid) + " · v"
                            + ((service.version >> 16) & 0xFFFF) + " · "
                            + service.methods + " methods", 11.5f, Ui.MUTED));
            body.addView(line);
        }
        kit.animateItemIn(card, order);
        return card;
    }

    private TextView stateChip(int state) {
        return stateChip(state, stateLabel(state));
    }

    private TextView stateChip(int state, String label) {
        switch (state) {
            case STATE_OK:
                return kit.chip(label, Ui.OK, Ui.OK_BG);
            case STATE_OFF:
                return kit.chip(label, Ui.WARN, Ui.WARN_BG);
            default:
                return kit.chip(label, Ui.ERR, Ui.ERR_BG);
        }
    }

    private String stateLabel(int state) {
        switch (state) {
            case STATE_OK:
                return getString(R.string.state_effective);
            case STATE_OFF:
                return getString(R.string.state_inactive);
            default:
                return getString(R.string.state_error);
        }
    }

    private String shortUuid(String uuid) {
        return uuid == null ? "" : (uuid.length() > 8 ? uuid.substring(0, 8) : uuid);
    }

    private String providerName(long moduleId) {
        for (AgeBridge.Module module : lastModules) {
            if (module.id == moduleId) {
                return module.name;
            }
        }
        return "#" + moduleId;
    }

    private boolean providerRunning(long moduleId) {
        for (AgeBridge.Module module : lastModules) {
            if (module.id == moduleId) {
                return module.running();
            }
        }
        return false;
    }

    // ---------------------------------------------------------------- 导出

    private void exportApiDoc() {
        String markdown = buildApiDoc();
        File dir = store.exportDir();
        File target = new File(dir, "age-api.md");
        try (OutputStream output = new FileOutputStream(target)) {
            output.write(markdown.getBytes(StandardCharsets.UTF_8));
        } catch (IOException error) {
            Toast.makeText(this, error.getMessage(), Toast.LENGTH_LONG).show();
            return;
        }
        Toast.makeText(this, getString(R.string.export_done, target.getAbsolutePath()),
                Toast.LENGTH_LONG).show();
    }

    private String buildApiDoc() {
        StringBuilder doc = new StringBuilder();
        doc.append("# AGE API\n\n");
        if (lastStatus != null) {
            doc.append("- ABI: ").append(abiLabel((int) lastStatus.number("abi")))
                    .append('\n');
            doc.append("- boot generation: g")
                    .append(lastStatus.number("generation")).append('\n');
            doc.append("- resident CPU: 0x")
                    .append(Long.toHexString(lastStatus.number("mpidr"))).append('\n');
            doc.append("- loaded modules: ")
                    .append(lastStatus.number("modules")).append('\n');
        } else {
            doc.append("- AGE not connected\n");
        }
        doc.append('\n');

        int[] nativeStates = nativeStates();
        doc.append("## ").append(getString(R.string.api_native))
                .append(" (").append(NATIVE_OPCODES.length).append(")\n\n");
        doc.append("| opcode | state |\n|---|---|\n");
        for (int index = 0; index < NATIVE_OPCODES.length; index++) {
            doc.append("| ").append(NATIVE_OPCODES[index]).append(" | ")
                    .append(stateLabel(nativeStates[index])).append(" |\n");
        }
        doc.append('\n');

        int[] xoxStates = xoxStates();
        doc.append("## ").append(getString(R.string.api_xox))
                .append(" (").append(XOX_API_TOTAL).append(")\n\n");
        int cursor = 0;
        for (String[] group : XOX_GROUPS) {
            doc.append("### ").append(group[0]).append("\n\n");
            for (int member = 1; member < group.length; member++) {
                String state = cursor < xoxStates.length
                        ? stateLabel(xoxStates[cursor]) : "";
                doc.append("- `").append(group[member]).append("` — ")
                        .append(state).append('\n');
                cursor++;
            }
            doc.append('\n');
        }

        doc.append("## ").append(getString(R.string.api_provided))
                .append(" (").append(lastServices.size()).append(")\n\n");
        if (lastServices.isEmpty()) {
            doc.append(getString(R.string.api_none)).append("\n");
        }
        for (AgeBridge.Service service : lastServices) {
            doc.append("### ").append(TextUtils.isEmpty(service.name)
                    ? service.uuid : service.name).append("\n\n");
            doc.append("- uuid: `").append(service.uuid).append("`\n");
            doc.append("- provider: ").append(providerName(service.provider))
                    .append(" (#").append(service.provider).append(")\n");
            doc.append("- interface version: v")
                    .append((service.version >> 16) & 0xFFFF).append('\n');
            doc.append("- methods: ").append(service.methods).append('\n');
            if (!TextUtils.isEmpty(service.description)) {
                doc.append("- description: ").append(service.description).append('\n');
            }
            doc.append('\n');
        }
        return doc.toString();
    }

    // ---------------------------------------------------------------- 行为

    private void pickModule() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQUEST_PICK_MODULE);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_PICK_MODULE || resultCode != RESULT_OK
                || data == null || data.getData() == null) {
            return;
        }
        Uri uri = data.getData();
        worker.execute(() -> {
            File cached = new File(getCacheDir(), "picked.xox");
            try {
                bridge.copyFromUri(uri, cached);
                String result = bridge.load(cached);
                long id = AgeBridge.moduleIdFrom(result);
                String name = "module-" + id;
                for (AgeBridge.Module module : bridge.modules()) {
                    if (module.id == id) {
                        name = module.name;
                        break;
                    }
                }
                store.save(cached, name);
                lastAction = result;
                afterAction();
            } catch (IOException error) {
                fail(getString(R.string.upload_failed), error);
            } finally {
                //noinspection ResultOfMethodCallIgnored
                cached.delete();
            }
        });
    }

    private void unloadModule(AgeBridge.Module module) {
        worker.execute(() -> {
            try {
                bridge.unload(module.id);
                for (ModuleStore.Entry entry : store.list()) {
                    if (entry.displayName.equals(module.name)) {
                        store.remove(entry.displayName, entry.file);
                    }
                }
                lastAction = "unloaded #" + module.id;
                afterAction();
            } catch (IOException error) {
                fail(getString(R.string.uninstall_failed), error);
            }
        });
    }

    private void deployBridge() {
        worker.execute(() -> {
            try {
                bridge.deploy();
                lastAction = "bridge deployed";
                rootUid = bridge.readIdentity();
                lastError = null;
                afterAction();
            } catch (IOException error) {
                fail(getString(R.string.deploy_failed), error);
            }
        });
    }

    private void restoreAll() {
        worker.execute(() -> {
            List<ModuleStore.Entry> entries = store.list();
            int loaded = 0;
            for (ModuleStore.Entry entry : entries) {
                try {
                    bridge.load(entry.file);
                    loaded++;
                } catch (IOException ignored) {
                    // 已在运行（EEXIST）或镜像损坏，跳过继续。
                }
            }
            lastAction = "restored " + loaded + "/" + entries.size();
            afterAction();
        });
    }

    /** AGE 进入新的 boot generation 后，把本地保存的模块重新装回去。 */
    private void autoRestore(AgeBridge.Status status) {
        if (status == null || restoring) {
            return;
        }
        long generation = status.number("generation");
        if (generation == prefs.getLong(PREF_RESTORED_GENERATION, -1L)) {
            return;
        }
        List<ModuleStore.Entry> entries = store.list();
        if (entries.isEmpty()) {
            prefs.edit().putLong(PREF_RESTORED_GENERATION, generation).apply();
            return;
        }
        restoring = true;
        worker.execute(() -> {
            int loaded = 0;
            for (ModuleStore.Entry entry : entries) {
                try {
                    bridge.load(entry.file);
                    loaded++;
                } catch (IOException ignored) {
                    // 跳过无法加载的条目。
                }
            }
            prefs.edit().putLong(PREF_RESTORED_GENERATION, generation).apply();
            restoring = false;
            final int done = loaded;
            ui.post(() -> {
                lastAction = "auto restored " + done + "/" + entries.size();
                afterAction();
            });
        });
    }

    private void afterAction() {
        boolean deployed = bridge.deployed();
        String[] statusErr = new String[1];
        AgeBridge.Status status = tryStatus(statusErr);
        List<AgeBridge.Module> modules = status != null ? tryModules() : new ArrayList<>();
        List<AgeBridge.Service> services = status != null ? tryServices() : new ArrayList<>();
        ui.post(() -> {
            bridgeDeployed = deployed;
            apply(status, modules, services, status != null ? null
                    : (statusErr[0] != null && !statusErr[0].isEmpty()
                            ? statusErr[0] : getString(R.string.not_connected)));
            Toast.makeText(this, lastAction, Toast.LENGTH_SHORT).show();
        });
    }

    private void refresh() {
        worker.execute(() -> {
            String identity = bridge.readIdentity();
            boolean deployed = !identity.isEmpty() && bridge.deployed();
            String[] statusErr = new String[1];
            AgeBridge.Status status = null;
            if (!identity.isEmpty()) {
                if (!deployed) {
                    try {
                        bridge.deploy();
                        deployed = bridge.deployed();
                    } catch (IOException error) {
                        statusErr[0] = error.getMessage();
                    }
                }
                status = tryStatus(statusErr);
                if (status == null && deployed && !bridge.ringMapLoaded()) {
                    try {
                        bridge.ensureRingMap();
                        status = tryStatus(statusErr);
                    } catch (IOException error) {
                        statusErr[0] = error.getMessage();
                    }
                }
            } else {
                statusErr[0] = getString(R.string.root_denied);
            }
            List<AgeBridge.Module> modules = status != null ? tryModules() : new ArrayList<>();
            List<AgeBridge.Service> services = status != null ? tryServices() : new ArrayList<>();
            final boolean finalDeployed = deployed;
            final AgeBridge.Status finalStatus = status;
            final String finalErr = statusErr[0];
            ui.post(() -> {
                rootUid = identity;
                bridgeDeployed = finalDeployed;
                apply(finalStatus, modules, services, finalStatus != null ? null
                        : (finalErr != null && !finalErr.isEmpty()
                                ? finalErr : getString(R.string.not_connected)));
                autoRestore(finalStatus);
            });
        });
    }

    private AgeBridge.Status tryStatus(String[] errorOut) {
        try {
            return bridge.status();
        } catch (IOException error) {
            if (errorOut != null && errorOut.length > 0) {
                errorOut[0] = error.getMessage();
            }
            return null;
        }
    }

    private List<AgeBridge.Module> tryModules() {
        try {
            return bridge.modules();
        } catch (IOException error) {
            return new ArrayList<>();
        }
    }

    private List<AgeBridge.Service> tryServices() {
        try {
            return bridge.services();
        } catch (IOException error) {
            return new ArrayList<>();
        }
    }

    private void apply(AgeBridge.Status status, List<AgeBridge.Module> modules,
                       List<AgeBridge.Service> services, String fallbackError) {
        lastStatus = status;
        lastModules = modules;
        lastServices = services;
        lastError = status != null ? null : fallbackError;
        renderCurrentPage();
    }

    private void fail(String what, IOException error) {
        String message = error.getMessage() == null ? error.toString() : error.getMessage();
        ui.post(() -> {
            lastError = message;
            renderCurrentPage();
            Toast.makeText(this, what + ": " + message, Toast.LENGTH_LONG).show();
        });
    }

    // ---------------------------------------------------------------- 格式化

    private static String abiLabel(int abi) {
        return ((abi >> 16) & 0xFFFF) + "." + (abi & 0xFFFF);
    }

    private static String mib(long bytes) {
        if (bytes >= 1024L * 1024L) {
            return String.format(java.util.Locale.US, "%.1f MiB", bytes / (1024.0 * 1024.0));
        }
        if (bytes >= 1024L) {
            return String.format(java.util.Locale.US, "%.1f KiB", bytes / 1024.0);
        }
        return bytes + " B";
    }
}
