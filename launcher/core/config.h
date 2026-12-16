#pragma once

#include <cstdint>
#include <string>

struct LauncherConfig {
    std::string game;
    std::string csgo;
    std::string player;
    std::string recordings;
};

LauncherConfig ParseLauncherConfig(const std::string& text);

// Linux: where startmovie recordings go. "recordings" from hud-launcher.ini (a leading ~/ is the home folder), else
// cs-demo-ui in the Videos folder that userDirs (the text of ~/.config/user-dirs.dirs) names, else in ~/Videos.
std::string LinuxRecordingsFolder(const std::string& configured, const std::string& home, const std::string& userDirs);

constexpr uint64_t kSteamId64Base = 76561197960265728ULL;

enum class FollowMode { Auto, Off, Player };

struct FollowSetting {
    FollowMode mode = FollowMode::Auto;
    uint64_t steamId = 0;
};

bool ParseFollow(const std::string& text, FollowSetting* setting, std::string* error);
std::string FormatFollow(const FollowSetting& setting);
