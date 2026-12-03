#include <ApplicationServices/ApplicationServices.h>

#include <iostream>
#include <utility>
#include <vector>

namespace {

bool tap_enabled = false;

CFMachPortRef CreateTestTap(CGEventTapLocation, CGEventTapPlacement,
                           CGEventTapOptions, CGEventMask, CGEventTapCallBack,
                           void*) {
  // Use a Mach port and run-loop source without installing a keyboard tap.
  return CFMachPortCreate(nullptr, [](CFMachPortRef, void*, CFIndex, void*) {},
                          nullptr, nullptr);
}

void EnableTestTap(CFMachPortRef, bool enabled) { tap_enabled = enabled; }
bool TestTapIsEnabled(CFMachPortRef tap) { return tap && tap_enabled; }

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

}  // namespace

#define CGEventTapCreate CreateTestTap
#define CGEventTapEnable EnableTestTap
#define CGEventTapIsEnabled TestTapIsEnabled
#define _RD_LOG_H_
#define LOG_ERROR(...) ((void)0)
#include "../src/platform/macos/input/keyboard/keyboard_capturer.cpp"

int main() {
  crossdesk::PlatformKeyboardCapturer capturer;
  crossdesk::KeyboardCapturer& capture = capturer;
  bool ok = Expect(!capture.IsHookActive(), "An uninstalled tap is inactive");
  std::vector<std::pair<int, bool>> released;
  auto record = [](int key, bool down, uint32_t, bool, void* ctx) {
    static_cast<std::vector<std::pair<int, bool>>*>(ctx)->emplace_back(key,
                                                                       down);
  };
  if (!Expect(capture.Hook(record, &released) == 0, "Failed to install test tap"))
    return 1;
  ok &= Expect(capture.IsHookActive(), "An enabled tap is active");

  capturer.left_control_flag_ = true;
  capturer.captured_keys_vk_[kVK_ANSI_C] = 0x43;
  tap_enabled = false;
  ok &= Expect(!capture.IsHookActive(),
               "A tap disabled by the operating system is inactive");

  crossdesk::eventCallback(nullptr, kCGEventTapDisabledByTimeout, nullptr,
                           &capturer);
  ok &= Expect(capture.IsHookActive(),
               "A tap disabled by timeout is re-enabled by the callback");
  const std::vector<std::pair<int, bool>> expected_releases{{0x43, false},
                                                            {0xA2, false}};
  ok &= Expect(released == expected_releases,
               "A tap disabled by timeout releases captured keys before modifiers");

  tap_enabled = false;
  crossdesk::eventCallback(nullptr, kCGEventTapDisabledByUserInput, nullptr,
                           &capturer);
  ok &= Expect(!capture.IsHookActive(),
               "A tap disabled by user input remains inactive");

  capture.Unhook();
  ok &= Expect(!capture.IsHookActive(), "A removed tap is inactive");
  if (ok) std::cout << "macOS keyboard tap state: PASS\n";
  return ok ? 0 : 1;
}
