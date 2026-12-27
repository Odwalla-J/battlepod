package org.battlepod.mechbay;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.SweepGradient;
import android.graphics.drawable.Drawable;
import android.os.SystemClock;
import android.view.View;

/** The console's look, drawn: steel buttons, hazard stripes, black wells, the radar. */
final class Steel {
    static final int ORANGE = 0xFFFF7A10, GREEN = 0xFF38E04A, AMBER = 0xFFFFB040, RED = 0xFFFF4A30, PALE = 0xFFE4E8DC;

    private Steel() {}

    /** A drawing that needs no more than its bounds, the density, and whether it is pressed or off. */
    abstract static class Art extends Drawable {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        final float d;
        boolean pressed, off;

        Art(Context c) { d = c.getResources().getDisplayMetrics().density; }

        abstract void paint(Canvas c, float w, float h);

        @Override public void draw(Canvas c) {
            int s = c.save();
            c.translate(getBounds().left, getBounds().top);
            p.reset();
            p.setAntiAlias(true);
            paint(c, getBounds().width(), getBounds().height());
            c.restoreToCount(s);
        }

        @Override public boolean isStateful() { return true; }

        @Override protected boolean onStateChange(int[] state) {
            boolean was = pressed, wasOff = off;
            pressed = false;
            off = true;
            for (int s : state) {
                if (s == android.R.attr.state_pressed || s == android.R.attr.state_focused) pressed = true;
                if (s == android.R.attr.state_enabled) off = false;
            }
            if (was != pressed || wasOff != off) invalidateSelf();
            return true;
        }

        @Override public void setAlpha(int a) {}

        @Override public void setColorFilter(ColorFilter f) {}

        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    /** Diagonal stripes over a rectangle. */
    static void stripes(Canvas c, Paint p, RectF r, float step, int color) {
        c.save();
        c.clipRect(r);
        p.setStyle(Paint.Style.FILL);
        p.setColor(color);
        Path s = new Path();
        float h = r.height();
        for (float x = r.left - h - step; x < r.right + step; x += 2 * step) {
            s.moveTo(x, r.bottom);
            s.lineTo(x + h * .7f, r.top);
            s.lineTo(x + h * .7f + step, r.top);
            s.lineTo(x + step, r.bottom);
            s.close();
        }
        c.drawPath(s, p);
        c.restore();
    }

    /** The yellow and black strip along the top. */
    static Drawable strip(Context x) {
        return new Art(x) {
            @Override void paint(Canvas c, float w, float h) {
                c.drawColor(0xFF15170F);
                stripes(c, p, new RectF(0, 0, w, h), 13 * d, 0xFFB5A53A);
            }
        };
    }

    /** A hexagonal steel button. */
    static Drawable button(Context x) {
        return new Art(x) {
            @Override void paint(Canvas c, float w, float h) {
                float n = 11 * d;
                Path hex = new Path();
                hex.moveTo(n, 0); hex.lineTo(w - n, 0); hex.lineTo(w, h / 2); hex.lineTo(w - n, h); hex.lineTo(n, h); hex.lineTo(0, h / 2);
                hex.close();
                p.setShader(new LinearGradient(0, 0, 0, h, new int[] {0xFFA9BBA9, 0xFF4C6352, 0xFF2C3F33, 0xFF0E1610},
                        new float[] {0, .12f, .88f, 1}, Shader.TileMode.CLAMP));
                c.drawPath(hex, p);
                p.setShader(null);
                RectF in = new RectF(18 * d, 5 * d, w - 18 * d, h - 5 * d);
                p.setColor(off ? 0xFF2F3A33 : pressed ? 0xFF1C2E23 : 0xFF3A5142);
                c.drawRect(in, p);
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(d);
                p.setColor(0xFF15211A);
                c.drawLine(in.left, in.bottom, in.left, in.top, p);
                c.drawLine(in.left, in.top, in.right, in.top, p);
                p.setColor(0xFF7B917F);
                c.drawLine(in.right, in.top, in.right, in.bottom, p);
                c.drawLine(in.right, in.bottom, in.left, in.bottom, p);
                p.setStyle(Paint.Style.FILL);
                p.setColor(0xFF0D140F);
                c.drawCircle(10 * d, h / 2, 2.2f * d, p);
                c.drawCircle(w - 10 * d, h / 2, 2.2f * d, p);
            }
        };
    }

    /** The striped button: the screen's main action. */
    static Drawable go(Context x) {
        return new Art(x) {
            @Override void paint(Canvas c, float w, float h) {
                RectF r = new RectF(1.5f * d, 1.5f * d, w - 1.5f * d, h - 1.5f * d);
                p.setColor(0xFF0A0000);
                c.drawRoundRect(r, 4 * d, 4 * d, p);
                stripes(c, p, r, 17 * d, off ? 0xFF4A1A1A : pressed ? 0xFFFF1010 : 0xFFB80A0A);
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(2.5f * d);
                p.setColor(off ? 0xFF8A8A8A : 0xFFE8E8E8);
                c.drawRoundRect(r, 4 * d, 4 * d, p);
            }
        };
    }

    /** A black well; round: with the information box's white border, else the display's green one with cut corners. */
    static Drawable well(Context x, boolean round) {
        return new Art(x) {
            @Override void paint(Canvas c, float w, float h) {
                float e = 1.5f * d, n = round ? 0 : Math.min(20 * d, h / 3);
                Path s = new Path();
                if (round) {
                    s.addRoundRect(new RectF(e, e, w - e, h - e), 6 * d, 6 * d, Path.Direction.CW);
                } else {
                    s.moveTo(e, e); s.lineTo(w - n, e); s.lineTo(w - e, n); s.lineTo(w - e, h - n); s.lineTo(w - n, h - e); s.lineTo(e, h - e);
                    s.close();
                }
                p.setColor(round ? Color.BLACK : 0xFF050E0B);
                c.drawPath(s, p);
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(round ? 2 * d : 1.5f * d);
                p.setColor(round ? 0xFFE8E8E8 : 0xFF3F8F5A);
                c.drawPath(s, p);
            }
        };
    }

    /** The radar: it sweeps while the search runs, and shows a mark for every bay found. */
    static final class Radar extends View {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float d;
        private boolean on;
        private int marks;

        Radar(Context c) {
            super(c);
            d = c.getResources().getDisplayMetrics().density;
            setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        }

        void show(boolean sweeping, int bays) {
            on = sweeping;
            marks = bays;
            invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            float cx = getWidth() / 2f, cy = getHeight() / 2f, r = Math.min(cx, cy) - 14 * d;
            if (r < 24 * d) return;
            float turn = (SystemClock.uptimeMillis() % 2600) / 2600f * 360;
            if (on) {
                c.save();
                c.rotate(turn, cx, cy);
                p.setStyle(Paint.Style.FILL);
                p.setShader(new SweepGradient(cx, cy, new int[] {0x0038E04A, 0x0038E04A, 0x7038E04A}, new float[] {0, .72f, 1}));
                c.drawCircle(cx, cy, r, p);
                p.setShader(null);
                c.restore();
            }
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(d);
            p.setColor(0xFF2C6B43);
            for (int i = 1; i <= 4; i++) c.drawCircle(cx, cy, r * i / 4, p);
            c.drawLine(cx - r, cy, cx + r, cy, p);
            c.drawLine(cx, cy - r, cx, cy + r, p);
            for (int a = 0; a < 360; a += 10) {
                double t = Math.toRadians(a);
                float k = a % 30 == 0 ? .93f : .97f, x = (float) Math.cos(t), y = (float) Math.sin(t);
                c.drawLine(cx + x * r * k, cy + y * r * k, cx + x * r, cy + y * r, p);
            }
            p.setStyle(Paint.Style.FILL);
            p.setColor(GREEN);
            Path own = new Path();
            own.moveTo(cx, cy - 7 * d); own.lineTo(cx + 5 * d, cy + 5 * d); own.lineTo(cx - 5 * d, cy + 5 * d);
            own.close();
            c.drawPath(own, p);
            p.setColor(ORANGE);
            for (int i = 0; i < marks; i++) {
                double t = Math.toRadians(-52 + i * 137.5);
                float x = cx + (float) Math.cos(t) * r * .62f, y = cy + (float) Math.sin(t) * r * .62f;
                c.drawRect(x - 5 * d, y - 5 * d, x + 5 * d, y + 5 * d, p);
            }
            if (on) postInvalidateOnAnimation();
        }
    }
}
