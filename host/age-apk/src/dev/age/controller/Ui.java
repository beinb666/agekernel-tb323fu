package dev.age.controller;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.animation.Interpolator;
import android.view.animation.PathInterpolator;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * Material 3 基线深色配色 + 少量手绘图标。
 *
 * 这个 APK 不经过 Gradle，无法依赖 Material Components，因此卡片、胶囊、进度条
 * 与图标全部用 GradientDrawable / Canvas 绘制；色值取 M3 baseline dark，
 * 与 KernelSU 管理器的观感保持一致。
 */
final class Ui {
    static final int BG = 0xFF141218;
    static final int CARD = 0xFF1D1B20;
    static final int CARD_HIGH = 0xFF211F26;
    static final int PRIMARY = 0xFFD0BCFF;
    static final int ON_PRIMARY = 0xFF381E72;
    static final int PRIMARY_BG = 0xFF4F378B;
    static final int ON_PRIMARY_BG = 0xFFEADDFF;
    static final int TEXT = 0xFFE6E0E9;
    static final int MUTED = 0xFFCAC4D0;
    static final int OUTLINE = 0xFF49454F;

    static final int OK = 0xFF9BE5A0;
    static final int OK_BG = 0xFF1E3A24;
    static final int WARN = 0xFFCAC4D0;
    static final int WARN_BG = 0xFF2B2930;
    static final int ERR = 0xFFF2B8B5;
    static final int ERR_BG = 0xFF4A2220;

    private final Context context;
    private final Typeface mono = Typeface.create(Typeface.MONOSPACE, Typeface.NORMAL);

    /** M3 emphasized decelerate，用于入场与回弹。 */
    private static final Interpolator EMPHASIZED =
            new PathInterpolator(0.05f, 0.7f, 0.1f, 1f);
    /** 按下时用更快的前段曲线，手感更跟手。 */
    private static final Interpolator PRESS =
            new PathInterpolator(0.3f, 0f, 0.8f, 0.15f);

    Ui(Context context) {
        this.context = context;
    }

    int dp(float value) {
        return Math.round(value * context.getResources().getDisplayMetrics().density);
    }

    TextView text(String value, float sizeSp, int color) {
        TextView view = new TextView(context);
        view.setText(value);
        view.setTextSize(sizeSp);
        view.setTextColor(color);
        view.setIncludeFontPadding(false);
        // 部分国产 ROM 的默认字体是衬线族，显式指定无衬线才能与 M3 观感一致。
        view.setTypeface(Typeface.create("sans-serif", Typeface.NORMAL));
        return view;
    }

    TextView mono(String value, float sizeSp, int color) {
        TextView view = text(value, sizeSp, color);
        view.setTypeface(mono);
        return view;
    }

    TextView title(String value, float sizeSp) {
        TextView view = text(value, sizeSp, TEXT);
        view.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        return view;
    }

    /** 状态圆点：M3 里用小块颜色表示连接状态。 */
    View dot(int color, int sizeDp) {
        View dot = new View(context);
        dot.setBackground(shape(color, sizeDp / 2f));
        dot.setLayoutParams(new LinearLayout.LayoutParams(dp(sizeDp), dp(sizeDp)));
        return dot;
    }

    LinearLayout vertical() {
        LinearLayout layout = new LinearLayout(context);
        layout.setOrientation(LinearLayout.VERTICAL);
        return layout;
    }

    LinearLayout horizontal() {
        LinearLayout layout = new LinearLayout(context);
        layout.setOrientation(LinearLayout.HORIZONTAL);
        layout.setGravity(Gravity.CENTER_VERTICAL);
        return layout;
    }

    private GradientDrawable shape(int color, float radiusDp) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setColor(color);
        drawable.setCornerRadius(dp(radiusDp));
        return drawable;
    }

    /** M3 filled card：12dp 圆角，surface 容器色。 */
    LinearLayout card() {
        LinearLayout card = vertical();
        card.setBackground(shape(CARD, 16));
        int pad = dp(16);
        card.setPadding(pad, dp(14), pad, dp(14));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        params.bottomMargin = dp(12);
        card.setLayoutParams(params);
        return card;
    }

    /** 卡片标题行，返回内容容器。 */
    LinearLayout cardBody(LinearLayout card, String heading) {
        if (heading != null) {
            TextView label = text(heading, 13f, MUTED);
            label.setLetterSpacing(0.02f);
            card.addView(label);
        }
        LinearLayout body = vertical();
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        if (heading != null) {
            params.topMargin = dp(10);
        }
        body.setLayoutParams(params);
        card.addView(body);
        return body;
    }

    View row(LinearLayout parent, String label, String value, int valueColor) {
        LinearLayout line = horizontal();
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        params.topMargin = dp(8);
        line.setLayoutParams(params);

        line.addView(text(label, 13.5f, MUTED), new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        TextView val = mono(value, 13.5f, valueColor);
        val.setGravity(Gravity.END);
        line.addView(val);
        parent.addView(line);
        return line;
    }

    TextView chip(String value, int foreground, int background) {
        TextView chip = text(value, 11.5f, foreground);
        chip.setBackground(shape(background, 12));
        chip.setPadding(dp(10), dp(4), dp(10), dp(4));
        chip.setGravity(Gravity.CENTER);
        return chip;
    }

    View statusRow(LinearLayout parent, String label, TextView chip) {
        LinearLayout line = horizontal();
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        params.topMargin = dp(8);
        line.setLayoutParams(params);
        line.addView(text(label, 13.5f, MUTED), new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        line.addView(chip);
        parent.addView(line);
        return line;
    }

    View bar(long used, long total) {
        LinearLayout track = horizontal();
        track.setBackground(shape(OUTLINE, 3));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(5));
        params.topMargin = dp(7);
        track.setLayoutParams(params);
        track.setWeightSum(1000f);

        double ratio = total > 0 ? Math.min(1.0, Math.max(0.0, (double) used / total)) : 0.0;
        int fill = (int) Math.round(ratio * 1000.0);
        if (used > 0 && fill == 0) {
            fill = 1;
        }
        View left = new View(context);
        left.setBackground(shape(PRIMARY, 3));
        track.addView(left, new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.MATCH_PARENT, fill));
        track.addView(new View(context), new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.MATCH_PARENT, Math.max(0, 1000 - fill)));
        return track;
    }

    /** 按压缩放 + 透明度回弹，统一所有可点元素的缓存手感。 */
    View pressable(View view) {
        view.setOnTouchListener((v, event) -> {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    v.animate().scaleX(0.96f).scaleY(0.96f).alpha(0.85f)
                            .setDuration(90).setInterpolator(PRESS).start();
                    break;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    v.animate().scaleX(1f).scaleY(1f).alpha(1f)
                            .setDuration(200).setInterpolator(EMPHASIZED).start();
                    break;
                default:
                    break;
            }
            return false;
        });
        return view;
    }

    /** 页面入场：轻微上移 + 淡入。 */
    void animatePageIn(View page) {
        page.animate().cancel();
        page.setAlpha(0f);
        page.setTranslationY(dp(14));
        page.animate().alpha(1f).translationY(0f)
                .setDuration(220).setInterpolator(EMPHASIZED).start();
    }

    /** 列表项错峰入场，避免整页同时弹出。 */
    void animateItemIn(View item, int index) {
        item.animate().cancel();
        item.setAlpha(0f);
        item.setTranslationY(dp(10));
        item.animate().alpha(1f).translationY(0f)
                .setStartDelay(Math.min(index, 8) * 28L)
                .setDuration(200).setInterpolator(EMPHASIZED).start();
    }

    /** 文本按钮：primary 前景、无底色，符合 M3 TextButton。 */
    TextView textButton(String label, Runnable action) {
        TextView button = text(label, 14f, PRIMARY);
        button.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        button.setGravity(Gravity.CENTER);
        button.setPadding(dp(14), dp(10), dp(14), dp(10));
        button.setClickable(true);
        button.setOnClickListener(v -> action.run());
        return (TextView) pressable(button);
    }

    /** tonal 按钮：secondary container 底色。 */
    TextView tonalButton(String label, Runnable action) {
        TextView button = text(label, 14f, PRIMARY);
        button.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        button.setBackground(shape(0xFF2B2930, 20));
        button.setGravity(Gravity.CENTER);
        button.setPadding(dp(18), dp(10), dp(18), dp(10));
        button.setClickable(true);
        button.setOnClickListener(v -> action.run());
        return (TextView) pressable(button);
    }

    /** M3 扩展 FAB：56dp 圆，primary container，内部十字手绘。 */
    View fab(Runnable action) {
        FrameLayout fab = new FrameLayout(context);
        fab.setBackground(shape(PRIMARY_BG, 28));
        fab.setClickable(true);
        fab.setFocusable(true);
        fab.setElevation(dp(6));
        fab.setOnClickListener(v -> action.run());

        View plus = icon(ICON_PLUS, ON_PRIMARY_BG, 24);
        fab.addView(plus, new FrameLayout.LayoutParams(dp(24), dp(24), Gravity.CENTER));
        return pressable(fab);
    }

    // ------------------------------------------------------------ 手绘图标

    static final int ICON_HOME = 0;
    static final int ICON_MODULES = 1;
    static final int ICON_API = 2;
    static final int ICON_PLUS = 3;

    View icon(int type, int color, int sizeDp) {
        Glyph glyph = new Glyph(context, type, color);
        glyph.setLayoutParams(new LinearLayout.LayoutParams(dp(sizeDp), dp(sizeDp)));
        return glyph;
    }

    private static final class Glyph extends View {
        private final int type;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        Glyph(Context context, int type, int color) {
            super(context);
            this.type = type;
            paint.setColor(color);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setStrokeJoin(Paint.Join.ROUND);
            paint.setStrokeWidth(sizeDpStub());
        }

        private float sizeDpStub() {
            return 2f * getResources().getDisplayMetrics().density;
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float width = getWidth();
            float height = getHeight();
            float stroke = 2f * getResources().getDisplayMetrics().density;
            paint.setStrokeWidth(stroke);
            path.reset();
            switch (type) {
                case ICON_HOME: {
                    float left = width * 0.18f;
                    float right = width * 0.82f;
                    float top = height * 0.45f;
                    float bottom = height * 0.84f;
                    path.moveTo(left, top);
                    path.lineTo(width * 0.5f, height * 0.18f);
                    path.lineTo(right, top);
                    path.moveTo(left, top);
                    path.lineTo(left, bottom);
                    path.lineTo(right, bottom);
                    path.lineTo(right, top);
                    break;
                }
                case ICON_MODULES: {
                    float gap = width * 0.10f;
                    float size = width * 0.30f;
                    for (int row = 0; row < 2; row++) {
                        for (int column = 0; column < 2; column++) {
                            float x = width * 0.17f + column * (size + gap);
                            float y = height * 0.17f + row * (size + gap);
                            path.addRoundRect(x, y, x + size, y + size,
                                    size * 0.25f, size * 0.25f, Path.Direction.CW);
                        }
                    }
                    break;
                }
                default: {
                    if (type == ICON_PLUS) {
                        float arm = width * 0.26f;
                        path.moveTo(width * 0.5f - arm, height * 0.5f);
                        path.lineTo(width * 0.5f + arm, height * 0.5f);
                        path.moveTo(width * 0.5f, height * 0.5f - arm);
                        path.lineTo(width * 0.5f, height * 0.5f + arm);
                    } else {
                        float left = width * 0.30f;
                        float right = width * 0.70f;
                        float mid = height * 0.5f;
                        path.moveTo(width * 0.45f, height * 0.25f);
                        path.lineTo(left, mid);
                        path.lineTo(width * 0.45f, height * 0.75f);
                        path.moveTo(width * 0.55f, height * 0.25f);
                        path.lineTo(right, mid);
                        path.lineTo(width * 0.55f, height * 0.75f);
                    }
                    break;
                }
            }
            canvas.drawPath(path, paint);
        }
    }

    View divider() {
        View line = new View(context);
        line.setBackgroundColor(0x3349454F);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(1));
        params.topMargin = dp(10);
        line.setLayoutParams(params);
        return line;
    }
}
