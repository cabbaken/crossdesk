#include "keyboard_capturer.h"

#include <Carbon/Carbon.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <IOKit/hidsystem/IOLLEvent.h>

#include <cstdint>
#include <string>
#include <unordered_map>

#include "keyboard_converter.h"
#include "../mac_injected_event.h"
#include "rd_log.h"

namespace crossdesk {

static OnKeyAction g_on_key_action = nullptr;
static void* g_user_ptr = nullptr;
static std::unordered_map<int, int> g_unmapped_keycode_to_vk;

static int VkCodeFromUnicode(UniChar ch) {
  if (ch >= 'a' && ch <= 'z') {
    return static_cast<int>(ch - 'a' + 'A');
  }
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<int>(ch);
  }
  if (ch >= '0' && ch <= '9') {
    return static_cast<int>(ch);
  }

  switch (ch) {
    case ' ':
      return 0x20;  // VK_SPACE
    case '-':
    case '_':
      return 0xBD;  // VK_OEM_MINUS
    case '=':
    case '+':
      return 0xBB;  // VK_OEM_PLUS
    case '[':
    case '{':
      return 0xDB;  // VK_OEM_4
    case ']':
    case '}':
      return 0xDD;  // VK_OEM_6
    case '\\':
    case '|':
      return 0xDC;  // VK_OEM_5
    case ';':
    case ':':
      return 0xBA;  // VK_OEM_1
    case '\'':
    case '"':
      return 0xDE;  // VK_OEM_7
    case ',':
    case '<':
      return 0xBC;  // VK_OEM_COMMA
    case '.':
    case '>':
      return 0xBE;  // VK_OEM_PERIOD
    case '/':
    case '?':
      return 0xBF;  // VK_OEM_2
    case '`':
    case '~':
      return 0xC0;  // VK_OEM_3
    default:
      return -1;
  }
}

static int ResolveVkCodeFromMacEvent(CGEventRef event, CGKeyCode key_code,
                                     bool is_key_down) {
  auto key_it = CGKeyCodeToVkCode.find(key_code);
  if (key_it != CGKeyCodeToVkCode.end()) {
    if (is_key_down) {
      g_unmapped_keycode_to_vk.erase(static_cast<int>(key_code));
    }
    return key_it->second;
  }

  int vk_code = -1;
  UniChar chars[4] = {0};
  UniCharCount char_count = 0;
  CGEventKeyboardGetUnicodeString(event, 4, &char_count, chars);
  if (char_count > 0) {
    vk_code = VkCodeFromUnicode(chars[0]);
  }

  if (vk_code < 0) {
    auto fallback_it =
        g_unmapped_keycode_to_vk.find(static_cast<int>(key_code));
    if (fallback_it != g_unmapped_keycode_to_vk.end()) {
      vk_code = fallback_it->second;
    }
  }

  if (vk_code >= 0) {
    if (is_key_down) {
      g_unmapped_keycode_to_vk[static_cast<int>(key_code)] = vk_code;
    } else {
      g_unmapped_keycode_to_vk.erase(static_cast<int>(key_code));
    }
  }

  return vk_code;
}

bool PlatformKeyboardCapturer::ConsumeLocalFullscreenKey(CGKeyCode key_code,
                                                        CGEventRef event,
                                                        bool is_down) {
  return fullscreen_shortcut_.Handle(key_code, event, is_down,
      [this] { return RequestLocalFullscreen(g_user_ptr); });
}

namespace {

constexpr uint32_t kLocalModLeftShift = 1u << 0;
constexpr uint32_t kLocalModRightShift = 1u << 1;
constexpr uint32_t kLocalModLeftControl = 1u << 2;
constexpr uint32_t kLocalModRightControl = 1u << 3;
constexpr uint32_t kLocalModLeftOption = 1u << 4;
constexpr uint32_t kLocalModRightOption = 1u << 5;
constexpr uint32_t kLocalModLeftCommand = 1u << 6;
constexpr uint32_t kLocalModRightCommand = 1u << 7;

struct ModifierGroupSpec {
  CGEventFlags group_mask;
  CGEventFlags left_device_mask;
  CGEventFlags right_device_mask;
  CGKeyCode left_cg_key;
  CGKeyCode right_cg_key;
  int left_vk;
  int right_vk;
  uint32_t left_local_bit;
  uint32_t right_local_bit;
  bool PlatformKeyboardCapturer::*left_flag;
  bool PlatformKeyboardCapturer::*right_flag;
};

constexpr ModifierGroupSpec kModifierGroups[] = {
    {kCGEventFlagMaskShift, NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK,
     kVK_Shift, kVK_RightShift, 0xA0, 0xA1, kLocalModLeftShift,
     kLocalModRightShift, &PlatformKeyboardCapturer::left_shift_flag_,
     &PlatformKeyboardCapturer::right_shift_flag_},
    {kCGEventFlagMaskControl, NX_DEVICELCTLKEYMASK, NX_DEVICERCTLKEYMASK,
     kVK_Control, kVK_RightControl, 0xA2, 0xA3, kLocalModLeftControl,
     kLocalModRightControl, &PlatformKeyboardCapturer::left_control_flag_,
     &PlatformKeyboardCapturer::right_control_flag_},
    {kCGEventFlagMaskAlternate, NX_DEVICELALTKEYMASK, NX_DEVICERALTKEYMASK,
     kVK_Option, kVK_RightOption, 0xA4, 0xA5, kLocalModLeftOption,
     kLocalModRightOption, &PlatformKeyboardCapturer::left_option_flag_,
     &PlatformKeyboardCapturer::right_option_flag_},
    {kCGEventFlagMaskCommand, NX_DEVICELCMDKEYMASK, NX_DEVICERCMDKEYMASK,
     kVK_Command, kVK_RightCommand, 0x5B, 0x5C, kLocalModLeftCommand,
     kLocalModRightCommand, &PlatformKeyboardCapturer::left_command_flag_,
     &PlatformKeyboardCapturer::right_command_flag_},
};

void ResolveModifierSides(const ModifierGroupSpec& group,
                          CGEventFlags current_flags, CGKeyCode key_code,
                          bool current_left, bool current_right, bool& new_left,
                          bool& new_right) {
  if ((current_flags & group.group_mask) == 0) {
    new_left = false;
    new_right = false;
    return;
  }
  const CGEventFlags device_bits =
      current_flags & (group.left_device_mask | group.right_device_mask);
  if (device_bits != 0) {
    new_left = (current_flags & group.left_device_mask) != 0;
    new_right = (current_flags & group.right_device_mask) != 0;
    return;
  }
  // Synthetic CGEvents may omit device-dependent side masks.
  new_left = current_left;
  new_right = current_right;
  if (key_code == group.left_cg_key) {
    // When both sides are held and the group mask stays active, this event
    // releases the left side while the right side remains held.
    new_left = !(current_left && current_right);
  } else if (key_code == group.right_cg_key) {
    new_right = !(current_left && current_right);
  } else if (!current_left && !current_right) {
    new_left = true;
  }
}

bool IsMacModifierKeyCode(CGKeyCode key_code) {
  switch (key_code) {
    case kVK_Shift:
    case kVK_RightShift:
    case kVK_Control:
    case kVK_RightControl:
    case kVK_Option:
    case kVK_RightOption:
    case kVK_Command:
    case kVK_RightCommand:
      return true;
    default:
      return false;
  }
}

}  // namespace

void PlatformKeyboardCapturer::SnapshotLocalModifiers(
    CGEventFlags current_flags) {
  caps_lock_flag_ = (current_flags & kCGEventFlagMaskAlphaShift) != 0;
  local_modifiers_held_ = 0;
  for (const auto& group : kModifierGroups) {
    bool left_down = false;
    bool right_down = false;
    ResolveModifierSides(group, current_flags, 0xFFFF, false, false, left_down,
                         right_down);
    this->*group.left_flag = left_down;
    this->*group.right_flag = right_down;
    if (left_down) local_modifiers_held_ |= group.left_local_bit;
    if (right_down) local_modifiers_held_ |= group.right_local_bit;
  }
}

void PlatformKeyboardCapturer::SnapshotLocalModifiersFromSystem() {
  const CGEventFlags current_flags =
      CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
  caps_lock_flag_ = (current_flags & kCGEventFlagMaskAlphaShift) != 0;
  local_modifiers_held_ = 0;
  local_keys_held_.fill(false);
  captured_keys_vk_.fill(-1);
  for (const auto& group : kModifierGroups) {
    // Query each physical side directly; CGEventSourceFlagsState can omit
    // device-dependent left/right masks.
    bool left_down = CGEventSourceKeyState(
        kCGEventSourceStateCombinedSessionState, group.left_cg_key);
    bool right_down = CGEventSourceKeyState(
        kCGEventSourceStateCombinedSessionState, group.right_cg_key);
    if (!left_down && !right_down && (current_flags & group.group_mask) != 0) {
      ResolveModifierSides(group, current_flags, 0xFFFF, false, false,
                           left_down, right_down);
    }
    this->*group.left_flag = left_down;
    this->*group.right_flag = right_down;
    if (left_down) local_modifiers_held_ |= group.left_local_bit;
    if (right_down) local_modifiers_held_ |= group.right_local_bit;
  }
  for (CGKeyCode code = 0; code < local_keys_held_.size(); ++code) {
    if (IsMacModifierKeyCode(code) || code == kVK_CapsLock ||
        code == kVK_Function) {
      continue;
    }
    local_keys_held_[code] = CGEventSourceKeyState(
        kCGEventSourceStateCombinedSessionState, code);
  }
}

void PlatformKeyboardCapturer::ReleaseCapturedInput() {
  if (g_on_key_action) {
    // Release ordinary keys before modifiers so modified chords unwind cleanly.
    for (size_t code = 0; code < captured_keys_vk_.size(); ++code) {
      if (captured_keys_vk_[code] >= 0) {
        const int vk = captured_keys_vk_[code];
        captured_keys_vk_[code] = -1;
        g_on_key_action(vk, false, 0, false, g_user_ptr);
      }
    }
    for (const auto& group : kModifierGroups) {
      bool& left_flag = this->*group.left_flag;
      bool& right_flag = this->*group.right_flag;
      if (left_flag && (local_modifiers_held_ & group.left_local_bit) == 0) {
        g_on_key_action(group.left_vk, false, 0, false, g_user_ptr);
        left_flag = false;
      }
      if (right_flag && (local_modifiers_held_ & group.right_local_bit) == 0) {
        g_on_key_action(group.right_vk, false, 0, false, g_user_ptr);
        right_flag = false;
      }
    }
  } else {
    captured_keys_vk_.fill(-1);
    for (const auto& group : kModifierGroups) {
      if ((local_modifiers_held_ & group.left_local_bit) == 0) {
        this->*group.left_flag = false;
      }
      if ((local_modifiers_held_ & group.right_local_bit) == 0) {
        this->*group.right_flag = false;
      }
    }
  }
}

void PlatformKeyboardCapturer::HandleTapDisabled(CGEventType type) {
  if (type == kCGEventTapDisabledByTimeout && event_tap_) {
    // Releases may have been missed while the tap was disabled.
    ReleaseCapturedInput();
    SnapshotLocalModifiersFromSystem();
    CGEventTapEnable(event_tap_, true);
  }
}

CGEventRef eventCallback(CGEventTapProxy proxy, CGEventType type,
                         CGEventRef event, void* userInfo) {
  (void)proxy;
  if (type == kCGEventTapDisabledByTimeout ||
      type == kCGEventTapDisabledByUserInput) {
    if (auto* capturer = static_cast<PlatformKeyboardCapturer*>(userInfo)) {
      capturer->HandleTapDisabled(type);
    }
    return event;
  }
  if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) ==
      kCrossDeskInjectedEvent) {
    return event;
  }
  if (!g_on_key_action) {
    return event;
  }

  PlatformKeyboardCapturer* keyboard_capturer = (PlatformKeyboardCapturer*)userInfo;
  if (!keyboard_capturer) {
    LOG_ERROR("keyboard_capturer is nullptr");
    return event;
  }

  if (!keyboard_capturer->IsLocalCaptureActiveNow(g_user_ptr)) {
    // Focus left the stream window before the UI tick stopped capture.
    // Release any remote keys owned by this tap, keep tracking local presses
    // while unfocused in case focus returns before Unhook(), and pass the
    // event straight through to macOS.
    keyboard_capturer->ReleaseCapturedInput();
    if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
      const CGKeyCode key_code = static_cast<CGKeyCode>(
          CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
      if (key_code < keyboard_capturer->local_keys_held_.size()) {
        keyboard_capturer->local_keys_held_[key_code] =
            (type == kCGEventKeyDown);
      }
    } else if (type == kCGEventFlagsChanged) {
      keyboard_capturer->SnapshotLocalModifiers(CGEventGetFlags(event));
    }
    return event;
  }

  if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
    const CGEventFlags current_flags = CGEventGetFlags(event);
    for (const auto& group : kModifierGroups) {
      if ((current_flags & group.group_mask) != 0) continue;
      bool& left_flag = keyboard_capturer->*group.left_flag;
      bool& right_flag = keyboard_capturer->*group.right_flag;
      if (left_flag) {
        left_flag = false;
        if ((keyboard_capturer->local_modifiers_held_ & group.left_local_bit) !=
            0) {
          keyboard_capturer->local_modifiers_held_ &= ~group.left_local_bit;
        } else {
          g_on_key_action(group.left_vk, false, 0, false, g_user_ptr);
        }
      }
      if (right_flag) {
        right_flag = false;
        if ((keyboard_capturer->local_modifiers_held_ &
             group.right_local_bit) != 0) {
          keyboard_capturer->local_modifiers_held_ &= ~group.right_local_bit;
        } else {
          g_on_key_action(group.right_vk, false, 0, false, g_user_ptr);
        }
      }
    }
    const bool is_key_down = (type == kCGEventKeyDown);
    const bool is_repeat =
        is_key_down &&
        CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat) != 0;
    CGKeyCode key_code = static_cast<CGKeyCode>(
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
    if (key_code < keyboard_capturer->local_keys_held_.size()) {
      if (!is_key_down && keyboard_capturer->local_keys_held_[key_code]) {
        keyboard_capturer->local_keys_held_[key_code] = false;
        return event;
      }
      if (is_key_down && !is_repeat) {
        keyboard_capturer->local_keys_held_[key_code] = false;
      }
    }
    if (keyboard_capturer->ConsumeLocalFullscreenKey(key_code, event, is_key_down)) {
      return nullptr;
    }
    int vk_code = ResolveVkCodeFromMacEvent(event, key_code, is_key_down);
    if (vk_code >= 0) {
      if (key_code < keyboard_capturer->captured_keys_vk_.size()) {
        keyboard_capturer->captured_keys_vk_[key_code] =
            is_key_down ? vk_code : -1;
      }
      g_on_key_action(vk_code, is_key_down, 0, false, g_user_ptr);
    }
  } else if (type == kCGEventFlagsChanged) {
    CGKeyCode key_code = static_cast<CGKeyCode>(
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
    CGEventFlags current_flags = CGEventGetFlags(event);

    if (key_code == kVK_CapsLock) {
      const bool caps_lock_state =
          (current_flags & kCGEventFlagMaskAlphaShift) != 0;
      if (caps_lock_state != keyboard_capturer->caps_lock_flag_) {
        keyboard_capturer->caps_lock_flag_ = caps_lock_state;
        // Each lock-state change represents a complete press of Caps Lock.
        g_on_key_action(0x14, true, 0, false, g_user_ptr);
        g_on_key_action(0x14, false, 0, false, g_user_ptr);
      }
      return nullptr;
    }

    bool pass_through_local =
        (key_code == kVK_Function) ||
        (CGKeyCodeToVkCode.find(key_code) == CGKeyCodeToVkCode.end());
    for (const auto& group : kModifierGroups) {
      bool& left_flag = keyboard_capturer->*group.left_flag;
      bool& right_flag = keyboard_capturer->*group.right_flag;
      bool new_left = false;
      bool new_right = false;
      ResolveModifierSides(group, current_flags, key_code, left_flag,
                           right_flag, new_left, new_right);

      if (new_left != left_flag) {
        left_flag = new_left;
        if (!new_left &&
            (keyboard_capturer->local_modifiers_held_ & group.left_local_bit) !=
                0) {
          keyboard_capturer->local_modifiers_held_ &= ~group.left_local_bit;
          if (key_code == group.left_cg_key) {
            pass_through_local = true;
          }
        } else {
          g_on_key_action(group.left_vk, new_left, 0, false, g_user_ptr);
        }
      }

      if (new_right != right_flag) {
        right_flag = new_right;
        if (!new_right && (keyboard_capturer->local_modifiers_held_ &
                           group.right_local_bit) != 0) {
          keyboard_capturer->local_modifiers_held_ &= ~group.right_local_bit;
          if (key_code == group.right_cg_key) {
            pass_through_local = true;
          }
        } else {
          g_on_key_action(group.right_vk, new_right, 0, false, g_user_ptr);
        }
      }
    }

    if (pass_through_local) {
      return event;
    }
  }

  return nullptr;
}

PlatformKeyboardCapturer::PlatformKeyboardCapturer()
    : event_tap_(nullptr), run_loop_source_(nullptr) {
  captured_keys_vk_.fill(-1);
}

PlatformKeyboardCapturer::~PlatformKeyboardCapturer() { Unhook(); }

int PlatformKeyboardCapturer::Hook(OnKeyAction on_key_action, void* user_ptr) {
  if (event_tap_) {
    return 0;
  }

  g_unmapped_keycode_to_vk.clear();
  g_on_key_action = on_key_action;
  g_user_ptr = user_ptr;

  CGEventMask eventMask = (1 << kCGEventKeyDown) | (1 << kCGEventKeyUp) |
                          (1 << kCGEventFlagsChanged);

  event_tap_ = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                kCGEventTapOptionDefault, eventMask,
                                eventCallback, this);

  if (!event_tap_) {
    LOG_ERROR("CGEventTapCreate failed");
    return -1;
  }

  run_loop_source_ =
      CFMachPortCreateRunLoopSource(kCFAllocatorDefault, event_tap_, 0);
  if (!run_loop_source_) {
    LOG_ERROR("CFMachPortCreateRunLoopSource failed");
    CFRelease(event_tap_);
    event_tap_ = nullptr;
    return -1;
  }

  CFRunLoopAddSource(CFRunLoopGetCurrent(), run_loop_source_,
                     kCFRunLoopCommonModes);

  SnapshotLocalModifiersFromSystem();

  CGEventTapEnable(event_tap_, true);
  return 0;
}

int PlatformKeyboardCapturer::Unhook() {
  fullscreen_shortcut_ = {};
  caps_lock_flag_ = false;
  left_shift_flag_ = false;
  right_shift_flag_ = false;
  left_control_flag_ = false;
  right_control_flag_ = false;
  left_option_flag_ = false;
  right_option_flag_ = false;
  left_command_flag_ = false;
  right_command_flag_ = false;
  local_modifiers_held_ = 0;
  local_keys_held_.fill(false);
  captured_keys_vk_.fill(-1);
  g_unmapped_keycode_to_vk.clear();
  g_on_key_action = nullptr;
  g_user_ptr = nullptr;

  if (event_tap_) {
    CGEventTapEnable(event_tap_, false);
  }

  if (run_loop_source_) {
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), run_loop_source_,
                          kCFRunLoopCommonModes);
    CFRelease(run_loop_source_);
    run_loop_source_ = nullptr;
  }

  if (event_tap_) {
    CFRelease(event_tap_);
    event_tap_ = nullptr;
  }

  return 0;
}

inline bool IsFunctionKey(int key_code) {
  switch (key_code) {
    case 0x7A:
    case 0x78:
    case 0x63:
    case 0x76:
    case 0x60:
    case 0x61:
    case 0x62:
    case 0x64:
    case 0x65:
    case 0x6D:
    case 0x67:
    case 0x6F:
      return true;
    default:
      return false;
  }
}

CGEventFlags ToCGEventFlags(const MacKeyboardModifierState& state) {
  const uint32_t injected_flags = state.flags();
  const uint32_t side_flags = state.side_flags();
  CGEventFlags flags = 0;
  if ((injected_flags & kMacInjectedModifierShift) != 0) {
    flags |= kCGEventFlagMaskShift;
  }
  if ((injected_flags & kMacInjectedModifierControl) != 0) {
    flags |= kCGEventFlagMaskControl;
  }
  if ((injected_flags & kMacInjectedModifierOption) != 0) {
    flags |= kCGEventFlagMaskAlternate;
  }
  if ((injected_flags & kMacInjectedModifierCommand) != 0) {
    flags |= kCGEventFlagMaskCommand;
  }
  if ((side_flags & kMacInjectedModifierLeftShift) != 0) {
    flags |= NX_DEVICELSHIFTKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierRightShift) != 0) {
    flags |= NX_DEVICERSHIFTKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierLeftControl) != 0) {
    flags |= NX_DEVICELCTLKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierRightControl) != 0) {
    flags |= NX_DEVICERCTLKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierLeftOption) != 0) {
    flags |= NX_DEVICELALTKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierRightOption) != 0) {
    flags |= NX_DEVICERALTKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierLeftCommand) != 0) {
    flags |= NX_DEVICELCMDKEYMASK;
  }
  if ((side_flags & kMacInjectedModifierRightCommand) != 0) {
    flags |= NX_DEVICERCMDKEYMASK;
  }
  return flags;
}

static bool ToggleMacCapsLockState(bool& caps_locked) {
  io_service_t service = IOServiceGetMatchingService(
      kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass));
  if (!service) {
    return false;
  }
  io_connect_t connect = IO_OBJECT_NULL;
  kern_return_t kr = IOServiceOpen(service, mach_task_self(),
                                   kIOHIDParamConnectType, &connect);
  IOObjectRelease(service);
  if (kr != KERN_SUCCESS || connect == IO_OBJECT_NULL) {
    return false;
  }
  bool locked = false;
  kr = IOHIDGetModifierLockState(connect, kIOHIDCapsLockState, &locked);
  if (kr == KERN_SUCCESS) {
    caps_locked = !locked;
    kr = IOHIDSetModifierLockState(connect, kIOHIDCapsLockState, caps_locked);
  }
  IOServiceClose(connect);
  return kr == KERN_SUCCESS;
}

int PlatformKeyboardCapturer::SendKeyboardCommand(int key_code, bool is_down,
                                                 uint32_t scan_code,
                                                 bool extended) {
  (void)scan_code;
  (void)extended;
  auto key_it = vkCodeToCGKeyCode.find(key_code);
  if (key_it != vkCodeToCGKeyCode.end()) {
    const CGKeyCode cg_key_code = static_cast<CGKeyCode>(key_it->second);
    if (cg_key_code == kVK_CapsLock && is_down == injected_caps_lock_down_) {
      return 0;
    }

    CGEventSourceRef source =
        CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    if (!source) {
      LOG_ERROR("CGEventSourceCreate failed");
      return -1;
    }
    CGEventRef event = CGEventCreateKeyboardEvent(source, cg_key_code, is_down);
    CFRelease(source);
    if (!event) {
      LOG_ERROR("CGEventCreateKeyboardEvent failed");
      return -1;
    }
    if (IsMacModifierKeyCode(cg_key_code)) {
      // macOS expects modifier transitions as FlagsChanged rather than KeyDown/KeyUp;
      // posting KeyDown/KeyUp for Control can leave the HID modifier latched.
      CGEventSetType(event, kCGEventFlagsChanged);
    }

    bool caps_locked =
        (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) &
         kCGEventFlagMaskAlphaShift) != 0;
    if (cg_key_code == kVK_CapsLock) {
      if (is_down && !ToggleMacCapsLockState(caps_locked)) {
        CFRelease(event);
        LOG_ERROR("ToggleMacCapsLockState failed");
        return -1;
      }
      injected_caps_lock_down_ = is_down;
    }

    injected_modifier_state_.Update(key_code, is_down);
    CGEventFlags flags = ToCGEventFlags(injected_modifier_state_);
    if (caps_locked) {
      flags |= kCGEventFlagMaskAlphaShift;
    }
    // Physical arrow events carry both flags. macOS uses them to match the
    // user's Mission Control and Spaces shortcuts in the normal event stream.
    if (cg_key_code == kVK_LeftArrow || cg_key_code == kVK_RightArrow ||
        cg_key_code == kVK_DownArrow || cg_key_code == kVK_UpArrow) {
      flags |= kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn;
    }
    CGEventSetFlags(event, flags);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData,
                               kCrossDeskInjectedEvent);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);

    // F1-F12 keys often require the FN key to be pressed on Mac keyboards, so
    // we simulate the FN key release when an F1-F12 key is released.
    if (IsFunctionKey(cg_key_code) && !is_down) {
      CGEventRef fn_release_event =
          CGEventCreateKeyboardEvent(NULL, fn_key_code_, false);
      if (!fn_release_event) {
        LOG_ERROR("CGEventCreateKeyboardEvent failed for fn release");
        return -1;
      }
      CGEventSetIntegerValueField(fn_release_event, kCGEventSourceUserData,
                                 kCrossDeskInjectedEvent);
      CGEventPost(kCGHIDEventTap, fn_release_event);
      CFRelease(fn_release_event);
    }
  }

  return 0;
}
int PlatformKeyboardCapturer::SendTextCommand(const std::string& text) {
  if (text.empty() || text.size() > kMaxTextInputBytes) return -1;
  CFStringRef string = CFStringCreateWithBytes(
      kCFAllocatorDefault, reinterpret_cast<const UInt8*>(text.data()),
      text.size(), kCFStringEncodingUTF8, false);
  if (!string) return -1;
  const CFIndex length = CFStringGetLength(string);
  std::vector<UniChar> characters(length);
  CFStringGetCharacters(string, CFRangeMake(0, length), characters.data());
  CFRelease(string);
  for (CFIndex index = 0; index < length;) {
    const UniChar character = characters[index];
    if (character == '\n' || character == '\r' || character == '\t') {
      const int key = character == '\t' ? 0x09 : 0x0D;
      SendKeyboardCommand(key, true, 0, false);
      SendKeyboardCommand(key, false, 0, false);
      ++index;
      if (character == '\r' && index < length && characters[index] == '\n') ++index;
      continue;
    }
    // Keep surrogate pairs together. Separate events let apps handle long
    // dictation results without CGEvent's small inline Unicode buffer limit.
    const CFIndex count = CFStringIsSurrogateHighCharacter(character) &&
                                  index + 1 < length ? 2 : 1;
    CGEventRef down = CGEventCreateKeyboardEvent(nullptr, 0, true);
    CGEventRef up = CGEventCreateKeyboardEvent(nullptr, 0, false);
    if (!down || !up) {
      if (down) CFRelease(down);
      if (up) CFRelease(up);
      return -1;
    }
    for (CGEventRef event : {down, up}) {
      CGEventSetFlags(event, 0);
      CGEventKeyboardSetUnicodeString(event, count, characters.data() + index);
      CGEventSetIntegerValueField(event, kCGEventSourceUserData,
                                 kCrossDeskInjectedEvent);
      CGEventPost(kCGHIDEventTap, event);
      CFRelease(event);
    }
    index += count;
  }
  return 0;
}

}  // namespace crossdesk
