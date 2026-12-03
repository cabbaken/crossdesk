/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <ApplicationServices/ApplicationServices.h>

#include <array>

#include "device_controller.h"
#include "mac_fullscreen_shortcut.h"
#include "macos_keyboard_modifier_state.h"

namespace crossdesk {

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer();
  ~PlatformKeyboardCapturer() override;

 public:
  int Hook(OnKeyAction on_key_action, void* user_ptr) override;
  int Unhook() override;
  bool IsHookActive() const override {
    return event_tap_ && CGEventTapIsEnabled(event_tap_);
  }
  bool SupportsTextInput() const override { return true; }
  int SendTextCommand(const std::string& text) override;
  int SendKeyboardCommand(int key_code, bool is_down,
                          uint32_t scan_code = 0,
                          bool extended = false) override;
  bool ConsumeLocalFullscreenKey(CGKeyCode key_code, CGEventRef event,
                                 bool is_down);
  void SnapshotLocalModifiers(CGEventFlags current_flags);
  void SnapshotLocalModifiersFromSystem();
  void HandleTapDisabled(CGEventType type);
  void ReleaseCapturedInput();

 private:
  CFMachPortRef event_tap_ = nullptr;
  CFRunLoopSourceRef run_loop_source_ = nullptr;
  bool injected_caps_lock_down_ = false;
  MacFullscreenShortcut fullscreen_shortcut_;

 public:
  bool caps_lock_flag_ = false;
  bool left_shift_flag_ = false;
  bool right_shift_flag_ = false;
  bool left_control_flag_ = false;
  bool right_control_flag_ = false;
  bool left_option_flag_ = false;
  bool right_option_flag_ = false;
  bool left_command_flag_ = false;
  bool right_command_flag_ = false;
  uint32_t local_modifiers_held_ = 0;
  std::array<bool, 128> local_keys_held_{};
  std::array<int, 128> captured_keys_vk_{};
  int fn_key_code_ = 0x3F;
  MacKeyboardModifierState injected_modifier_state_;
};
}  // namespace crossdesk
#endif
