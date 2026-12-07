#include "remote_display_settings_store.h"

#include <algorithm>
#include <fstream>

#include <display_resolution_preferences.h>

#include "common/private_file.h"

namespace crossdesk {
namespace {
constexpr std::uintmax_t kMaxStoreBytes = 8 * 1024 * 1024;
}

bool RemoteDisplaySettingsStore::Load(const std::filesystem::path &path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  resolutions_.clear();
  video_.clear();
  try {
    if (!std::filesystem::exists(path_)) return true;
    if (std::filesystem::file_size(path_) > kMaxStoreBytes) return false;
    std::ifstream input(path_, std::ios::binary);
    const auto json = nlohmann::json::parse(input);
    if (json.at("version") != 1 || !json.at("devices").is_object())
      return false;
    for (const auto &[device, values] : json.at("devices").items()) {
      std::vector<DisplayResolutionPreference> preferences;
      if (!device.empty() && ReadDisplayResolutionPreferences(values, preferences))
        resolutions_.emplace(device, std::move(preferences));
    }
    const auto video = json.find("video_settings");
    if (video != json.end() && video->is_object()) {
      for (const auto &[device, value] : video->items()) {
        if (device.empty() || !value.is_array() ||
            (value.size() != 3 && value.size() != 4) ||
            !std::all_of(value.begin(), value.begin() + 3, [](const auto &v) {
              return v.is_number_integer() && v >= 0 && v <= kVideoFrameRates.back();
            })) continue;
        int target_bitrate_bps = 0;
        if (value.size() == 4) {
          if (!value[3].is_number_integer()) continue;
          const auto bps = value[3].get<std::int64_t>();
          if (!IsValidVideoTargetBitrateBps(bps)) continue;
          target_bitrate_bps = static_cast<int>(bps);
        }
        const VideoSettings settings{value[0].get<int>(), value[1].get<int>(),
                                     value[2].get<int>(), 0, false,
                                     target_bitrate_bps};
        if (ValidVideoSettings(settings)) video_.emplace(device, settings);
      }
    }
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

std::vector<DisplayResolutionPreference>
RemoteDisplaySettingsStore::GetResolutions(const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto found = resolutions_.find(device);
  if (found == resolutions_.end()) return {};
  return found->second;
}

bool RemoteDisplaySettingsStore::RememberResolution(
    const std::string &device, const DisplayResolutionPreference &preference) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference))
    return false;
  std::lock_guard lock(mutex_);
  auto updated = resolutions_;
  auto &preferences = updated[device];
  const auto found = std::find_if(preferences.begin(), preferences.end(),
      [&](const auto &saved) { return saved.display_key == preference.display_key; });
  if (found != preferences.end()) {
    if (found->resolution == preference.resolution &&
        found->pixel_size == preference.pixel_size) return true;
    *found = preference;
  } else {
    if (preferences.size() >= kMaxResolutionDisplays)
      preferences.erase(preferences.begin());
    preferences.push_back(preference);
  }
  if (!Save(updated, video_)) return false;
  resolutions_ = std::move(updated);
  return true;
}

std::optional<VideoSettings> RemoteDisplaySettingsStore::GetVideoSettings(
    const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto it = video_.find(device);
  if (it == video_.end()) return {};
  return it->second;
}

bool RemoteDisplaySettingsStore::RememberVideoSettings(
    const std::string &device, const VideoSettings &settings) {
  if (device.empty() || !ValidVideoSettings(settings)) return false;
  std::lock_guard lock(mutex_);
  const auto it = video_.find(device);
  if (it != video_.end() && it->second.quality == settings.quality &&
      it->second.frame_rate == settings.frame_rate &&
      it->second.preference == settings.preference &&
      it->second.target_bitrate_bps == settings.target_bitrate_bps) return true;
  auto updated = video_;
  updated[device] = {settings.quality, settings.frame_rate, settings.preference,
                     0, false, settings.target_bitrate_bps};
  if (!Save(resolutions_, updated)) return false;
  video_ = std::move(updated);
  return true;
}

bool RemoteDisplaySettingsStore::Save(const Resolutions &resolutions,
                                      const VideoPreferences &video) const {
  if (path_.empty()) return false;
  try {
    nlohmann::json json{{"version", 1}, {"devices", nlohmann::json::object()}};
    for (const auto &[id, saved] : resolutions)
      json["devices"][id] = DisplayResolutionPreferencesJson(saved);
    for (const auto &[id, settings] : video) {
      if (settings.target_bitrate_bps > 0) {
        json["video_settings"][id] = {settings.quality, settings.frame_rate,
                                      settings.preference,
                                      settings.target_bitrate_bps};
      } else {
        json["video_settings"][id] = {settings.quality, settings.frame_rate,
                                      settings.preference};
      }
    }
    const auto text = json.dump(2);
    if (text.size() > kMaxStoreBytes) return false;
    private_file::EnsureDirectory(path_.parent_path());
    private_file::Write(path_, text);
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

} // namespace crossdesk
