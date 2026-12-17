// hud-launcher on Linux: plays a CS2 demo in native Linux CS2 with the HUD, as hud-launcher.exe does on Windows. The
// cs-demo-ui window runs it with --events.
//
// For one session it installs the plugin (game/csgo/cs_demo_ui/bin/linuxsteamrt64/libserver.so), the Vulkan layer that
// draws the HUD (game/csgo/cs_demo_ui/vulkan/) and one search path line in game/csgo/gameinfo.gi, starts CS2 through
// the Steam Linux Runtime with the layer enabled, and removes everything when CS2 closes. A journal written first lets
// the next start or --restore clean up after a crash.

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "command_line.h"
#include "config.h"
#include "demo_kind.h"
#include "events.h"
#include "gameinfo_session.h"
#include "history_cache.h"
#include "hud_contract.h"
#include "hud_history_file.h"
#include "hud_shot_index.h"
#include "journal.h"
#include "player.h"
#include "status.h"
#include "summary.h"
#include "text.h"
#include "vdf.h"
#include "win_files.h"

#ifndef HUD_VERSION
#define HUD_VERSION "dev"
#endif

extern char** environ;

namespace {

constexpr const char* kCs2AppId = "730";
constexpr const char* kLayerName = "VK_LAYER_cs_demo_ui_overlay";
constexpr const char* kLayerEnable = "ENABLE_CS_DEMO_UI_OVERLAY";
constexpr const char* kLayerDisable = "DISABLE_CS_DEMO_UI_OVERLAY";
constexpr const char* kLayerLibrary = "libcsdm_vulkan_layer.so";
constexpr const char* kPluginLibrary = "libserver.so";
constexpr const char* kHistoryTool = "hud-history";
constexpr int kHistoryNoRepairCode = 3;
constexpr size_t kHistoryFilesKept = 5;
constexpr const char* kNoWholeDemo = "After a seek, the graph starts empty.";

std::atomic<bool> stopRequested{false};
// For the cs-demo-ui window: each line tagged with its kind (events.h), commands on stdin.
bool isEvents = false;

void SayAs(const char* kind, const std::string& text) {
    if (isEvents) {
        printf("%s", EventLines(kind, text).c_str());
    } else {
        printf("%s\n", text.c_str());
    }
    fflush(stdout);
}

void Say(const std::string& text) { SayAs(kEventStep, text); }

void SayToWindow(const char* kind, const std::string& text) {
    if (isEvents) {
        SayAs(kind, text);
    }
}

void SayError(const std::string& text) {
    if (isEvents) {
        SayAs(kEventRefused, "Error: " + text);
        return;
    }
    fprintf(stderr, "Error: %s\n", text.c_str());
    fflush(stderr);
}

// The window's commands: stop. Questions (yes, no) aren't asked on Linux. read(), not stdio: a thread blocked in
// getchar() holds stdin's lock, and exit() would wait for it forever.
void ReadCommands() {
    std::string line;
    char c;
    ssize_t got;
    while ((got = read(0, &c, 1)) != 0) {
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        if (c != '\n') {
            line += c;
            continue;
        }
        if (line == kCommandStop) {
            stopRequested = true;
        }
        line.clear();
    }
}

std::string Env(const char* name) {
    const char* value = getenv(name);
    return value != nullptr ? value : "";
}

bool IsFile(const std::string& path) {
    struct stat info;
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

bool IsDirectory(const std::string& path) {
    struct stat info;
    return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool ReadFile(const std::string& path, std::string* bytes) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream text;
    text << file.rdbuf();
    *bytes = text.str();
    return true;
}

bool WriteFile(const std::string& path, const std::string& bytes, std::string* error) {
    return WriteFileAtomic(Widen(path), Widen(path + ".tmp"), bytes, error);
}

bool MakeFolders(const std::string& path, std::string* error) { return CreateFolderTree(Widen(path), error); }

bool CopyFile(const std::string& from, const std::string& to, std::string* error) {
    std::string bytes;
    if (!ReadFile(from, &bytes)) {
        *error = "can't read " + from;
        return false;
    }
    if (!WriteFile(to, bytes, error)) {
        return false;
    }
    chmod(to.c_str(), 0755);
    return true;
}

// Removes a folder and what it holds, without following links inside it.
bool RemoveTree(const std::string& path) {
    struct stat info;
    if (lstat(path.c_str(), &info) != 0) {
        return errno == ENOENT;
    }
    if (!S_ISDIR(info.st_mode)) {
        return unlink(path.c_str()) == 0;
    }
    DIR* folder = opendir(path.c_str());
    if (folder == nullptr) {
        return false;
    }
    bool ok = true;
    while (dirent* entry = readdir(folder)) {
        std::string name = entry->d_name;
        if (name != "." && name != "..") {
            ok = RemoveTree(path + "/" + name) && ok;
        }
    }
    closedir(folder);
    return rmdir(path.c_str()) == 0 && ok;
}

std::vector<std::string> ListFolder(const std::string& path) {
    std::vector<std::string> names;
    DIR* folder = opendir(path.c_str());
    if (folder == nullptr) {
        return names;
    }
    while (dirent* entry = readdir(folder)) {
        std::string name = entry->d_name;
        if (name != "." && name != "..") {
            names.push_back(name);
        }
    }
    closedir(folder);
    std::sort(names.begin(), names.end());
    return names;
}

std::string ExecutableFolder() {
    char path[4096];
    ssize_t length = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (length <= 0) {
        return ".";
    }
    path[length] = '\0';
    std::string full = path;
    return full.substr(0, full.find_last_of('/'));
}

std::string FullPathOf(const std::string& path) { return Narrow(FullPath(Widen(path))); }

std::string DataFolder() { return Narrow(HudDataFolder()); }

std::string ConfigFolder() {
    std::string config = Env("XDG_CONFIG_HOME");
    if (config.empty()) {
        config = Env("HOME") + "/.config";
    }
    return config + "/" + kHudDataFolder;
}

// Names of the running processes, as /proc/<pid>/comm gives them.
std::vector<std::pair<pid_t, std::string>> Processes() {
    std::vector<std::pair<pid_t, std::string>> processes;
    for (const std::string& entry : ListFolder("/proc")) {
        if (entry.empty() || !std::all_of(entry.begin(), entry.end(), ::isdigit)) {
            continue;
        }
        std::string name;
        if (ReadFile("/proc/" + entry + "/comm", &name)) {
            processes.push_back({(pid_t)atoi(entry.c_str()), Trim(name)});
        }
    }
    return processes;
}

bool IsRunning(const std::string& name) {
    for (const auto& process : Processes()) {
        if (process.second == name) {
            return true;
        }
    }
    return false;
}

// --- Steam and CS2 ----------------------------------------------------------------------------------------------

std::vector<std::string> SteamFolders() {
    std::string home = Env("HOME");
    std::vector<std::string> candidates = {
        home + "/.steam/steam",
        home + "/.local/share/Steam",
        home + "/.var/app/com.valvesoftware.Steam/.local/share/Steam",
        home + "/snap/steam/common/.local/share/Steam",
    };
    std::vector<std::string> found;
    for (const std::string& candidate : candidates) {
        if (!IsFile(candidate + "/steamapps/libraryfolders.vdf")) {
            continue;
        }
        char resolved[4096];
        std::string real = realpath(candidate.c_str(), resolved) != nullptr ? resolved : candidate;
        if (std::find(found.begin(), found.end(), real) == found.end()) {
            found.push_back(real);
        }
    }
    return found;
}

std::vector<std::string> SteamLibraries() {
    std::vector<std::string> libraries;
    for (const std::string& steam : SteamFolders()) {
        std::string text, error;
        VdfNode root;
        if (!ReadFile(steam + "/steamapps/libraryfolders.vdf", &text) || !ParseVdf(text, &root, &error)) {
            continue;
        }
        for (const std::string& library : FindSteamLibraries(root, kCs2AppId)) {
            if (std::find(libraries.begin(), libraries.end(), library) == libraries.end()) {
                libraries.push_back(library);
            }
        }
    }
    return libraries;
}

struct GamePaths {
    std::string root;      // .../Counter-Strike Global Offensive
    std::string gameinfo;  // root/game/csgo/gameinfo.gi
    std::string session;   // root/game/csgo/cs_demo_ui
    std::string plugin;
    std::string layerFolder;
    std::string layer;
    std::string manifestFolder;
    std::string script;  // root/game/cs2.sh
    std::string log;
    std::string layerLog;
};

GamePaths MakeGamePaths(const std::string& root) {
    GamePaths paths;
    paths.root = root;
    paths.gameinfo = root + "/game/csgo/gameinfo.gi";
    paths.session = root + "/game/csgo/" + kSessionFolder;
    paths.plugin = paths.session + "/bin/linuxsteamrt64/" + kPluginLibrary;
    paths.layerFolder = paths.session + "/vulkan";
    paths.layer = paths.layerFolder + "/" + kLayerLibrary;
    paths.manifestFolder = paths.layerFolder + "/implicit_layer.d";
    paths.script = root + "/game/cs2.sh";
    paths.log = root + "/game/bin/linuxsteamrt64/" + kHudLogFile;
    paths.layerLog = root + "/game/bin/linuxsteamrt64/csdm-vulkan.log";
    return paths;
}

bool FindCs2(const std::string& configured, GamePaths* paths) {
    if (!configured.empty()) {
        std::string root = FullPathOf(configured);
        if (!IsFile(root + "/game/cs2.sh")) {
            SayError("no CS2 in " + root + " (game/cs2.sh is missing).");
            return false;
        }
        *paths = MakeGamePaths(root);
        return true;
    }
    for (const std::string& library : SteamLibraries()) {
        std::string root = library + "/steamapps/common/Counter-Strike Global Offensive";
        if (IsFile(root + "/game/cs2.sh")) {
            *paths = MakeGamePaths(root);
            return true;
        }
    }
    SayError("CS2 isn't installed in any Steam library. Install it, or give its folder with --game.");
    return false;
}

// The Steam Linux Runtime 3.0 (sniper) entry point CS2 runs in.
std::string FindRuntime(const GamePaths& paths) {
    std::string sibling = paths.root + "/../SteamLinuxRuntime_sniper/_v2-entry-point";
    if (IsFile(sibling)) {
        return FullPathOf(sibling);
    }
    for (const std::string& library : SteamLibraries()) {
        std::string script = library + "/steamapps/common/SteamLinuxRuntime_sniper/_v2-entry-point";
        if (IsFile(script)) {
            return script;
        }
    }
    for (const std::string& steam : SteamFolders()) {
        std::string script = steam + "/steamapps/common/SteamLinuxRuntime_sniper/_v2-entry-point";
        if (IsFile(script)) {
            return script;
        }
    }
    return "";
}

const VdfNode* FindVdfPath(const VdfNode& root, std::initializer_list<const char*> keys) {
    const VdfNode* node = &root;
    for (const char* key : keys) {
        node = FindVdfChild(*node, key);
        if (node == nullptr) {
            return nullptr;
        }
    }
    return node;
}

// The account in config/loginusers.vdf that Steam signs in: the one named autoLoginUser, else the one marked
// MostRecent, else the only one. 0 when none fits.
uint32_t LoginUsersAccount(const std::string& autoLoginUser) {
    for (const std::string& steam : SteamFolders()) {
        std::string text, error;
        VdfNode root;
        if (!ReadFile(steam + "/config/loginusers.vdf", &text) || !ParseVdf(text, &root, &error)) {
            continue;
        }
        const VdfNode* users = FindVdfChild(root, "users");
        if (users == nullptr) {
            continue;
        }
        uint64_t named = 0, mostRecent = 0, only = 0;
        int count = 0;
        for (const VdfNode& user : users->children) {
            uint64_t steamId = strtoull(user.key.c_str(), nullptr, 10);
            if (!user.isBlock || steamId <= kSteamId64Base) {
                continue;
            }
            count++;
            only = steamId;
            const VdfNode* account = FindVdfChild(user, "AccountName");
            if (!autoLoginUser.empty() && account != nullptr && Lower(account->value) == Lower(autoLoginUser)) {
                named = steamId;
            }
            const VdfNode* recent = FindVdfChild(user, "MostRecent");
            if (recent != nullptr && recent->value == "1") {
                mostRecent = steamId;
            }
        }
        uint64_t chosen = named != 0 ? named : mostRecent != 0 ? mostRecent : count == 1 ? only : 0;
        if (chosen != 0) {
            return (uint32_t)(chosen - kSteamId64Base);
        }
    }
    return 0;
}

// The 32-bit account ID signed in to Steam, 0 when unknown. registry.vdf's ActiveProcess/ActiveUser when Steam writes
// it (as on Windows); Linux Steam usually doesn't, then loginusers.vdf.
uint32_t ActiveSteamAccount() {
    std::string text, error;
    VdfNode root;
    if (!ReadFile(Env("HOME") + "/.steam/registry.vdf", &text) || !ParseVdf(text, &root, &error)) {
        return LoginUsersAccount("");
    }
    const VdfNode* active =
        FindVdfPath(root, {"Registry", "HKCU", "Software", "Valve", "Steam", "ActiveProcess", "ActiveUser"});
    uint32_t account = active != nullptr ? (uint32_t)strtoul(active->value.c_str(), nullptr, 10) : 0;
    if (account != 0) {
        return account;
    }
    const VdfNode* autoLogin = FindVdfPath(root, {"Registry", "HKCU", "Software", "Valve", "Steam", "AutoLoginUser"});
    return LoginUsersAccount(autoLogin != nullptr ? autoLogin->value : "");
}

// The launch options set for CS2 in Steam (Properties > General), as localconfig.vdf has them.
std::string SteamLaunchOptions(uint32_t account) {
    if (account == 0) {
        return "";
    }
    for (const std::string& steam : SteamFolders()) {
        std::string text, error;
        VdfNode root;
        if (!ReadFile(steam + "/userdata/" + std::to_string(account) + "/config/localconfig.vdf", &text) ||
            !ParseVdf(text, &root, &error)) {
            continue;
        }
        const VdfNode* options = FindVdfPath(
            root, {"UserLocalConfigStore", "Software", "Valve", "Steam", "apps", kCs2AppId, "LaunchOptions"});
        return options != nullptr && !options->isBlock ? Trim(options->value) : "";
    }
    return "";
}

// --- Session install and restore --------------------------------------------------------------------------------

std::string JournalFolder() { return DataFolder() + "/sessions"; }

std::string NewSessionId() {
    char id[64];
    snprintf(id, sizeof(id), "%lld-%d", (long long)time(nullptr), (int)getpid());
    return id;
}

// Removes the session line from gameinfo.gi, keeping whatever else changed in the file meanwhile.
bool RemoveGameinfoLine(const GamePaths& paths, std::string* error) {
    std::string content;
    if (!ReadFile(paths.gameinfo, &content)) {
        return !IsFile(paths.gameinfo);
    }
    std::string cleaned;
    if (RemoveSessionLines(content, &cleaned) == 0) {
        return true;
    }
    return WriteFileAtomic(Widen(paths.gameinfo), Widen(paths.gameinfo + kGameinfoTempSuffix), cleaned, error);
}

LauncherConfig ReadConfig();

std::string RecordingsFolder() {
    std::string config = Env("XDG_CONFIG_HOME").empty() ? Env("HOME") + "/.config" : Env("XDG_CONFIG_HOME");
    std::string dirs;
    ReadFile(config + "/user-dirs.dirs", &dirs);
    return LinuxRecordingsFolder(ReadConfig().recordings, Env("HOME"), dirs);
}

// A path in the folder that doesn't exist yet: name.mp4, else "name (2).mp4" and so on.
std::string UnusedPath(const std::string& folder, const std::string& name) {
    struct stat info;
    size_t dot = name.find_last_of('.');
    std::string stem = dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
    std::string extension = stem.size() == name.size() ? "" : name.substr(dot);
    std::string path = folder + "/" + name;
    for (int i = 2; lstat(path.c_str(), &info) == 0; i++) {
        path = folder + "/" + stem + " (" + std::to_string(i) + ")" + extension;
    }
    return path;
}

// Moves a file or folder; across drives (a Steam library on another disk) by copying, then removing the original.
bool MoveTree(const std::string& from, const std::string& to, std::string* error) {
    if (rename(from.c_str(), to.c_str()) == 0) {
        return true;
    }
    if (errno != EXDEV) {
        *error = strerror(errno);
        return false;
    }
    if (IsDirectory(from)) {
        if (mkdir(to.c_str(), 0755) != 0) {
            *error = "can't create " + to;
            return false;
        }
        for (const std::string& name : ListFolder(from)) {
            if (!MoveTree(from + "/" + name, to + "/" + name, error)) {
                return false;
            }
        }
        return rmdir(from.c_str()) == 0 || (*error = "can't remove " + from, false);
    }
    return CopyFile(from, to, error) && (unlink(from.c_str()) == 0 || (*error = "can't remove " + from, false));
}

// The plugin saves startmovie recordings in the session folder's "movie", which the cleanup removes: they move out
// first, as on Windows.
bool SaveRecordings(const GamePaths& paths, std::string* error) {
    std::string movie = paths.session + "/movie";
    struct stat info;
    if (lstat(movie.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
        return true;
    }
    std::vector<std::string> recordings;
    for (const std::string& name : ListFolder(movie)) {
        if (lstat((movie + "/" + name).c_str(), &info) == 0 && !S_ISLNK(info.st_mode)) {
            recordings.push_back(name);
        }
    }
    if (recordings.empty()) {
        return true;
    }
    std::string folder = RecordingsFolder();
    if (!MakeFolders(folder, error)) {
        return false;
    }
    std::string names;
    for (const std::string& name : recordings) {
        std::string target = UnusedPath(folder, name);
        if (!MoveTree(movie + "/" + name, target, error)) {
            return false;
        }
        names += (names.empty() ? "" : ", ") + target.substr(folder.size() + 1);
    }
    SayAs(kEventRecordings, "Saved the startmovie recording" + std::string(recordings.size() == 1 ? "" : "s") + " to " +
                                folder + ": " + names + ".");
    return true;
}

bool RestoreFolder(const GamePaths& paths) {
    std::string error;
    bool ok = true;
    if (!RemoveGameinfoLine(paths, &error)) {
        SayAs(kEventNotClean, "The HUD couldn't be removed from " + paths.gameinfo + ": " + error);
        ok = false;
    }
    if (!SaveRecordings(paths, &error)) {
        SayAs(kEventNotClean, "Couldn't save the startmovie recordings in " + paths.session + "/movie (" + error +
                                  "). They stay there, and hud-launcher tries again the next time it starts.");
        return false;
    }
    if (!RemoveTree(paths.session)) {
        SayAs(kEventNotClean, "The HUD couldn't be removed: " + paths.session + " stays.");
        ok = false;
    }
    return ok;
}

// Cleans what an earlier session left, in this CS2 folder and in any folder an unfinished journal names.
bool SweepLeftovers(const GamePaths& current) {
    bool ok = true;
    std::string folder = JournalFolder();
    for (const std::string& name : ListFolder(folder)) {
        std::string path = folder + "/" + name;
        std::string text, error;
        Journal journal;
        if (!ReadFile(path, &text) || !ParseJournal(text, &journal, &error)) {
            continue;
        }
        GamePaths paths = MakeGamePaths(journal.gameRoot);
        if (RestoreFolder(paths)) {
            unlink(path.c_str());
        } else {
            ok = false;
        }
    }
    std::string content;
    bool hasLine = ReadFile(current.gameinfo, &content) && HasSessionLine(content);
    if (hasLine || IsDirectory(current.session)) {
        ok = RestoreFolder(current) && ok;
    }
    return ok;
}

std::string LayerManifest(const GamePaths& paths) {
    return std::string("{\n") +
           "  \"file_format_version\": \"1.2.0\",\n"
           "  \"layer\": {\n"
           "    \"name\": \"" +
           kLayerName +
           "\",\n"
           "    \"type\": \"GLOBAL\",\n"
           "    \"library_path\": \"" +
           paths.layer +
           "\",\n"
           "    \"api_version\": \"1.3.0\",\n"
           "    \"implementation_version\": \"1\",\n"
           "    \"description\": \"cs-demo-ui HUD\",\n"
           "    \"enable_environment\": { \"" +
           kLayerEnable +
           "\": \"1\" },\n"
           "    \"disable_environment\": { \"" +
           kLayerDisable +
           "\": \"1\" }\n"
           "  }\n"
           "}\n";
}

bool InstallSession(const GamePaths& paths, const std::string& sourceFolder, std::string* journalPath,
                    std::string* error) {
    std::string gameinfo;
    if (!ReadFile(paths.gameinfo, &gameinfo)) {
        *error = "can't read " + paths.gameinfo;
        return false;
    }
    if (HasCsdmLine(gameinfo)) {
        *error = "CS Demo Manager's plugin is in " + paths.gameinfo +
                 ". Start CS2 once from CS Demo Manager, or "
                 "close it, so it removes its line.";
        return false;
    }

    // The journal first: a crash at any point after it leaves what the next start needs to clean up.
    std::string sessionId = NewSessionId();
    Journal journal;
    journal.gameRoot = paths.root;
    journal.gameinfoBefore = std::to_string(gameinfo.size());
    if (!MakeFolders(JournalFolder(), error)) {
        return false;
    }
    *journalPath = JournalFolder() + "/" + sessionId + ".journal";
    if (!WriteFile(*journalPath, SerializeJournal(journal), error)) {
        return false;
    }

    std::string layerSource = sourceFolder + "/" + kLayerLibrary;
    std::string pluginSource = sourceFolder + "/" + kPluginLibrary;
    if (!MakeFolders(paths.plugin.substr(0, paths.plugin.find_last_of('/')), error) ||
        !MakeFolders(paths.manifestFolder, error) || !CopyFile(pluginSource, paths.plugin, error) ||
        !CopyFile(layerSource, paths.layer, error) ||
        !WriteFile(paths.manifestFolder + "/cs_demo_ui_overlay.json", LayerManifest(paths), error)) {
        return false;
    }

    std::string withLine;
    if (!InsertSessionLine(gameinfo, sessionId, &withLine, error)) {
        return false;
    }
    return WriteFileAtomic(Widen(paths.gameinfo), Widen(paths.gameinfo + kGameinfoTempSuffix), withLine, error);
}

// --- hud-history: the whole demo read ahead, and repaired copies -----------------------------------------------

// output: where the program's output goes when the window runs hud-launcher (else the terminal). /dev/null if
// empty.
int RunAndWait(const std::vector<std::string>& arguments, bool isLowPriority, pid_t* running = nullptr,
               const std::string& output = "") {
    std::vector<char*> argv;
    for (const std::string& argument : arguments) {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);
    pid_t pid = 0;
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    if (isEvents) {
        posix_spawn_file_actions_addopen(&files, 1, output.empty() ? "/dev/null" : output.c_str(),
                                         O_WRONLY | O_CREAT | O_TRUNC, 0600);
        posix_spawn_file_actions_adddup2(&files, 1, 2);
    }
    int spawned = posix_spawn(&pid, argv[0], &files, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    if (spawned != 0) {
        return -1;
    }
    if (isLowPriority) {
        setpriority(PRIO_PROCESS, pid, 10);
    }
    if (running != nullptr) {
        *running = pid;
        return 0;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool IsPlainName(const std::string& path) {
    for (unsigned char c : path) {
        if (c >= 0x80 || c == ' ' || c == '"' || c == '\'') {
            return false;
        }
    }
    return true;
}

struct PlayableCopy {
    std::string path;
    ~PlayableCopy() {
        if (!path.empty()) {
            unlink(path.c_str());
        }
    }
};

// The demo CS2 plays: a repaired copy when CS2 would crash on the original (finding 57), a copy with a plain name when
// the path has spaces or non-ASCII characters, which CS2's command line doesn't take, else the demo itself.
std::string PlayableDemo(const std::string& demo, const std::string& tool, PlayableCopy* copy) {
    std::string copies = DataFolder() + "/playable";
    std::string error;
    for (const std::string& old : ListFolder(copies)) {
        unlink((copies + "/" + old).c_str());
    }
    if (!MakeFolders(copies, &error)) {
        SayAs(kEventWarning, "Couldn't make " + copies + ": " + error);
        return demo;
    }
    std::string name = demo.substr(demo.find_last_of('/') + 1);
    if (!IsPlainName(name)) {
        name = "demo.dem";
    }
    std::string path = copies + "/" + name;
    if (!tool.empty()) {
        int code = RunAndWait({tool, "-demo", demo, "-repair-to", path}, false);
        if (code == 0 && IsFile(path)) {
            copy->path = path;
            Say("This demo would crash CS2 (a fault in some recordings, FACEIT's among them), so CS2 plays a fixed "
                "copy. It's deleted when CS2 closes.");
            return path;
        }
        if (code != kHistoryNoRepairCode) {
            SayAs(kEventWarning, "CS2 may crash right after loading this demo: a fixed copy couldn't be made.");
        }
    }
    if (IsPlainName(demo)) {
        return demo;
    }
    if (!CopyFile(demo, path, &error)) {
        SayAs(kEventWarning, "Couldn't copy the demo to a path without spaces: " + error);
        return demo;
    }
    copy->path = path;
    return path;
}

struct HistoryJob {
    std::string file;
    pid_t pid = 0;
    std::chrono::steady_clock::time_point started;
};

HistoryJob StartHistory(const std::string& demo, const std::string& tool) {
    HistoryJob job;
    if (tool.empty()) {
        SayAs(kEventHistoryOff, std::string("hud-history is missing next to hud-launcher. ") + kNoWholeDemo);
        return job;
    }
    struct stat demoInfo, toolInfo;
    std::string cache = DataFolder() + "/history";
    std::string error;
    if (stat(demo.c_str(), &demoInfo) != 0 || stat(tool.c_str(), &toolInfo) != 0 || !MakeFolders(cache, &error)) {
        SayAs(kEventHistoryOff, std::string("Couldn't read the whole demo. ") + kNoWholeDemo);
        return job;
    }
    // The reader's size and time stand in for the hash the Windows launcher keys the cache with.
    std::string readerKey = std::to_string(toolInfo.st_size) + "-" + std::to_string(toolInfo.st_mtime);
    std::wstring name =
        HistoryFileName(Widen(demo), (uint64_t)demoInfo.st_size, (uint64_t)demoInfo.st_mtime, readerKey);

    std::vector<HistoryCacheEntry> entries;
    for (const std::string& entry : ListFolder(cache)) {
        struct stat info;
        if (stat((cache + "/" + entry).c_str(), &info) == 0) {
            entries.push_back({Widen(entry), (uint64_t)info.st_mtime});
        }
    }
    for (const std::wstring& old : HistoryFilesToRemove(entries, kHistoryFilesKept, name, (uint64_t)time(nullptr))) {
        unlink((cache + "/" + Narrow(old)).c_str());
    }

    job.file = cache + "/" + Narrow(name);
    if (IsFile(job.file)) {
        SayAs(kEventHistoryReady,
              "The whole demo was read before: after a seek, the graph shows the seconds before it.");
        return job;
    }
    job.started = std::chrono::steady_clock::now();
    if (RunAndWait({tool, "-demo", demo, "-out", job.file}, true, &job.pid) != 0) {
        SayAs(kEventHistoryOff, std::string("Couldn't read the whole demo. ") + kNoWholeDemo);
        job = HistoryJob();
        return job;
    }
    SayAs(kEventHistoryReading, "Reading the whole demo while CS2 starts.");
    return job;
}

void PollHistory(HistoryJob* job) {
    if (job->pid == 0) {
        return;
    }
    int status = 0;
    if (waitpid(job->pid, &status, WNOHANG) != job->pid) {
        return;
    }
    job->pid = 0;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && IsFile(job->file)) {
        auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - job->started);
        SayAs(kEventHistoryReady, "Read the whole demo in " + std::to_string(seconds.count()) +
                                      " s: after a seek, the graph shows the seconds before it.");
    } else {
        SayAs(kEventHistoryOff, std::string("Couldn't read the whole demo. ") + kNoWholeDemo);
    }
}

void StopHistory(HistoryJob* job) {
    if (job->pid == 0) {
        return;
    }
    kill(job->pid, SIGTERM);
    waitpid(job->pid, nullptr, 0);
    job->pid = 0;
    unlink((job->file + Narrow(std::wstring(kHistoryPartialSuffix))).c_str());
}

// --- The summary after CS2 closes, as on Windows ----------------------------------------------------------------

std::string Today() {
    time_t now = time(nullptr);
    char text[16];
    strftime(text, sizeof(text), "%Y-%m-%d", localtime(&now));
    return text;
}

void SaySummary(const std::string& historyFile, const FollowChoice& follow, const std::string& demo) {
    uint64_t steamId = follow.steamId;
    if (steamId == 0) {
        return;
    }
    std::string name = follow.isYou ? "" : "player " + std::to_string(steamId);
    HudHistoryFile file;
    std::string error;
    if (historyFile.empty() || !IsFile(historyFile) || !file.Open(historyFile.c_str(), &error)) {
        Say("No summary of " + SummaryOwner(name) + " shots: the whole demo wasn't read.");
        return;
    }
    int row = file.FindPlayer(steamId, 0);
    if (row < 0) {
        return;
    }
    if (!follow.isYou && !file.PlayerName(row).empty()) {
        name = file.PlayerName(row);
    }
    std::vector<HudIndexedBurst> bursts;
    bool reliableSpeeds = false;
    if (!HudIndexBursts(file, row, &bursts, &reliableSpeeds)) {
        Say("No summary of " + SummaryOwner(name) + " shots: the whole demo wasn't read.");
        return;
    }
    if (!reliableSpeeds) {
        Say("Score unavailable. This demo lacks reliable movement data.");
        return;
    }
    DemoSummary summary = SummarizeBursts(bursts, file.TickInterval());
    if (summary.firstShots > 0 && summary.JudgedShots() == 0) {
        Say("Score unavailable. No first shots could be judged.");
        return;
    }
    std::vector<std::string> lines = FormatSummary(summary, name);
    if (lines.empty()) {
        Say(follow.isYou ? std::string("No first shots of yours in this demo's match.")
                         : "No first shots of " + name + " in this demo's match.");
        return;
    }
    Say("");
    for (const std::string& line : lines) {
        SayAs(kEventSummary, line);
    }
    std::string practise = PractiseLine(summary, name);
    if (!practise.empty()) {
        SayAs(kEventPractise, "  " + practise);
    }
    SayToWindow(kEventBreakdown, SummaryBreakdown(summary));

    std::string progress = DataFolder() + "/progress.csv";
    std::string demoName = demo.substr(demo.find_last_of('/') + 1);
    std::string text;
    if (!ReadFile(progress, &text)) {
        text.clear();
    }
    PooledProgress pooled = PoolProgress(text, steamId, demoName, kPooledDemos);
    std::string pooledLine = PooledLine(pooled, name);
    if (!pooledLine.empty()) {
        SayAs(kEventPooled, "  " + pooledLine);
    }
    SayToWindow(kEventScore, ScoreText(summary, pooled, name));
    text =
        ProgressCsvWith(text, ProgressCsvRow(Today(), demoName, file.MapName(), steamId, summary), steamId, demoName);
    if (MakeFolders(DataFolder(), &error) && WriteFile(progress, text, &error)) {
        Say("  Added to " + progress + ".");
    } else {
        Say("  Couldn't add it to " + progress + ": " + error);
    }
}

// --- Command line -----------------------------------------------------------------------------------------------

struct Options {
    enum class Mode { Session, Restore, Settings, GameFolder, Help, Version } mode = Mode::Session;
    std::string demo;
    std::string game;
    std::string player;
    bool hasPlayer = false;
    bool events = false;
    bool wait = false;
    bool noSteamOptions = false;
    std::vector<std::string> extra;
    std::string error;
};

void PrintUsage() {
    printf(
        "Plays a CS2 demo in native Linux CS2 with the cs-demo-ui HUD. The cs-demo-ui window runs this for you.\n"
        "\n"
        "  hud-launcher <demo.dem> [--game <folder>] [--player auto|off|<SteamID64>] [-- <launch options>]\n"
        "  hud-launcher --restore    Removes the HUD from CS2 after a crash.\n"
        "  hud-launcher --settings   Opens the panel's settings file. CS2 must be closed.\n"
        "  hud-launcher --version\n"
        "\n"
        "  --game <folder>  The CS2 folder (\"Counter-Strike Global Offensive\"). Default: found through Steam.\n"
        "  --player <who>   The player the camera follows: auto (the Steam account signed in, the default), off,\n"
        "                   or a SteamID64.\n"
        "  --no-steam-options\n"
        "                   Leave out the launch options set for CS2 in Steam. By default they're used, so\n"
        "                   wrappers such as gamescope or gamemoderun (%%command%%) work.\n"
        "  --wait           Wait for Steam to start or CS2 to close instead of refusing.\n"
        "  --events         For the window: each line tagged with its kind; stdin takes stop.\n"
        "  -- <options>     Passed to CS2, e.g. -- -sw -width 1600 -height 900.\n"
        "\n"
        "  --game-folder    Print the CS2 folder and exit.\n"
        "\n"
        "Defaults can go in %s/hud-launcher.ini (game, player, recordings, steam_options = off).\n"
        "Recordings made with startmovie are moved to Videos/cs-demo-ui when CS2 closes (\"recordings\" in the .ini\n"
        "changes the folder).\n"
        "Steam must be running. CS2 runs with -insecure: VAC servers can't be joined until it's started from Steam.\n",
        ConfigFolder().c_str());
}

Options ParseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; i++) {
        std::string argument = argv[i];
        if (argument == "--") {
            for (i++; i < argc; i++) {
                options.extra.push_back(argv[i]);
            }
        } else if (argument == "--help" || argument == "-h") {
            options.mode = Options::Mode::Help;
        } else if (argument == "--version") {
            options.mode = Options::Mode::Version;
        } else if (argument == "--restore") {
            options.mode = Options::Mode::Restore;
        } else if (argument == "--settings") {
            options.mode = Options::Mode::Settings;
        } else if (argument == "--game-folder") {
            options.mode = Options::Mode::GameFolder;
        } else if (argument == "--events") {
            options.events = true;
        } else if (argument == "--no-steam-options") {
            options.noSteamOptions = true;
        } else if (argument == "--wait") {
            options.wait = true;
        } else if (argument == "--game") {
            if (i + 1 >= argc) {
                options.error = "--game needs a folder";
                return options;
            }
            options.game = argv[++i];
        } else if (argument == "--player") {
            if (i + 1 >= argc) {
                options.error = "--player needs auto, off or a SteamID64";
                return options;
            }
            options.player = argv[++i];
            options.hasPlayer = true;
        } else if (!argument.empty() && argument[0] == '-') {
            options.error = "unknown option " + argument;
            return options;
        } else if (options.demo.empty()) {
            options.demo = argument;
        } else {
            options.error = "one demo at a time";
            return options;
        }
    }
    return options;
}

LauncherConfig ReadConfig() {
    std::string text;
    if (ReadFile(ConfigFolder() + "/hud-launcher.ini", &text) ||
        ReadFile(ExecutableFolder() + "/hud-launcher.ini", &text)) {
        return ParseLauncherConfig(text);
    }
    return LauncherConfig();
}

std::string PrependList(const std::string& value, const std::string& current, const std::string& fallback = "") {
    std::string rest = current.empty() ? fallback : current;
    return rest.empty() ? value : value + ":" + rest;
}

void OnSignal(int) { stopRequested = true; }

// The plugin's log, read as it grows, for the window's "HUD running" and its warnings. The plugin deletes the log when
// it loads, so the file there before the start is skipped.
struct LogTail {
    std::string path;
    bool hadOldFile = false;
    ino_t oldInode = 0;
    bool isReading = false;
    ino_t inode = 0;
    off_t offset = 0;
    HudLogWatch watch;
    bool sawHud = false;
};

void StartLogTail(LogTail* tail, const std::string& path) {
    tail->path = path;
    struct stat info;
    tail->hadOldFile = stat(path.c_str(), &info) == 0;
    tail->oldInode = tail->hadOldFile ? info.st_ino : 0;
}

void PollLogTail(LogTail* tail) {
    int file = open(tail->path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        return;
    }
    struct stat info;
    if (fstat(file, &info) == 0 && !(tail->hadOldFile && info.st_ino == tail->oldInode)) {
        if (!tail->isReading || info.st_ino != tail->inode || info.st_size < tail->offset) {
            tail->isReading = true;
            tail->inode = info.st_ino;
            tail->offset = 0;
        }
        char buffer[65536];
        while (tail->offset < info.st_size) {
            ssize_t read = pread(file, buffer, sizeof(buffer), tail->offset);
            if (read <= 0) {
                break;
            }
            tail->offset += read;
            for (const EventLine& sentence : tail->watch.Feed(std::string(buffer, (size_t)read))) {
                tail->sawHud = tail->sawHud || sentence.kind == kEventHud;
                SayAs(sentence.kind.c_str(), sentence.text);
            }
        }
    }
    close(file);
}

// With --wait, waits while check() names a reason; false when stopped.
template <typename Check>
bool WaitWhile(const Check& check) {
    std::string said;
    for (std::string reason = check(); !reason.empty(); reason = check()) {
        if (reason != said) {
            said = reason;
            SayAs(kEventWait, reason);
        }
        if (stopRequested) {
            Say("Stopped before CS2 started.");
            return false;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return true;
}

// One session at a time: two would both change gameinfo.gi. The lock is held until hud-launcher exits.
bool LockSession() {
    std::string error;
    if (!MakeFolders(DataFolder(), &error)) {
        return true;
    }
    int file = open((DataFolder() + "/session.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    return file < 0 || flock(file, LOCK_EX | LOCK_NB) == 0 || errno != EWOULDBLOCK;
}

// Whether the Vulkan layer set up its drawing since the log had `from` bytes. The layer appends to its log.
bool LayerDrew(const std::string& layerLog, off_t from) {
    std::string text;
    if (!ReadFile(layerLog, &text)) {
        return false;
    }
    return text.find("Overlay initialized", (size_t)from <= text.size() ? (size_t)from : 0) != std::string::npos;
}

int OpenSettings(const GamePaths& paths) {
    std::string path = paths.root + "/game/csgo/cfg/csdm_settings.json";
    if (IsRunning("cs2")) {
        Say("Close CS2 first: it writes " + path + " whenever a setting changes, over any edit.");
        return 1;
    }
    if (!IsFile(path)) {
        Say("No settings yet: " + path + " is written once CS2 plays a demo with the HUD.");
        return 1;
    }
    Say("Opening " + path + ". Deleting the file puts every setting back to its default.");
    pid_t pid = 0;
    if (RunAndWait({"/usr/bin/env", "xdg-open", path}, false, &pid) != 0) {
        Say("Can't start xdg-open: " + std::string(strerror(errno)));
        return 1;
    }
    waitpid(pid, nullptr, 0);
    return 0;
}

int Run(int argc, char** argv) {
    Options options = ParseOptions(argc, argv);
    isEvents = options.events;
    if (!options.error.empty()) {
        SayError(options.error);
        if (!isEvents) {
            PrintUsage();
        }
        return 1;
    }
    if (options.mode == Options::Mode::Help || (options.mode == Options::Mode::Session && options.demo.empty())) {
        PrintUsage();
        return options.mode == Options::Mode::Help ? 0 : 1;
    }
    if (options.mode != Options::Mode::GameFolder) {
        Say("hud-launcher " HUD_VERSION " (Linux)");
    }
    if (options.mode == Options::Mode::Version) {
        return 0;
    }
    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);
    signal(SIGHUP, OnSignal);
    signal(SIGPIPE, SIG_IGN);
    if (isEvents) {
        std::thread(ReadCommands).detach();
    }
    if (geteuid() == 0) {
        SayError("don't run cs-demo-ui as root.");
        return 1;
    }
    if (DataFolder().empty()) {
        SayError("HOME isn't set.");
        return 1;
    }

    LauncherConfig config = ReadConfig();
    GamePaths paths;
    if (!FindCs2(options.game.empty() ? config.game : options.game, &paths)) {
        return 1;
    }
    if (options.mode == Options::Mode::Settings) {
        return OpenSettings(paths);
    }
    if (options.mode == Options::Mode::GameFolder) {
        printf("%s\n", paths.root.c_str());
        return 0;
    }
    if (!LockSession()) {
        SayError("another cs-demo-ui session is running. Close its CS2 first.");
        return 1;
    }
    if (IsRunning("cs2")) {
        if (!options.wait) {
            SayError("CS2 is already open. Close it first: cs-demo-ui has to start it.");
            return 1;
        }
        if (!WaitWhile([] { return IsRunning("cs2") ? std::string("Waiting for CS2 to close.") : std::string(); })) {
            return 1;
        }
    }
    if (!SweepLeftovers(paths)) {
        SayError("fix the problem above, then run: hud-launcher --restore");
        return 2;
    }
    if (options.mode == Options::Mode::Restore) {
        SayAs(kEventClean, "CS2 is back to normal.");
        return 0;
    }

    std::string demo = FullPathOf(options.demo);
    std::string header;
    std::ifstream demoFile(demo, std::ios::binary);
    if (!demoFile) {
        SayError("can't open " + demo + ".");
        return 1;
    }
    header.resize(kDemoHeaderBytes);
    demoFile.read(&header[0], (std::streamsize)header.size());
    header.resize((size_t)demoFile.gcount());
    DemoGame game = DemoGameOf(header);
    if (game == DemoGame::Csgo) {
        SayError("CS:GO demos need the Windows version of cs-demo-ui: CS:GO Legacy has no Linux plugin.");
        return 1;
    }
    if (game != DemoGame::Cs2) {
        SayError(demo + " isn't a CS2 demo.");
        return 1;
    }
    if (!IsRunning("steam")) {
        if (!options.wait) {
            SayError("Steam isn't running. Start Steam, then try again.");
            return 1;
        }
        if (!WaitWhile(
                [] { return IsRunning("steam") ? std::string() : std::string("Waiting for Steam to start."); })) {
            return 1;
        }
    }

    std::string runtime = FindRuntime(paths);
    if (runtime.empty()) {
        SayError("the Steam Linux Runtime 3.0 (sniper) isn't installed. Start CS2 once from Steam, which installs it.");
        return 1;
    }
    std::string sourceFolder = ExecutableFolder();
    if (!IsFile(sourceFolder + "/" + kPluginLibrary) || !IsFile(sourceFolder + "/" + kLayerLibrary)) {
        SayError(std::string(kPluginLibrary) + " and " + kLayerLibrary + " must be next to hud-launcher.");
        return 1;
    }
    std::string tool = sourceFolder + "/" + kHistoryTool;
    if (!IsFile(tool)) {
        tool.clear();
    }

    FollowSetting followSetting;
    std::string followError;
    const char* followSource = options.hasPlayer ? "--player" : "hud-launcher.ini";
    if (!ParseFollow(options.hasPlayer ? options.player : config.player, &followSetting, &followError)) {
        SayError(std::string("player in ") + followSource + " " + followError + ".");
        return 1;
    }
    FollowChoice follow = ChooseFollowPlayer(followSetting, followSource, ActiveSteamAccount());
    if (follow.steamId != 0) {
        Say("The camera follows " + follow.how + " when " + (follow.isYou ? "you're" : "they're") + " in the demo.");
    }

    PlayableCopy playable;
    std::string played = PlayableDemo(demo, tool, &playable);

    std::string journalPath, error;
    if (!InstallSession(paths, sourceFolder, &journalPath, &error)) {
        SayError(error);
        RestoreFolder(paths);
        unlink(journalPath.c_str());
        return 1;
    }
    SayAs(kEventInstalled, "Added the HUD until the game closes.");

    HistoryJob history = StartHistory(demo, tool);
    // The layer is enabled inside the launch options' wrappers: a Vulkan program such as gamescope would load it too.
    std::vector<std::string> arguments = {"/usr/bin/env", std::string(kLayerEnable) + "=1",
                                          runtime,        "--verb=waitforexitandrun",
                                          "--",           paths.script,
                                          "-insecure",    "-novid"};
    std::vector<std::wstring> wideExtra;
    for (const std::string& option : options.extra) {
        wideExtra.push_back(Widen(option));
    }
    // TrueView, which the panel follows, only with a history file, as on Windows.
    if (!history.file.empty() && !SetsConvar(wideExtra, kDemoPredict)) {
        arguments.push_back("+cl_demo_predict");
        arguments.push_back("2");
    }
    arguments.push_back("+playdemo");
    arguments.push_back(played);
    for (const std::string& option : options.extra) {
        arguments.push_back(option);
    }

    // The loader finds the layer's manifest through these and enables it only with kLayerEnable set. Implicit, not
    // VK_INSTANCE_LAYERS: CS2 crashes with an explicit layer on some drivers (CS Demo Manager's finding).
    setenv("VK_ADD_IMPLICIT_LAYER_PATH", PrependList(paths.manifestFolder, Env("VK_ADD_IMPLICIT_LAYER_PATH")).c_str(),
           1);
    setenv("XDG_DATA_DIRS", PrependList(paths.session, Env("XDG_DATA_DIRS"), "/usr/local/share:/usr/share").c_str(), 1);
    // The Steam Linux Runtime's container sees the home folder and Steam's libraries; the demo may be elsewhere.
    std::string playedFolder = played.substr(0, played.find_last_of('/'));
    setenv("STEAM_COMPAT_MOUNTS", PrependList(playedFolder, Env("STEAM_COMPAT_MOUNTS")).c_str(), 1);
    setenv(kHudEnvFollowPlayer, follow.steamId != 0 ? std::to_string(follow.steamId).c_str() : "off", 1);
    if (!history.file.empty()) {
        setenv(kHudEnvHistoryFile, history.file.c_str(), 1);
    }

    std::string steamOptions;
    if (!options.noSteamOptions && Lower(config.steamOptions) != "off") {
        steamOptions = SteamLaunchOptions(ActiveSteamAccount());
    }
    if (!steamOptions.empty()) {
        Say("With your CS2 launch options from Steam: " + steamOptions + " (--no-steam-options leaves them out).");
    }

    LogTail log;
    StartLogTail(&log, paths.log);
    struct stat layerLogInfo;
    off_t layerLogStart = stat(paths.layerLog.c_str(), &layerLogInfo) == 0 ? layerLogInfo.st_size : 0;
    // From the window, what CS2 prints goes to a file: where a launch problem shows.
    std::string gameLog = DataFolder() + "/game.log";
    pid_t gamePid = 0;
    if (RunAndWait(WithSteamLaunchOptions(steamOptions, arguments), false, &gamePid, gameLog) != 0) {
        SayError("CS2 didn't start: " + std::string(strerror(errno)));
        StopHistory(&history);
        RestoreFolder(paths);
        unlink(journalPath.c_str());
        return 1;
    }
    SayAs(kEventRunning, isEvents ? std::string("CS2 is running.")
                                  : "CS2 is running. Keep this terminal open: it removes the HUD when CS2 closes.");
    Say("Plugin log: " + paths.log);

    bool hasExited = false;
    while (!hasExited && !stopRequested) {
        int status = 0;
        pid_t result = waitpid(gamePid, &status, WNOHANG);
        hasExited = result == gamePid || (result < 0 && errno == ECHILD);
        PollHistory(&history);
        PollLogTail(&log);
        if (!hasExited) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
    // The runtime's wait ends with CS2; a cs2 still running means it outlived it.
    while (!stopRequested && IsRunning("cs2")) {
        PollLogTail(&log);
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    PollLogTail(&log);
    StopHistory(&history);

    if (stopRequested) {
        // As on Windows: the line goes at once, the plugin folder waits for CS2 to close and the next start or
        // --restore.
        RemoveGameinfoLine(paths, &error);
        playable.path.clear();
        Say("Stopping. CS2 keeps running; the HUD is removed the next time cs-demo-ui starts, or run: hud-launcher "
            "--restore");
        return 0;
    }
    SayAs(kEventClosed, "CS2 closed. Removing the HUD.");
    int code = 0;
    if (RestoreFolder(paths)) {
        unlink(journalPath.c_str());
        SayAs(kEventClean, "CS2 is back to normal.");
    } else {
        code = 2;
    }
    std::string printed = isEvents ? ", and what CS2 printed in " + gameLog : "";
    if (!log.sawHud) {
        SayAs(kEventWarning, "The plugin didn't start in CS2. Its log: " + paths.log + printed + ".");
    } else if (!LayerDrew(paths.layerLog, layerLogStart)) {
        SayAs(kEventWarning,
              "The panel wasn't drawn: CS2 didn't load the Vulkan layer. Its log: " + paths.layerLog + printed + ".");
    }
    SaySummary(history.file, follow, demo);
    return code;
}

}  // namespace

int main(int argc, char** argv) { return Run(argc, argv); }
