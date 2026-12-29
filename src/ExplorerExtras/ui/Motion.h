// Motion.h - shared timing and easing for the UI's entrance animations.
//
// Every animation in the app asks AnimationsEnabled() first. Windows lets the
// user switch animation effects off (Settings > Accessibility > Visual effects
// > Animation effects), and anything that moves or fades must honour that.
#pragma once

#include <windows.h>

namespace ee {

// True unless the user has asked Windows for less motion. Defaults to true on
// the odd system where the setting cannot be read.
inline bool AnimationsEnabled() {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

// Ease-out cubic: quick off the mark, settling gently at the end.
inline float EaseOutCubic(float t) {
    const float clamped = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    const float inverse = 1.0f - clamped;
    return 1.0f - inverse * inverse * inverse;
}

inline float EaseOutQuad(float t) {
    const float clamped = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return 1.0f - (1.0f - clamped) * (1.0f - clamped);
}

}  // namespace ee
