#include "hal/Pad.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "hal/Pointer.h"
#include "hal/TextInput.h"
#include "hal/Window.h"

#ifdef __SWITCH__
// SDL's own way in for a key (events/SDL_keyboard_c.h), which its Switch port
// uses for a USB keyboard. SDL is linked in whole on the Switch.
extern "C" int SDL_SendKeyboardKey(Uint8 state, SDL_Scancode scancode);
#endif

#ifdef __ANDROID__
#include <jni.h>
// SDL's way in for a key on Android (SDL_android.c), the one a keyboard
// plugged into the phone takes, by Android's key code; SDL keeps its modifier
// state (Shift) from it as from a keyboard. The JNI arguments go unused, as
// with hal/Pointer's mouse.
extern "C" JNIEXPORT void JNICALL Java_org_libsdl_app_SDLActivity_onNativeKeyDown(JNIEnv* env, jclass cls,
                                                                                   jint keycode);
extern "C" JNIEXPORT void JNICALL Java_org_libsdl_app_SDLActivity_onNativeKeyUp(JNIEnv* env, jclass cls,
                                                                                 jint keycode);
#endif

namespace HAL::Pad {

namespace {

// How far a stick leans before it counts, of its full reach: a stick at rest
// is seldom quite at its middle.
constexpr float kDeadZone = 0.15f;
// The pointer's speed with the stick pushed all the way, in screen heights a
// second.
constexpr float kPointerSpeed = 1.4f;
constexpr Uint32 kRumbleMs = 30;
// A trigger's pull to be taken as held, and to be let go, of 32767.
constexpr int kTriggerOn = 16384;
constexpr int kTriggerOff = 8192;
#ifdef __ANDROID__
// SDL's joystick buttons for an L2 and an R2 that are buttons, not triggers,
// on Android (joystick/android: AKEYCODE_BUTTON_L2 and AKEYCODE_BUTTON_R2).
constexpr int kJoystickL2 = 15;
constexpr int kJoystickR2 = 16;
#endif

struct State {
    bool enabled = false;
    bool opened = false;
    SDL_Joystick* joystick = nullptr;
    // Android's controllers: every one SDL knows the layout of, and the one
    // used last, whose sticks count (`joystick` is its).
    std::vector<SDL_GameController*> controllers;
    SDL_GameController* controller = nullptr;
    float x = -1.0f;   // the pointer, window pixels; below zero until placed
    float y = -1.0f;
    bool zl = false;   // held: the right stick zooms
    bool zr = false;
    // Android's L2 and R2: pulled as a trigger, or pressed as a button.
    bool zl_pulled = false;
    bool zl_pressed = false;
    bool zr_pulled = false;
    bool zr_pressed = false;
    Uint64 last = 0;   // SDL's performance counter at the last Update
};
State g;

#ifdef __ANDROID__
// Android's key code (KeyEvent) for a key the controls press.
int AndroidKey(SDL_Scancode key) {
    switch (key) {
    case SDL_SCANCODE_H: return 36;
    case SDL_SCANCODE_COMMA: return 55;
    case SDL_SCANCODE_PERIOD: return 56;
    case SDL_SCANCODE_LSHIFT: return 59;
    case SDL_SCANCODE_SPACE: return 62;
    case SDL_SCANCODE_RETURN: return 66;
    case SDL_SCANCODE_ESCAPE: return 111;
    case SDL_SCANCODE_HOME: return 122;
    case SDL_SCANCODE_F3: return 133;
    case SDL_SCANCODE_F10: return 140;
    case SDL_SCANCODE_KP_MINUS: return 156;
    case SDL_SCANCODE_KP_PLUS: return 157;
    default: return 0;
    }
}
#endif

void Key(SDL_Scancode key, bool down) {
#ifdef __SWITCH__
    SDL_SendKeyboardKey(down ? SDL_PRESSED : SDL_RELEASED, key);
#elif defined(__ANDROID__)
    if (const int code = AndroidKey(key)) {
        if (down) {
            Java_org_libsdl_app_SDLActivity_onNativeKeyDown(nullptr, nullptr, code);
        } else {
            Java_org_libsdl_app_SDLActivity_onNativeKeyUp(nullptr, nullptr, code);
        }
    }
#else
    (void)key;
    (void)down;
#endif
}

// The key a button presses, or SDL_SCANCODE_UNKNOWN.
SDL_Scancode KeyOf(int button) {
    switch (button) {
    case kX: return SDL_SCANCODE_PERIOD;
    case kY: return SDL_SCANCODE_ESCAPE;
    case kL: return SDL_SCANCODE_H;
    case kR: return SDL_SCANCODE_COMMA;
    case kZL: return SDL_SCANCODE_LSHIFT;
    case kZR: return SDL_SCANCODE_HOME;
    case kPlus: return SDL_SCANCODE_F10;
    case kMinus: return SDL_SCANCODE_RETURN;
    case kUp: return SDL_SCANCODE_F3;
    case kDown: return SDL_SCANCODE_SPACE;
    case kLeft: return SDL_SCANCODE_KP_MINUS;
    case kRight: return SDL_SCANCODE_KP_PLUS;
    default: return SDL_SCANCODE_UNKNOWN;
    }
}

#ifdef __ANDROID__
// The open controller whose joystick is `which`, or null.
SDL_GameController* Find(SDL_JoystickID which) {
    for (SDL_GameController* c : g.controllers) {
        if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)) == which) return c;
    }
    return nullptr;
}

void Use(SDL_GameController* c) {
    g.controller = c;
    g.joystick = c != nullptr ? SDL_GameControllerGetJoystick(c) : nullptr;
}

// The joystick at `index` opened as a controller, if SDL knows its layout and
// it has face buttons. A phone may have more than one, a keyboard SDL takes
// for one among them; a sensor that only sends a D-pad's presses is not one.
void OpenController(int index) {
    if (!SDL_IsGameController(index) || Find(SDL_JoystickGetDeviceInstanceID(index)) != nullptr) return;
    SDL_GameController* c = SDL_GameControllerOpen(index);
    if (c == nullptr) return;
    if (!SDL_GameControllerHasButton(c, SDL_CONTROLLER_BUTTON_A)) {
        SDL_GameControllerClose(c);
        return;
    }
    g.controllers.push_back(c);
    if (g.controller == nullptr) Use(c);
    SDL_Log("[Pad] controller: %s", SDL_GameControllerName(c));
}
#endif

// Android's controllers come and go; the Switch's is there from the start.
void Open() {
    if (g.opened) return;
    g.opened = true;
#ifdef __ANDROID__
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) return;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) OpenController(i);
#else
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK) != 0 || SDL_NumJoysticks() < 1) return;
    g.joystick = SDL_JoystickOpen(0);
#endif
}

// A stick's axis, -1 to 1: the left stick's are 0 and 1, the right's 2 and 3.
float Axis(int axis) {
#ifdef __ANDROID__
    static constexpr SDL_GameControllerAxis kAxes[] = {SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY,
                                                       SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY};
    return SDL_GameControllerGetAxis(g.controller, kAxes[axis]) / 32767.0f;
#else
    return SDL_JoystickGetAxis(g.joystick, axis) / 32767.0f;
#endif
}

// A stick's lean, -1 to 1 each way: nothing inside the dead zone, and beyond
// it the square of how far, so that a small push moves finely.
void Lean(int axis_x, int axis_y, float& x, float& y) {
    x = 0.0f;
    y = 0.0f;
    if (g.joystick == nullptr) return;
    const float ax = Axis(axis_x);
    const float ay = Axis(axis_y);
    const float length = std::hypot(ax, ay);
    if (length <= kDeadZone) return;
    const float reach = std::min(1.0f, (length - kDeadZone) / (1.0f - kDeadZone));
    const float scale = reach * reach / length;
    x = std::clamp(ax * scale, -1.0f, 1.0f);
    y = std::clamp(ay * scale, -1.0f, 1.0f);
}

// A button of the controls (Button) going down or up.
void Press(int button, bool down) {
    if (button == kA || button == kB) {
        const Uint8 mouse = button == kA ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT;
        if (down) {
            Pointer::Press(mouse);
        } else {
            Pointer::Release(mouse);
        }
        return;
    }
    // On a screen with a name to type, - brings up the keyboard; elsewhere it
    // is Enter, which opens the chat line.
    if (button == kMinus && down && TextInput::ShowForFields()) return;
    if (button == kZL) g.zl = down;
    if (button == kZR) g.zr = down;
    const SDL_Scancode key = KeyOf(button);
    if (key == SDL_SCANCODE_UNKNOWN) return;
    // Shift is held as long as ZL is; every other key is pressed and let go
    // as its button goes down.
    if (key == SDL_SCANCODE_LSHIFT) {
        Key(key, down);
    } else if (down) {
        Key(key, true);
        Key(key, false);
    }
}

#ifdef __ANDROID__
// ZL and ZR as their triggers or their buttons have them.
void Triggers() {
    const bool zl = g.zl_pulled || g.zl_pressed;
    const bool zr = g.zr_pulled || g.zr_pressed;
    if (zl != g.zl) Press(kZL, zl);
    if (zr != g.zr) Press(kZR, zr);
}

// The controllers' events: their buttons by SDL's game controller layout,
// their triggers by their pull, and an L2 and R2 that are buttons by the
// joystick buttons they come as. A controller pressed or pushed is the one
// whose sticks count from then on. Their other joystick events are their own
// and go no further.
bool HandleController(const SDL_Event& event) {
    switch (event.type) {
    case SDL_CONTROLLERDEVICEADDED:
        if (g.opened) OpenController(event.cdevice.which);
        return true;
    case SDL_CONTROLLERDEVICEREMOVED: {
        SDL_GameController* c = Find(event.cdevice.which);
        if (c == nullptr) return true;
        g.controllers.erase(std::find(g.controllers.begin(), g.controllers.end(), c));
        SDL_GameControllerClose(c);
        if (c == g.controller) {
            g.zl_pulled = g.zl_pressed = g.zr_pulled = g.zr_pressed = false;
            Triggers();
            Use(g.controllers.empty() ? nullptr : g.controllers.front());
        }
        return true;
    }
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: {
        SDL_GameController* c = Find(event.cbutton.which);
        if (c == nullptr) return false;
        Use(c);
        if (const int button = ButtonOf(event.cbutton.button); button >= 0) {
            Press(button, event.type == SDL_CONTROLLERBUTTONDOWN);
        }
        return true;
    }
    case SDL_CONTROLLERAXISMOTION: {
        SDL_GameController* c = Find(event.caxis.which);
        if (c == nullptr) return false;
        if (event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
            g.zl_pulled = TriggerHeld(event.caxis.value, g.zl_pulled);
            Triggers();
        } else if (event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
            g.zr_pulled = TriggerHeld(event.caxis.value, g.zr_pulled);
            Triggers();
        } else if (std::abs(event.caxis.value / 32767.0f) > kDeadZone) {
            Use(c);
        }
        return true;
    }
    case SDL_JOYBUTTONDOWN:
    case SDL_JOYBUTTONUP: {
        SDL_GameController* c = Find(event.jbutton.which);
        if (c == nullptr) return false;
        const bool down = event.type == SDL_JOYBUTTONDOWN;
        if (event.jbutton.button == kJoystickL2) g.zl_pressed = down;
        if (event.jbutton.button == kJoystickR2) g.zr_pressed = down;
        Triggers();
        return true;
    }
    case SDL_JOYAXISMOTION:
        return Find(event.jaxis.which) != nullptr;
    case SDL_JOYHATMOTION:
        return Find(event.jhat.which) != nullptr;
    default:
        return false;
    }
}
#endif

} // namespace

int ButtonOf(int controller_button) {
    switch (controller_button) {
    case SDL_CONTROLLER_BUTTON_A: return kA;
    case SDL_CONTROLLER_BUTTON_B: return kB;
    case SDL_CONTROLLER_BUTTON_X: return kX;
    case SDL_CONTROLLER_BUTTON_Y: return kY;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return kL;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return kR;
    case SDL_CONTROLLER_BUTTON_START: return kPlus;
    case SDL_CONTROLLER_BUTTON_BACK: return kMinus;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return kUp;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return kDown;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return kLeft;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return kRight;
    default: return -1;
    }
}

bool TriggerHeld(int value, bool was) { return was ? value >= kTriggerOff : value >= kTriggerOn; }

void Enable() { g.enabled = true; }

bool Enabled() { return g.enabled; }

bool Handle(const SDL_Event& event) {
    if (!g.enabled) return false;
#ifdef __ANDROID__
    return HandleController(event);
#else
    if (event.type != SDL_JOYBUTTONDOWN && event.type != SDL_JOYBUTTONUP) return false;
    Press(event.jbutton.button, event.type == SDL_JOYBUTTONDOWN);
    return true;
#endif
}

void Update() {
    if (!g.enabled) return;
    Open();
    const Uint64 now = SDL_GetPerformanceCounter();
    const float dt = g.last == 0 ? 0.0f
        : std::min(0.1f, static_cast<float>(now - g.last) / static_cast<float>(SDL_GetPerformanceFrequency()));
    g.last = now;
    Window* window = MainWindow();
    if (window == nullptr || window->GetSDLWindow() == nullptr) return;
    int w = 0, h = 0;
    SDL_GetWindowSize(window->GetSDLWindow(), &w, &h);
    if (w <= 0 || h <= 0) return;
    // The pointer starts in the middle of the screen, and goes on from wherever
    // a finger or a mouse has since put it.
    if (g.x < 0.0f) {
        g.x = w / 2.0f;
        g.y = h / 2.0f;
        Pointer::Move(g.x, g.y, false);
    }
    int mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    if (static_cast<int>(g.x) != mx || static_cast<int>(g.y) != my) {
        g.x = static_cast<float>(mx);
        g.y = static_cast<float>(my);
    }
    float lx = 0.0f, ly = 0.0f;
    Lean(0, 1, lx, ly);
    if (lx == 0.0f && ly == 0.0f) return;
    const float step = kPointerSpeed * static_cast<float>(h) * dt;
    g.x = std::clamp(g.x + lx * step, 0.0f, static_cast<float>(w - 1));
    g.y = std::clamp(g.y + ly * step, 0.0f, static_cast<float>(h - 1));
    Pointer::Move(g.x, g.y, false);
}

void Scroll(float& x, float& y) {
    x = 0.0f;
    y = 0.0f;
    if (g.enabled && !g.zl) Lean(2, 3, x, y);
}

float Zoom() {
    if (!g.enabled || !g.zl) return 0.0f;
    float x = 0.0f, y = 0.0f;
    Lean(2, 3, x, y);
    return -y;
}

void Rumble() {
    if (g.joystick != nullptr) SDL_JoystickRumble(g.joystick, 0x6000, 0x6000, kRumbleMs);
}

} // namespace HAL::Pad
