#include "input.h"
#include <stdlib.h>

// Chỉ số nút joystick của SDL2 bản devkitPro (libnx) — giống switch-examples:
enum {
    JB_A = 0, JB_B = 1, JB_X = 2, JB_Y = 3,
    JB_LSTICK = 4, JB_RSTICK = 5,
    JB_L = 6, JB_R = 7, JB_ZL = 8, JB_ZR = 9,
    JB_PLUS = 10, JB_MINUS = 11,
    JB_DLEFT = 12, JB_DUP = 13, JB_DRIGHT = 14, JB_DDOWN = 15
    // 16..23: hướng gạt cần analog dạng nút -> bỏ qua, dùng trục (axis) cho chính xác
};

#define MAX_PADS     8
#define DEADZONE     14000     // gạt nhẹ dưới mức này coi như không gạt
#define FAST_ZONE    28000     // gạt gần hết cỡ -> lặp nhanh
#define REPEAT_DELAY 380       // ms trước khi bắt đầu lặp
#define REPEAT_SLOW  120
#define REPEAT_FAST  55

static SDL_Joystick *g_pads[MAX_PADS];

#define QSIZE 32
static Action g_q[QSIZE];
static int g_qh, g_qt;

static int g_dpad_mask;          // bit 0..3 = up, down, left, right (giữ D-pad)
static Action g_held;            // hướng đang giữ (D-pad hoặc analog)
static Uint32 g_next_repeat;
static Uint32 g_last_input;

static void push(Action a) {
    int n = (g_qt + 1) % QSIZE;
    if (n == g_qh) return;      // đầy thì bỏ
    g_q[g_qt] = a;
    g_qt = n;
    g_last_input = SDL_GetTicks();
}

static void open_pad(int index) {
    SDL_Joystick *j = SDL_JoystickOpen(index);
    if (!j) return;
    for (int i = 0; i < MAX_PADS; i++) if (g_pads[i] == j) return;
    for (int i = 0; i < MAX_PADS; i++) if (!g_pads[i]) { g_pads[i] = j; return; }
}

void input_init(void) {
    SDL_JoystickEventState(SDL_ENABLE);
    for (int i = 0; i < SDL_NumJoysticks() && i < MAX_PADS; i++) open_pad(i);
}

void input_shutdown(void) {
    for (int i = 0; i < MAX_PADS; i++) if (g_pads[i]) { SDL_JoystickClose(g_pads[i]); g_pads[i] = NULL; }
}

static Action dir_from_mask(int m) {
    if (m & 1) return ACT_UP;
    if (m & 2) return ACT_DOWN;
    if (m & 4) return ACT_LEFT;
    if (m & 8) return ACT_RIGHT;
    return ACT_NONE;
}

void input_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_JOYDEVICEADDED:
        open_pad(e->jdevice.which);
        break;
    case SDL_JOYDEVICEREMOVED:
        for (int i = 0; i < MAX_PADS; i++)
            if (g_pads[i] && SDL_JoystickInstanceID(g_pads[i]) == e->jdevice.which) {
                SDL_JoystickClose(g_pads[i]); g_pads[i] = NULL;
            }
        break;
    case SDL_JOYBUTTONDOWN:
        switch (e->jbutton.button) {
        case JB_A: push(ACT_A); break;
        case JB_B: push(ACT_B); break;
        case JB_X: push(ACT_X); break;
        case JB_Y: push(ACT_Y); break;
        case JB_L: push(ACT_L); break;
        case JB_R: push(ACT_R); break;
        case JB_ZL: push(ACT_ZL); break;
        case JB_ZR: push(ACT_ZR); break;
        case JB_PLUS: push(ACT_PLUS); break;
        case JB_MINUS: push(ACT_MINUS); break;
        case JB_DUP: g_dpad_mask |= 1; break;
        case JB_DDOWN: g_dpad_mask |= 2; break;
        case JB_DLEFT: g_dpad_mask |= 4; break;
        case JB_DRIGHT: g_dpad_mask |= 8; break;
        }
        break;
    case SDL_JOYBUTTONUP:
        switch (e->jbutton.button) {
        case JB_DUP: g_dpad_mask &= ~1; break;
        case JB_DDOWN: g_dpad_mask &= ~2; break;
        case JB_DLEFT: g_dpad_mask &= ~4; break;
        case JB_DRIGHT: g_dpad_mask &= ~8; break;
        }
        break;
    // Một số bản SDL2 báo D-pad dạng "hat" thay vì nút -> hỗ trợ cả hai
    case SDL_JOYHATMOTION: {
        int m = 0, v = e->jhat.value;
        if (v & SDL_HAT_UP) m |= 1;
        if (v & SDL_HAT_DOWN) m |= 2;
        if (v & SDL_HAT_LEFT) m |= 4;
        if (v & SDL_HAT_RIGHT) m |= 8;
        g_dpad_mask = m;
        break;
    }
    // Bàn phím (khi chạy thử trên PC/emulator)
    case SDL_KEYDOWN:
        if (e->key.repeat) break;
        switch (e->key.keysym.sym) {
        case SDLK_UP: g_dpad_mask |= 1; break;
        case SDLK_DOWN: g_dpad_mask |= 2; break;
        case SDLK_LEFT: g_dpad_mask |= 4; break;
        case SDLK_RIGHT: g_dpad_mask |= 8; break;
        case SDLK_RETURN: push(ACT_A); break;
        case SDLK_BACKSPACE: case SDLK_ESCAPE: push(ACT_B); break;
        case SDLK_x: push(ACT_X); break;
        case SDLK_y: push(ACT_Y); break;
        case SDLK_q: push(ACT_L); break;
        case SDLK_e: push(ACT_R); break;
        }
        break;
    case SDL_KEYUP:
        switch (e->key.keysym.sym) {
        case SDLK_UP: g_dpad_mask &= ~1; break;
        case SDLK_DOWN: g_dpad_mask &= ~2; break;
        case SDLK_LEFT: g_dpad_mask &= ~4; break;
        case SDLK_RIGHT: g_dpad_mask &= ~8; break;
        }
        break;
    }
}

// Đọc cần analog (trái: trục 0/1, phải: trục 2/3) của mọi tay cầm, lấy độ gạt lớn nhất
static Action stick_dir(int *strength) {
    int bx = 0, by = 0;
    for (int i = 0; i < MAX_PADS; i++) {
        if (!g_pads[i]) continue;
        int naxes = SDL_JoystickNumAxes(g_pads[i]);
        for (int a = 0; a + 1 < naxes && a < 4; a += 2) {
            int x = SDL_JoystickGetAxis(g_pads[i], a);
            int y = SDL_JoystickGetAxis(g_pads[i], a + 1);
            if (abs(x) > abs(bx)) bx = x;
            if (abs(y) > abs(by)) by = y;
        }
    }
    *strength = 0;
    if (abs(bx) < DEADZONE && abs(by) < DEADZONE) return ACT_NONE;
    if (abs(by) >= abs(bx)) { *strength = abs(by); return by < 0 ? ACT_UP : ACT_DOWN; }
    *strength = abs(bx);
    return bx < 0 ? ACT_LEFT : ACT_RIGHT;
}

void input_update(void) {
    Uint32 now = SDL_GetTicks();
    int strength = 0;
    Action dir = dir_from_mask(g_dpad_mask);
    int from_stick = 0;
    if (dir == ACT_NONE) { dir = stick_dir(&strength); from_stick = 1; }

    if (dir == ACT_NONE) { g_held = ACT_NONE; return; }

    if (dir != g_held) {
        g_held = dir;
        push(dir);
        g_next_repeat = now + REPEAT_DELAY;
        return;
    }
    if (now >= g_next_repeat) {
        push(dir);
        int fast = from_stick && strength >= FAST_ZONE;
        g_next_repeat = now + (fast ? REPEAT_FAST : REPEAT_SLOW);
        if (g_last_input == 0) g_last_input = now;
    }
}

Action input_next(void) {
    if (g_qh == g_qt) return ACT_NONE;
    Action a = g_q[g_qh];
    g_qh = (g_qh + 1) % QSIZE;
    return a;
}

bool input_recent(Uint32 ms) {
    return g_last_input && (SDL_GetTicks() - g_last_input) < ms;
}
