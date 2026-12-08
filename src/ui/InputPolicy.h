#pragma once

namespace tx {

// Windows sends WM_KEYDOWN for every key, but only a subset also produces a
// matching WM_CHAR. suppressChar exists to swallow that paired WM_CHAR when
// the key was already handled in WM_KEYDOWN (Enter / Backspace / Escape set it
// so the terminal does not also echo a control character).
//
// The bug: arrow keys, Home/End, function keys and modifier keys (Shift/Ctrl/
// Alt) do NOT generate a WM_CHAR. Setting suppressChar for them leaves the flag
// armed with no character to consume, so the NEXT typed character — usually
// the first password letter — is silently swallowed. That makes SSH password
// entry look like it "does nothing" and produces endless auth-failure prompts.
//
// This pure function answers: after WM_KEYDOWN for virtual key `vk`, should we
// arm suppressChar? Only keys that themselves emit a WM_CHAR when translated
// must be suppressed. Keep it framework-free so it can be unit tested.

inline bool consumesPairedChar(unsigned int vk) {
    // VK_RETURN (0x0D), VK_BACK (0x08), VK_ESCAPE (0x1B) and VK_TAB (0x09)
    // all translate into a WM_CHAR control character. We handle them in
    // WM_KEYDOWN, so suppress the paired WM_CHAR. Arrow/Home/End/Fn/modifier
    // keys translate into no WM_CHAR at all.
    return vk == 0x0D || vk == 0x08 || vk == 0x1B || vk == 0x09;
}

// True for keys that are meaningful while collecting an in-terminal password.
// Everything else in the password prompt is ignored without arming suppressChar.
inline bool isPasswordControlKey(unsigned int vk) {
    return vk == 0x0D /* Enter */ ||
           vk == 0x08 /* Backspace */ ||
           vk == 0x1B /* Escape */;
}

// Whether a WM_KEYDOWN value represents a printable character that will arrive
// as a separate WM_CHAR. Range check avoids treating control codes as text.
inline bool isPrintableKey(unsigned int vk) {
    return vk >= 0x20 && vk != 0x7F;
}

} // namespace tx
