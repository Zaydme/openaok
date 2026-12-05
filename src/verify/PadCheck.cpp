#include "verify/Harness.h"

#include <SDL2/SDL.h>

#include <cstdio>

#include "hal/Pad.h"

namespace Verify {

namespace {

struct Plays {
    int controller_button;   // SDL's game controller layout
    int button;              // the Switch's, or -1
};

// The game controller's buttons and the Switch's each plays as: by its label,
// the shoulders as L and R, Start as +, Back as -; a stick pressed or the
// guide button as none.
constexpr Plays kPlays[] = {
    {SDL_CONTROLLER_BUTTON_A, HAL::Pad::kA},
    {SDL_CONTROLLER_BUTTON_B, HAL::Pad::kB},
    {SDL_CONTROLLER_BUTTON_X, HAL::Pad::kX},
    {SDL_CONTROLLER_BUTTON_Y, HAL::Pad::kY},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, HAL::Pad::kL},
    {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, HAL::Pad::kR},
    {SDL_CONTROLLER_BUTTON_START, HAL::Pad::kPlus},
    {SDL_CONTROLLER_BUTTON_BACK, HAL::Pad::kMinus},
    {SDL_CONTROLLER_BUTTON_DPAD_UP, HAL::Pad::kUp},
    {SDL_CONTROLLER_BUTTON_DPAD_DOWN, HAL::Pad::kDown},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, HAL::Pad::kLeft},
    {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, HAL::Pad::kRight},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK, -1},
    {SDL_CONTROLLER_BUTTON_RIGHTSTICK, -1},
    {SDL_CONTROLLER_BUTTON_GUIDE, -1},
};

constexpr int kFull = 32767;

} // namespace

// A game controller on Android plays as the Switch's controller: each of its
// buttons is the Switch button the controls' table names, and a trigger is
// held from half way pulled until it is let back below a quarter.
bool CheckPad() {
    const char* verdict = nullptr;
    for (const Plays& p : kPlays) {
        if (HAL::Pad::ButtonOf(p.controller_button) != p.button) {
            verdict = "a controller button plays as another of the Switch's";
            break;
        }
    }
    if (verdict == nullptr) {
        if (HAL::Pad::TriggerHeld(kFull / 4, false) || !HAL::Pad::TriggerHeld(kFull / 2 + 1, false)) {
            verdict = "a trigger is not taken at half way";
        } else if (!HAL::Pad::TriggerHeld(kFull / 3, true) || HAL::Pad::TriggerHeld(kFull / 4 - 1, true)) {
            verdict = "a trigger held is not kept down to a quarter";
        } else if (!HAL::Pad::TriggerHeld(kFull, false) || HAL::Pad::TriggerHeld(0, true)) {
            verdict = "a trigger pulled all the way, or let go, reads wrong";
        }
    }
    std::printf("pad=%s\n", verdict == nullptr ? "ok" : verdict);
    return verdict == nullptr;
}

} // namespace Verify
