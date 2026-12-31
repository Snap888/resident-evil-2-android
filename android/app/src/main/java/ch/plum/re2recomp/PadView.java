package ch.plum.re2recomp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.util.SparseArray;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;

/**
 * Resident Evil 2 touch gamepad overlay driving XInput pad 0 + right-side drag look (Re2Activity.native*).
 * Includes D-Pad quick-weapon shortcuts (Up/Down/Left/Right), Aim (LT), Fire (RT), Reload (X),
 * Inventory (Y), Interact (A), Cancel/Quick-Turn (B), Run (LB), Sub-Weapon (RB), Map (Back), Pause (Start).
 */
public class PadView extends View {
    static final int DPAD_UP = 0x1, DPAD_DOWN = 0x2, DPAD_LEFT = 0x4, DPAD_RIGHT = 0x8;
    static final int START = 0x10, BACK = 0x20, LS = 0x40, RS = 0x80, LB = 0x100, RB = 0x200;
    static final int A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000;
    static final int LT = 1 << 16, RT = 1 << 17;

    private static final class Btn {
        final String label; final int bits; final RectF r = new RectF(); final boolean round;
        Btn(String label, int bits, boolean round) { this.label = label; this.bits = bits; this.round = round; }
    }

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), stroke = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Btn[] btns = {
        new Btn("A", A, true), new Btn("B", B, true), new Btn("X", X, true), new Btn("Y", Y, true),
        new Btn("LB", LB, false), new Btn("RB", RB, false), new Btn("LT", LT, false), new Btn("RT", RT, false),
        new Btn("Map", BACK, false), new Btn("Start", START, false),
        new Btn("LS", LS, true), new Btn("RS", RS, true),
        new Btn("↑", DPAD_UP, false), new Btn("↓", DPAD_DOWN, false),
        new Btn("←", DPAD_LEFT, false), new Btn("→", DPAD_RIGHT, false),
    };
    private final RectF menuButton = new RectF(), menuPanel = new RectF();
    private final RectF padAction = new RectF(), exitAction = new RectF();
    private boolean shown, menuOpen;
    interface MenuListener { void onExitRequested(); }
    private MenuListener menuListener;
    void setMenuListener(MenuListener listener) { menuListener = listener; }
    private float lookX, lookY;
    static final float LOOK_GAIN = 1.0f;
    private final SparseArray<Integer> owner = new SparseArray<>();
    private float stickCx, stickCy, stickR, rStickCx, rStickCy, rStickR, lx, ly, rx, ry, rsX0, rsY0;
    private long rsT0;
    private boolean rsMoved;
    private int held;

    private static boolean hasHardwareGamepad() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d == null) continue;
            int src = d.getSources();
            if ((src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
                return true;
            }
        }
        return false;
    }

    public void hideForGamepad() {
        if (shown) {
            shown = false;
            release();
            invalidate();
        }
    }

    public PadView(Context c, String touchMode) {
        super(c);
        if ("on".equals(touchMode)) shown = true;
        else if ("off".equals(touchMode)) shown = false;
        else shown = !hasHardwareGamepad();
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeWidth(3f);
        stroke.setColor(Color.argb(170, 255, 255, 255));
        text.setColor(Color.argb(225, 255, 255, 255));
        text.setTextAlign(Paint.Align.CENTER);
    }

    @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
        float u = Math.min(w, h) / 12f;
        stickR = u * 1.55f; stickCx = u * 2.3f; stickCy = h - u * 2.5f;
        float cx = w - u * 2.5f, cy = h - u * 2.7f, b = u * 0.72f, d = u * 1.22f;
        btns[0].r.set(cx - b, cy + d - b, cx + b, cy + d + b);   // A bottom
        btns[1].r.set(cx + d - b, cy - b, cx + d + b, cy + b);   // B right
        btns[2].r.set(cx - d - b, cy - b, cx - d + b, cy + b);   // X left
        btns[3].r.set(cx - b, cy - d - b, cx + b, cy - d + b);   // Y top
        float sw = u * 2.1f, sh = u * 0.9f;
        btns[4].r.set(u * 0.5f, h - u * 6.4f, u * 0.5f + sw, h - u * 6.4f + sh);         // LB
        btns[6].r.set(u * 0.5f, h - u * 7.6f, u * 0.5f + sw, h - u * 7.6f + sh);         // LT (Aim)
        btns[5].r.set(w - u * 0.5f - sw, h - u * 6.4f, w - u * 0.5f, h - u * 6.4f + sh); // RB
        btns[7].r.set(w - u * 0.5f - sw, h - u * 7.6f, w - u * 0.5f, h - u * 7.6f + sh); // RT (Fire)
        btns[8].r.set(w / 2f - u * 2.5f, u * 0.4f, w / 2f - u * 0.35f, u * 1.2f);        // Back (Map)
        btns[9].r.set(w / 2f + u * 0.35f, u * 0.4f, w / 2f + u * 2.5f, u * 1.2f);        // Start
        float sb = u * 0.52f;
        btns[10].r.set(stickCx + stickR * 1.25f - sb, stickCy + stickR * 0.85f - sb, stickCx + stickR * 1.25f + sb, stickCy + stickR * 0.85f + sb);
        /* Dedicated Right Analog Stick (camera look) between D-Pad and face buttons */
        rStickR = u * 1.35f;
        rStickCx = w - u * 6.3f;
        rStickCy = h - u * 2.5f;
        btns[11].r.set(rStickCx - rStickR * 1.25f - sb, rStickCy + rStickR * 0.85f - sb, rStickCx - rStickR * 1.25f + sb, rStickCy + rStickR * 0.85f + sb);
        /* D-Pad (RE2 Quick Weapon Slots) positioned cleanly right of the left stick */
        float dcx = stickCx + u * 3.1f, dcy = h - u * 4.4f, db = u * 0.48f, dd = u * 1.06f;
        btns[12].r.set(dcx - db, dcy - dd - db, dcx + db, dcy - dd + db); // Up
        btns[13].r.set(dcx - db, dcy + dd - db, dcx + db, dcy + dd + db); // Down
        btns[14].r.set(dcx - dd - db, dcy - db, dcx - dd + db, dcy + db); // Left
        btns[15].r.set(dcx + dd - db, dcy - db, dcx + dd + db, dcy + db); // Right
        menuButton.set(w - u * 2.0f, u * 0.4f, w - u * 0.4f, u * 1.2f);
        menuPanel.set(w - u * 5.7f, u * 1.45f, w - u * 0.4f, u * 5.1f);
        padAction.set(menuPanel.left + u * 0.18f, menuPanel.top + u * 0.18f,
                menuPanel.right - u * 0.18f, menuPanel.top + u * 1.72f);
        exitAction.set(menuPanel.left + u * 0.18f, menuPanel.top + u * 1.95f,
                menuPanel.right - u * 0.18f, menuPanel.bottom - u * 0.18f);
        text.setTextSize(u * 0.42f);
    }

    @Override protected void onDraw(Canvas cv) {
        fill.setColor(Color.argb(185, 12, 14, 20));
        cv.drawRoundRect(menuButton, 12, 12, fill);
        cv.drawRoundRect(menuButton, 12, 12, stroke);
        cv.drawText(menuOpen ? "×" : "☰", menuButton.centerX(),
                menuButton.centerY() + text.getTextSize() / 3, text);
        if (menuOpen) {
            fill.setColor(Color.argb(225, 14, 16, 22));
            cv.drawRoundRect(menuPanel, 14, 14, fill);
            cv.drawRoundRect(menuPanel, 14, 14, stroke);
            fill.setColor(Color.argb(165, 45, 49, 58));
            cv.drawRoundRect(padAction, 10, 10, fill);
            cv.drawRoundRect(exitAction, 10, 10, fill);
            String padLabel = getContext().getString(shown ? R.string.overlay_pad_hide : R.string.overlay_pad_show);
            String exitLabel = getContext().getString(R.string.overlay_exit);
            cv.drawText(padLabel, padAction.centerX(), padAction.centerY() + text.getTextSize() / 3, text);
            cv.drawText(exitLabel, exitAction.centerX(), exitAction.centerY() + text.getTextSize() / 3, text);
        }
        if (!shown) return;
        fill.setColor(Color.argb(58, 255, 255, 255));
        cv.drawCircle(stickCx, stickCy, stickR, fill);
        cv.drawCircle(stickCx, stickCy, stickR, stroke);
        fill.setColor(Color.argb(145, 255, 255, 255));
        cv.drawCircle(stickCx + lx * stickR, stickCy - ly * stickR, stickR * 0.4f, fill);
        /* Right Analog Stick (Camera Look) */
        fill.setColor(Color.argb(58, 255, 255, 255));
        cv.drawCircle(rStickCx, rStickCy, rStickR, fill);
        cv.drawCircle(rStickCx, rStickCy, rStickR, stroke);
        fill.setColor(Color.argb(145, 255, 255, 255));
        cv.drawCircle(rStickCx + rx * rStickR, rStickCy - ry * rStickR, rStickR * 0.4f, fill);
        for (Btn b : btns) {
            boolean down = (held & b.bits) != 0;
            fill.setColor(down ? Color.argb(175, 218, 56, 58) : Color.argb(75, 0, 0, 0));
            if (b.round) { cv.drawOval(b.r, fill); cv.drawOval(b.r, stroke); }
            else { cv.drawRoundRect(b.r, 14, 14, fill); cv.drawRoundRect(b.r, 14, 14, stroke); }
            cv.drawText(b.label, b.r.centerX(), b.r.centerY() + text.getTextSize() / 3, text);
        }
    }

    private int hit(float x, float y) {
        if (menuButton.contains(x, y)) return -3;
        if (menuOpen && padAction.contains(x, y)) return -5;
        if (menuOpen && exitAction.contains(x, y)) return -6;
        if (!shown) return -2;
        float dx = x - stickCx, dy = y - stickCy;
        if (dx * dx + dy * dy < stickR * stickR * 2.1f) return -1;
        float rdx = x - rStickCx, rdy = y - rStickCy;
        if (rdx * rdx + rdy * rdy < rStickR * rStickR * 1.9f) return -4;
        for (int i = 0; i < btns.length; i++) {
            RectF r = new RectF(btns[i].r);
            r.inset(-r.width() * 0.14f, -r.height() * 0.14f);
            if (r.contains(x, y)) return i;
        }
        return -2;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        int a = e.getActionMasked(), idx = e.getActionIndex(), id = e.getPointerId(idx);
        switch (a) {
        case MotionEvent.ACTION_DOWN: case MotionEvent.ACTION_POINTER_DOWN: {
            int h = hit(e.getX(idx), e.getY(idx));
            if (h == -3) { menuOpen = !menuOpen; release(); invalidate(); return true; }
            if (h == -5) { shown = !shown; menuOpen = false; release(); invalidate(); return true; }
            if (h == -6) {
                menuOpen = false; release(); invalidate();
                if (menuListener != null) menuListener.onExitRequested();
                return true;
            }
            if (menuOpen && !menuPanel.contains(e.getX(idx), e.getY(idx))) menuOpen = false;
            owner.put(id, h);
            if (h == -2) { rsX0 = lookX = e.getX(idx); rsY0 = lookY = e.getY(idx); rsT0 = e.getEventTime(); rsMoved = false; }
            if (h >= 0) { held |= btns[h].bits; send(); }
            move(e);
            return true;
        }
        case MotionEvent.ACTION_MOVE:
            move(e);
            return true;
        case MotionEvent.ACTION_UP: case MotionEvent.ACTION_POINTER_UP: case MotionEvent.ACTION_CANCEL: {
            Integer h = owner.get(id);
            owner.remove(id);
            if (a == MotionEvent.ACTION_CANCEL || a == MotionEvent.ACTION_UP) owner.clear();
            if (h != null) {
                if (h == -1) { lx = 0; ly = 0; }
                if (h == -4) { rx = 0; ry = 0; }
                if (h == -2) {
                    if (!rsMoved && e.getEventTime() - rsT0 < 300)
                        Re2Activity.nativeTap(e.getX(idx) / getWidth(), e.getY(idx) / getHeight());
                }
                if (h >= 0) held &= ~btns[h].bits;
            }
            if (owner.size() == 0) { held = 0; lx = ly = rx = ry = 0; }
            send();
            return true;
        }
        }
        return true;
    }

    private void move(MotionEvent e) {
        boolean padChanged = false;
        for (int i = 0; i < e.getPointerCount(); i++) {
            Integer h = owner.get(e.getPointerId(i));
            if (h == null) continue;
            float x = e.getX(i), y = e.getY(i);
            if (h == -1) {
                float dx = (x - stickCx) / stickR, dy = (y - stickCy) / stickR, m = (float) Math.hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                if (dx != lx || -dy != ly) { lx = dx; ly = -dy; padChanged = true; }
            } else if (h == -4) {
                float dx = (x - rStickCx) / rStickR, dy = (y - rStickCy) / rStickR, m = (float) Math.hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                if (dx != rx || -dy != ry) { rx = dx; ry = -dy; padChanged = true; }
            } else if (h == -2) {
                if (Math.hypot(x - rsX0, y - rsY0) > Math.max(stickR * 0.15f, 12f)) rsMoved = true;
                if (rsMoved) Re2Activity.nativeLook((x - lookX) * LOOK_GAIN / getWidth(), (y - lookY) * LOOK_GAIN / getHeight());
                lookX = x; lookY = y;
            }
        }
        if (padChanged) send();
    }

    private void release() { owner.clear(); held = 0; lx = ly = rx = ry = 0; send(); }

    private void send() {
        Re2Activity.nativeSetPad(held & 0xFFFF, (held & LT) != 0 ? 255 : 0, (held & RT) != 0 ? 255 : 0,
                (int) (lx * 32767), (int) (ly * 32767), (int) (rx * 32767), (int) (ry * 32767));
        invalidate();
    }
}
