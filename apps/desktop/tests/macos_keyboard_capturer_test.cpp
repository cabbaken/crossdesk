#include <Carbon/Carbon.h>

#include <iostream>
#include <utility>
#include <vector>

// Exercise the system event callback directly with unposted CoreGraphics events.
#define _RD_LOG_H_
#define LOG_ERROR(...) ((void)0)
#include "../src/platform/macos/input/keyboard/keyboard_capturer.cpp"

namespace {

using KeyEvents = std::vector<std::pair<int, bool>>;

void RecordKey(int key, bool down, uint32_t, bool, void* data) {
  static_cast<KeyEvents*>(data)->emplace_back(key, down);
}

bool ExpectFlagsChanged(const char* name,
                        crossdesk::PlatformKeyboardCapturer& capturer,
                        KeyEvents& forwarded, CGKeyCode key, CGEventFlags flags,
                        const KeyEvents& expected,
                        bool expect_local = false) {
  forwarded.clear();
  CGEventRef event = CGEventCreateKeyboardEvent(nullptr, key, true);
  if (!event) {
    std::cerr << name << ": failed to create keyboard event\n";
    return false;
  }
  CGEventSetType(event, kCGEventFlagsChanged);
  CGEventSetFlags(event, flags);
  const auto result =
      crossdesk::eventCallback(nullptr, CGEventGetType(event), event, &capturer);
  const bool disposition_matches = result == (expect_local ? event : nullptr);
  CFRelease(event);

  if (!disposition_matches) {
    std::cerr << name << ": expected event to be "
              << (expect_local ? "passed through locally" : "consumed") << '\n';
    return false;
  }
  if (forwarded == expected) return true;

  std::cerr << name << ": expected " << expected.size() << " key events, got";
  for (const auto& [code, down] : forwarded) {
    std::cerr << " 0x" << std::hex << code << (down ? " down" : " up");
  }
  std::cerr << '\n';
  return false;
}

}  // namespace

int main() {
  KeyEvents forwarded;
  crossdesk::PlatformKeyboardCapturer capturer;
  crossdesk::g_on_key_action = RecordKey;
  crossdesk::g_user_ptr = &forwarded;

  const KeyEvents caps_lock_press{{0x14, true}, {0x14, false}};
  bool ok = true;
  ok &= ExpectFlagsChanged("Fn down", capturer, forwarded, kVK_Function,
                           kCGEventFlagMaskSecondaryFn, {}, true);
  ok &= ExpectFlagsChanged("Fn up", capturer, forwarded, kVK_Function, 0, {},
                           true);
  ok &= ExpectFlagsChanged("Caps Lock on", capturer, forwarded, kVK_CapsLock,
                           kCGEventFlagMaskAlphaShift, caps_lock_press);
  ok &= ExpectFlagsChanged("Repeated Caps Lock state", capturer, forwarded,
                           kVK_CapsLock, kCGEventFlagMaskAlphaShift, {});
  ok &= ExpectFlagsChanged("Shift down", capturer, forwarded, kVK_Shift,
                           kCGEventFlagMaskAlphaShift | kCGEventFlagMaskShift,
                           {{0xA0, true}});
  ok &= ExpectFlagsChanged("Caps Lock off with Shift held", capturer, forwarded,
                           kVK_CapsLock, kCGEventFlagMaskShift, caps_lock_press);
  ok &= ExpectFlagsChanged("Shift up", capturer, forwarded, kVK_Shift, 0,
                           {{0xA0, false}});

  // A modifier held before Hook() must pass its release through to macOS so
  // Control does not stay stuck locally.
  capturer.SnapshotLocalModifiers(kCGEventFlagMaskControl |
                                  NX_DEVICELCTLKEYMASK);
  ok &= ExpectFlagsChanged("Pre-hook Control up passes locally", capturer,
                           forwarded, kVK_Control, 0, {}, true);

  // Left and Right Control pressed together must track sides independently.
  ok &= ExpectFlagsChanged("Left Control down", capturer, forwarded,
                           kVK_Control,
                           kCGEventFlagMaskControl | NX_DEVICELCTLKEYMASK,
                           {{0xA2, true}});
  ok &= ExpectFlagsChanged(
      "Right Control down while Left held", capturer, forwarded,
      kVK_RightControl,
      kCGEventFlagMaskControl | NX_DEVICELCTLKEYMASK | NX_DEVICERCTLKEYMASK,
      {{0xA3, true}});
  ok &= ExpectFlagsChanged("Left Control up while Right held", capturer,
                           forwarded, kVK_Control,
                           kCGEventFlagMaskControl | NX_DEVICERCTLKEYMASK,
                           {{0xA2, false}});
  ok &= ExpectFlagsChanged("Right Control up", capturer, forwarded,
                           kVK_RightControl, 0, {{0xA3, false}});

  // If Control state drifted out of sync and Shift changes, emit each
  // modifier's own VK rather than reusing Shift's VK for Control.
  capturer.left_control_flag_ = true;
  ok &= ExpectFlagsChanged("Drifted Control cleared during Shift down",
                           capturer, forwarded, kVK_Shift,
                           kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK,
                           {{0xA0, true}, {0xA2, false}});
  ok &= ExpectFlagsChanged("Shift up after drift recovery", capturer, forwarded,
                           kVK_Shift, 0, {{0xA0, false}});

  // Synthetic CGEvents without device side masks must still release Left
  // Control while Right Control remains held.
  ok &= ExpectFlagsChanged("Synthetic Left Control down", capturer, forwarded,
                           kVK_Control, kCGEventFlagMaskControl,
                           {{0xA2, true}});
  ok &= ExpectFlagsChanged("Synthetic Right Control down while Left held",
                           capturer, forwarded, kVK_RightControl,
                           kCGEventFlagMaskControl, {{0xA3, true}});
  ok &= ExpectFlagsChanged("Synthetic Left Control up while Right held",
                           capturer, forwarded, kVK_Control,
                           kCGEventFlagMaskControl, {{0xA2, false}});
  ok &= ExpectFlagsChanged("Synthetic Right Control up", capturer, forwarded,
                           kVK_RightControl, 0, {{0xA3, false}});

  // A pre-hook modifier that cleared before another key's FlagsChanged must
  // not leak the unrelated Shift event locally.
  capturer.SnapshotLocalModifiers(kCGEventFlagMaskControl |
                                  NX_DEVICELCTLKEYMASK);
  ok &= ExpectFlagsChanged("Unrelated Shift down stays consumed on pre-hook clear",
                           capturer, forwarded, kVK_Shift,
                           kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK,
                           {{0xA0, true}}, false);
  ok &= ExpectFlagsChanged("Shift up after pre-hook clear", capturer, forwarded,
                           kVK_Shift, 0, {{0xA0, false}});

  // If any modifier's FlagsChanged release was missed, the next regular key
  // event with cleared modifier flags must release the stale modifier first.
  auto expect_key = [&](const char* name, CGKeyCode key, bool down,
                        CGEventFlags flags, const KeyEvents& expected,
                        bool expect_local = false) {
    forwarded.clear();
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, key, down);
    if (!event) return false;
    CGEventSetFlags(event, flags);
    const auto result = crossdesk::eventCallback(nullptr, CGEventGetType(event),
                                                 event, &capturer);
    const bool disposition_matches = result == (expect_local ? event : nullptr);
    CFRelease(event);
    if (!disposition_matches || forwarded != expected) {
      std::cerr << name << ": mismatch\n";
      return false;
    }
    return true;
  };

  ok &= ExpectFlagsChanged("Option down before drift", capturer, forwarded,
                           kVK_Option,
                           kCGEventFlagMaskAlternate | NX_DEVICELALTKEYMASK,
                           {{0xA4, true}});
  ok &= ExpectFlagsChanged("Command down before drift", capturer, forwarded,
                           kVK_Command,
                           kCGEventFlagMaskAlternate | NX_DEVICELALTKEYMASK |
                               kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK,
                           {{0x5B, true}});
  ok &= expect_key("Regular key reconciles stale Option/Command", kVK_ANSI_A,
                   true, 0, {{0xA4, false}, {0x5B, false}, {0x41, true}});
  ok &= expect_key("Regular key up", kVK_ANSI_A, false, 0, {{0x41, false}});

  // A non-modifier held before Hook() must pass its release through to macOS.
  capturer.local_keys_held_[kVK_ANSI_A] = true;
  ok &= expect_key("Pre-hook non-modifier key-up passes locally", kVK_ANSI_A,
                   false, 0, {}, true);

  // When focus leaves the stream window before Unhook(), pass events through
  // to macOS and release captured ordinary keys before modifiers.
  struct FocusCtx {
    bool active = true;
    KeyEvents events;
  } focus_ctx;
  capturer.SetLocalCaptureActiveCallback(
      [](void* ctx) { return static_cast<FocusCtx*>(ctx)->active; });
  crossdesk::g_on_key_action = [](int key, bool down, uint32_t, bool,
                                  void* ctx) {
    static_cast<FocusCtx*>(ctx)->events.emplace_back(key, down);
  };
  crossdesk::g_user_ptr = &focus_ctx;
  ok &= ExpectFlagsChanged("Shift down before focus loss", capturer,
                           focus_ctx.events, kVK_Shift,
                           kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK,
                           {{0xA0, true}});
  focus_ctx.events.clear();
  {
    CGEventRef down_a = CGEventCreateKeyboardEvent(nullptr, kVK_ANSI_A, true);
    CGEventSetFlags(down_a, kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK);
    ok &= crossdesk::eventCallback(nullptr, kCGEventKeyDown, down_a,
                                   &capturer) == nullptr;
    CFRelease(down_a);
  }
  focus_ctx.active = false;
  focus_ctx.events.clear();
  {
    CGEventRef up_shift = CGEventCreateKeyboardEvent(nullptr, kVK_Shift, false);
    CGEventSetType(up_shift, kCGEventFlagsChanged);
    CGEventSetFlags(up_shift, 0);
    const auto res = crossdesk::eventCallback(nullptr, kCGEventFlagsChanged,
                                              up_shift, &capturer);
    CFRelease(up_shift);
    const KeyEvents expected_release{{0x41, false}, {0xA0, false}};
    if (res != up_shift || focus_ctx.events != expected_release) {
      std::cerr
          << "Focus loss must pass through and release key before modifier\n";
      ok = false;
    }
  }
  crossdesk::g_on_key_action = RecordKey;
  crossdesk::g_user_ptr = &forwarded;
  capturer.SetLocalCaptureActiveCallback(nullptr);

  if (ok) std::cout << "macOS keyboard capture: PASS\n";
  return ok ? 0 : 1;
}
