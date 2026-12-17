#include "config.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "text.h"

namespace {

const struct {
    const char* word;
    FollowMode mode;
} kFollowWords[] = {{"auto", FollowMode::Auto}, {"off", FollowMode::Off}, {"none", FollowMode::Off}};

}  // namespace

LauncherConfig ParseLauncherConfig(const std::string& text) {
    LauncherConfig config;
    std::istringstream stream(text);
    std::string line;
    bool isFirst = true;
    while (std::getline(stream, line)) {
        if (isFirst && line.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            line = line.substr(3);
        }
        isFirst = false;
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        std::string key = Lower(Trim(line.substr(0, equals)));
        std::string value = Trim(line.substr(equals + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        if (key == "game") {
            config.game = value;
        } else if (key == "csgo") {
            config.csgo = value;
        } else if (key == "player") {
            config.player = value;
        } else if (key == "recordings") {
            config.recordings = value;
        } else if (key == "steam_options") {
            config.steamOptions = value;
        }
    }
    return config;
}

bool ParseFollow(const std::string& text, FollowSetting* setting, std::string* error) {
    std::string value = Lower(text);
    if (value.empty()) {
        *setting = {FollowMode::Auto, 0};
        return true;
    }
    for (const auto& word : kFollowWords) {
        if (value == word.word) {
            *setting = {word.mode, 0};
            return true;
        }
    }
    bool isDigits = value.size() == 17 &&
                    std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    uint64_t steamId = isDigits ? std::stoull(value) : 0;
    if (!isDigits || steamId <= kSteamId64Base) {
        *error = "must be auto, off or a SteamID64 (17 digits), not \"" + text + "\"";
        return false;
    }
    *setting = {FollowMode::Player, steamId};
    return true;
}

std::string FormatFollow(const FollowSetting& setting) {
    if (setting.mode == FollowMode::Player) {
        return std::to_string(setting.steamId);
    }
    for (const auto& word : kFollowWords) {
        if (word.mode == setting.mode) {
            return word.word;
        }
    }
    return "";
}

std::string LinuxRecordingsFolder(const std::string& configured, const std::string& home, const std::string& userDirs) {
    if (configured.rfind("~/", 0) == 0) {
        return home + configured.substr(1);
    }
    if (!configured.empty()) {
        return configured;
    }
    std::string videos = home + "/Videos";
    size_t at = userDirs.find("XDG_VIDEOS_DIR=\"");
    if (at != std::string::npos) {
        at += 16;
        size_t end = userDirs.find('"', at);
        std::string value = userDirs.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (value.rfind("$HOME", 0) == 0) {
            value = home + value.substr(5);
        }
        if (!value.empty() && value[0] == '/') {
            videos = value;
        }
    }
    return videos + "/cs-demo-ui";
}

std::vector<std::string> WithSteamLaunchOptions(const std::string& options, const std::vector<std::string>& command) {
    std::string script = Trim(options);
    if (script.empty()) {
        return command;
    }
    constexpr const char kCommand[] = "%command%";
    size_t at = script.find(kCommand);
    if (at == std::string::npos) {
        script = "\"$@\" " + script;
    }
    for (; at != std::string::npos; at = script.find(kCommand, at)) {
        script.replace(at, sizeof(kCommand) - 1, "\"$@\"");
    }
    std::vector<std::string> wrapped = {"/bin/sh", "-c", script, "sh"};
    wrapped.insert(wrapped.end(), command.begin(), command.end());
    return wrapped;
}
