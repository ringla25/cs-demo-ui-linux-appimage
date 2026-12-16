// cs-demo-ui's window on Linux: window_ui.cpp drawn with SDL3 and OpenGL, running hud-launcher with --events as
// main.cpp does on Windows.

#include <GL/gl.h>
#include <SDL3/SDL.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "demo_kind.h"
#include "events.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include "recent.h"
#include "win_files.h"
#include "window_model.h"
#include "window_ui.h"

#ifndef HUD_VERSION
#define HUD_VERSION "dev"
#endif

extern char** environ;

enum class Job { None, Session, Cleanup, Settings, About };

static constexpr Uint64 kChecksMilliseconds = 2000;
static constexpr int kChildExitWaitMs = 5000;
static constexpr int kQuitStopWaitMs = 8000;

static SDL_Window* g_window = nullptr;
static Uint32 g_wakeEvent = 0;
static int g_framesLeft = 3;
// Frames drawn since the last input because the picture still changed (a popup sizes itself in its first frame).
static int g_settleFrames = 0;
static uint64_t g_lastDrawHash = 0;
static float g_scale = 1.f;

// Filled by other threads (the launcher's output, the file dialog, a second cs-demo-ui), read after a wake event.
static std::mutex g_lock;
static std::vector<std::string> g_lines;
static bool g_hasOutputEnded = false;
static std::vector<std::string> g_given;

static Job g_job = Job::None;
static pid_t g_pid = 0;
static int g_input = -1;
static std::vector<std::string> g_jobLines;

static WindowUi g_ui;
static SessionView g_session;
static std::string g_demo;
static std::vector<std::wstring> g_recent;
static std::vector<std::wstring> g_recentShown;
static std::string g_dataFolder;
static std::atomic<int> g_listener{-1};

static void Wake() {
    SDL_Event event = {};
    event.type = g_wakeEvent;
    SDL_PushEvent(&event);
}

static std::string ExecutableFolder() {
    char path[4096];
    ssize_t length = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (length <= 0) {
        return ".";
    }
    std::string exe(path, (size_t)length);
    return exe.substr(0, exe.find_last_of('/'));
}

static bool IsRunning(const char* name) {
    DIR* proc = opendir("/proc");
    if (proc == nullptr) {
        return false;
    }
    bool isFound = false;
    while (dirent* entry = readdir(proc)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') {
            continue;
        }
        std::ifstream comm(std::string("/proc/") + entry->d_name + "/comm");
        std::string command;
        if (std::getline(comm, command) && command == name) {
            isFound = true;
            break;
        }
    }
    closedir(proc);
    return isFound;
}

static bool ReadText(const std::string& path, std::string* text) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::stringstream content;
    content << file.rdbuf();
    *text = content.str();
    return true;
}

static std::string ReadStart(const std::string& path, size_t bytes) {
    std::ifstream file(path, std::ios::binary);
    std::string start(bytes, '\0');
    file.read(&start[0], (std::streamsize)bytes);
    start.resize(file ? bytes : (size_t)file.gcount());
    return start;
}

static void ReadOutput(int pipe) {
    std::string partial;
    char buffer[4096];
    ssize_t read;
    while ((read = ::read(pipe, buffer, sizeof(buffer))) != 0) {
        if (read < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        partial.append(buffer, (size_t)read);
        {
            std::lock_guard<std::mutex> hold(g_lock);
            for (size_t newline = partial.find('\n'); newline != std::string::npos; newline = partial.find('\n')) {
                g_lines.push_back(partial.substr(0, newline));
                partial.erase(0, newline + 1);
            }
        }
        Wake();
    }
    {
        std::lock_guard<std::mutex> hold(g_lock);
        if (!partial.empty()) {
            g_lines.push_back(partial);
        }
        g_hasOutputEnded = true;
    }
    close(pipe);
    Wake();
}

static bool IsChildRunning() { return g_pid != 0; }

static bool StartChild(Job job, const std::vector<std::string>& arguments, std::string* error) {
    std::string exe = ExecutableFolder() + "/hud-launcher";
    if (access(exe.c_str(), X_OK) != 0) {
        *error = "hud-launcher is missing next to cs-demo-ui. Build or unpack cs-demo-ui again.";
        return false;
    }
    int out[2], in[2];
    if (pipe2(out, O_CLOEXEC) != 0) {
        *error = "can't start hud-launcher: " + std::string(strerror(errno));
        return false;
    }
    if (pipe2(in, O_CLOEXEC) != 0) {
        *error = "can't start hud-launcher: " + std::string(strerror(errno));
        close(out[0]);
        close(out[1]);
        return false;
    }
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, in[0], 0);
    posix_spawn_file_actions_adddup2(&files, out[1], 1);
    posix_spawn_file_actions_adddup2(&files, out[1], 2);
    std::vector<char*> argv = {const_cast<char*>(exe.c_str())};
    for (const std::string& argument : arguments) {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);
    pid_t pid = 0;
    int started = posix_spawn(&pid, exe.c_str(), &files, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    close(out[1]);
    close(in[0]);
    if (started != 0) {
        close(out[0]);
        close(in[1]);
        *error = "can't start hud-launcher: " + std::string(strerror(started));
        return false;
    }
    g_pid = pid;
    g_input = in[1];
    g_job = job;
    g_jobLines.clear();
    {
        std::lock_guard<std::mutex> hold(g_lock);
        g_lines.clear();
        g_hasOutputEnded = false;
    }
    std::thread(ReadOutput, out[0]).detach();
    return true;
}

static void SendCommand(const char* command) {
    if (g_input < 0) {
        return;
    }
    std::string line = std::string(command) + "\n";
    ssize_t written = write(g_input, line.data(), line.size());
    (void)written;
}

static std::string RecentPath() { return g_dataFolder + "/recent.txt"; }
static std::string WindowIniPath() { return g_dataFolder + "/window.ini"; }

static void SaveText(const std::string& path, const std::string& text) {
    std::string error;
    if (CreateFolderTree(Widen(g_dataFolder), &error)) {
        WriteFileAtomic(Widen(path), Widen(path + ".tmp"), text, &error);
    }
}

static std::string FileName(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }

static std::string DayOf(time_t when) {
    tm day = {}, today = {};
    time_t now = time(nullptr);
    if (localtime_r(&when, &day) == nullptr || localtime_r(&now, &today) == nullptr) {
        return "";
    }
    if (day.tm_year == today.tm_year && day.tm_yday == today.tm_yday) {
        return "today";
    }
    static constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                              "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    std::string text = std::to_string(day.tm_mday) + " " + kMonths[day.tm_mon];
    if (day.tm_year != today.tm_year) {
        text += " " + std::to_string(day.tm_year + 1900);
    }
    return text;
}

static void RefreshRecent() {
    g_ui.recent.clear();
    g_recentShown.clear();
    for (const std::wstring& wide : g_recent) {
        std::string demo = Narrow(wide);
        struct stat info;
        if (stat(demo.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
            continue;
        }
        std::string map = MapDisplayName(DemoMapName(ReadStart(demo, kDemoMapBytes)));
        std::string day = DayOf(info.st_mtime);
        g_ui.recent.push_back({FileName(demo), map.empty() ? day : map + "  \xC2\xB7  " + day});
        g_recentShown.push_back(wide);
    }
}

static void Remember(const std::string& demo) {
    AddRecent(&g_recent, Widen(demo));
    SaveText(RecentPath(), FormatRecent(g_recent));
    RefreshRecent();
}

// Text that isn't a setting, e.g. a SteamID64 half typed, stays as it is: hud-launcher refuses it and says why.
static std::string FollowText() {
    FollowSetting follow = {g_ui.follow, 0};
    std::string error;
    if (g_ui.follow == FollowMode::Player && !ParseFollow(g_ui.player, &follow, &error)) {
        return g_ui.player;
    }
    return FormatFollow(follow);
}

static void SaveFollow() { SaveText(WindowIniPath(), "player = " + FollowText() + "\n"); }

static std::string ConfigFolder() {
    const char* config = getenv("XDG_CONFIG_HOME");
    const char* home = getenv("HOME");
    std::string folder =
        config != nullptr && config[0] == '/' ? config : std::string(home != nullptr ? home : "") + "/.config";
    return folder + "/cs-demo-ui";
}

static void LoadFollow() {
    std::string text, error;
    LauncherConfig config;
    if (ReadText(WindowIniPath(), &text) || ReadText(ConfigFolder() + "/hud-launcher.ini", &text) ||
        ReadText(ExecutableFolder() + "/hud-launcher.ini", &text)) {
        config = ParseLauncherConfig(text);
    }
    FollowSetting follow;
    bool isSetting = ParseFollow(config.player, &follow, &error);
    g_ui.follow = isSetting ? follow.mode : FollowMode::Player;
    if (g_ui.follow == FollowMode::Player) {
        snprintf(g_ui.player, sizeof(g_ui.player), "%s", (isSetting ? FormatFollow(follow) : config.player).c_str());
    }
}

static void RefreshChecks() {
    WindowChecks checks;
    checks.isKnown = true;
    checks.isSteamRunning = IsRunning("steam");
    checks.isCs2Running = IsRunning("cs2");
    if (checks.isSteamRunning != g_ui.checks.isSteamRunning || checks.isCs2Running != g_ui.checks.isCs2Running ||
        !g_ui.checks.isKnown) {
        g_framesLeft = 3;
        g_settleFrames = 0;
    }
    g_ui.checks = checks;
}

static std::vector<std::string> DevArguments() {
    std::vector<std::string> arguments;
    const char* value = getenv("HUD_DEV_LAUNCHER_ARGS");
    std::stringstream words(value != nullptr ? value : "");
    std::string word;
    while (words >> word) {
        arguments.push_back(word);
    }
    return arguments;
}

static std::vector<std::string> WithDevArguments(std::vector<std::string> arguments) {
    for (const std::string& argument : DevArguments()) {
        arguments.push_back(argument);
    }
    return arguments;
}

static void StartSession(const std::string& demo) {
    if (IsChildRunning()) {
        return;
    }
    g_demo = demo;
    Remember(demo);
    std::string start = ReadStart(demo, kDemoMapBytes > kDemoHeaderBytes ? kDemoMapBytes : kDemoHeaderBytes);
    g_ui.game = DemoGameOf(start) == DemoGame::Csgo ? "CS:GO" : "CS2";
    g_ui.mapName = MapDisplayName(DemoMapName(start));
    g_ui.demoName = FileName(demo);
    g_ui.isCleanup = false;
    g_ui.isDetailsOpen = false;
    g_ui.about.clear();
    g_ui.note.clear();
    g_session = SessionView();
    g_ui.session = &g_session;
    g_ui.phase = WindowPhase::Busy;
    std::string error;
    // The demo before the dev arguments: hud-launcher takes everything after "--" as CS2's.
    std::vector<std::string> arguments = {"--events", "--wait", "--player", FollowText(), demo};
    if (!StartChild(Job::Session, WithDevArguments(arguments), &error)) {
        g_session.Apply({kEventRefused, error});
        g_session.Finish(1);
        g_ui.phase = WindowPhase::Done;
    }
}

static void StartCleanup() {
    if (IsChildRunning()) {
        return;
    }
    g_ui.isCleanup = true;
    g_ui.isDetailsOpen = false;
    g_ui.about.clear();
    g_ui.note.clear();
    g_ui.mapName.clear();
    g_session = SessionView();
    g_ui.session = &g_session;
    g_ui.phase = WindowPhase::Busy;
    std::string error;
    if (!StartChild(Job::Cleanup, WithDevArguments({"--events", "--restore"}), &error)) {
        g_session.Apply({kEventRefused, error});
        g_session.Finish(1);
        g_ui.phase = WindowPhase::Done;
    }
}

static void StartTool(Job job, const std::vector<std::string>& arguments) {
    if (IsChildRunning()) {
        return;
    }
    std::string error;
    if (!StartChild(job, arguments, &error)) {
        g_ui.note = error;
    }
}

static int WaitForChild(int milliseconds) {
    int status = 0;
    for (int waited = 0; waited <= milliseconds; waited += 50) {
        pid_t result = waitpid(g_pid, &status, WNOHANG);
        if (result == g_pid) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        if (result < 0) {
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 1;
}

static void OnChildEnded() {
    int code = WaitForChild(kChildExitWaitMs);
    g_pid = 0;
    if (g_input >= 0) {
        close(g_input);
        g_input = -1;
    }
    Job job = g_job;
    g_job = Job::None;
    switch (job) {
        case Job::Session:
        case Job::Cleanup:
            g_session.Finish(code);
            g_ui.phase = WindowPhase::Done;
            if ((SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) == 0) {
                SDL_FlashWindow(g_window, SDL_FLASH_UNTIL_FOCUSED);
            }
            break;
        case Job::Settings:
            g_ui.note = g_jobLines.empty() || code == 0 ? "" : ParseEventLine(g_jobLines.back()).text;
            break;
        case Job::About: {
            std::string about;
            for (const std::string& line : g_jobLines) {
                about += ParseEventLine(line).text + "\n";
            }
            g_ui.about = about;
            break;
        }
        case Job::None:
            break;
    }
    RefreshChecks();
}

static void OnDemoGiven(const std::string& path);

static void OnWake() {
    std::vector<std::string> lines, given;
    bool hasEnded = false;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        lines.swap(g_lines);
        given.swap(g_given);
        hasEnded = g_hasOutputEnded;
        g_hasOutputEnded = false;
    }
    for (const std::string& line : lines) {
        g_jobLines.push_back(line);
        if (g_job == Job::Session || g_job == Job::Cleanup) {
            g_session.Apply(ParseEventLine(line));
        }
    }
    if (hasEnded && IsChildRunning()) {
        OnChildEnded();
    }
    for (const std::string& path : given) {
        OnDemoGiven(path);
    }
}

static void Give(const std::string& path) {
    {
        std::lock_guard<std::mutex> hold(g_lock);
        g_given.push_back(path);
    }
    Wake();
}

// SDL may call this on another thread.
static void SDLCALL OnPicked(void*, const char* const* files, int) {
    if (files != nullptr && files[0] != nullptr) {
        Give(files[0]);
    }
}

static void PickDemo() {
    static const SDL_DialogFileFilter kFilters[] = {{"Demos", "dem"}, {"All files", "*"}};
    std::string folder;
    if (!g_recent.empty()) {
        std::string last = Narrow(g_recent[0]);
        folder = last.substr(0, last.find_last_of('/') + 1);
    } else if (FILE* pipe =
                   popen(("'" + ExecutableFolder() + "/hud-launcher' --game-folder 2>/dev/null").c_str(), "r")) {
        // At first, where CS2 saves the demos of your matches.
        char line[4096];
        std::string root = fgets(line, sizeof(line), pipe) != nullptr ? line : "";
        pclose(pipe);
        while (!root.empty() && (root.back() == '\n' || root.back() == '\r')) {
            root.pop_back();
        }
        struct stat info;
        std::string replays = root + "/game/csgo/replays/";
        if (!root.empty() && stat(replays.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) {
            folder = replays;
        }
    }
    SDL_ShowOpenFileDialog(OnPicked, nullptr, g_window, kFilters, 2, folder.empty() ? nullptr : folder.c_str(), false);
}

static std::string FileUrl(const std::string& path) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string url = "file://";
    for (unsigned char c : path) {
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            url += (char)c;
        } else {
            url += '%';
            url += kHex[c >> 4];
            url += kHex[c & 15];
        }
    }
    return url;
}

static void OpenUrl(const std::string& url) { SDL_OpenURL(url.c_str()); }

static void CopyLog() {
    std::string text;
    for (const std::string& line : g_session.log) {
        text += line + "\n";
    }
    SDL_SetClipboardText(text.c_str());
}

static std::string RecordingsFolder() {
    std::string text, dirs;
    LauncherConfig config;
    if (ReadText(ConfigFolder() + "/hud-launcher.ini", &text)) {
        config = ParseLauncherConfig(text);
    }
    const char* home = getenv("HOME");
    const char* xdg = getenv("XDG_CONFIG_HOME");
    std::string configHome =
        xdg != nullptr && *xdg != '\0' ? xdg : std::string(home != nullptr ? home : "") + "/.config";
    ReadText(configHome + "/user-dirs.dirs", &dirs);
    return LinuxRecordingsFolder(config.recordings, home != nullptr ? home : "", dirs);
}

static void BackToReady() {
    g_ui.phase = WindowPhase::Ready;
    g_ui.note.clear();
    g_ui.session = nullptr;
    g_ui.isDetailsOpen = false;
    RefreshRecent();
    RefreshChecks();
}

static void Do(const UiResult& result) {
    switch (result.action) {
        case UiAction::OpenDemo:
            PickDemo();
            break;
        case UiAction::PlayRecent:
            if (result.index >= 0 && result.index < (int)g_recentShown.size()) {
                StartSession(Narrow(g_recentShown[result.index]));
            }
            break;
        case UiAction::PlayAgain:
            StartSession(g_demo);
            break;
        case UiAction::Back:
            BackToReady();
            break;
        case UiAction::RetryCleanup:
        case UiAction::CleanUp:
            StartCleanup();
            break;
        case UiAction::Cancel:
            SendCommand(kCommandStop);
            break;
        case UiAction::AnswerYes:
            SendCommand(kCommandYes);
            g_session.question.clear();
            break;
        case UiAction::AnswerNo:
            SendCommand(kCommandNo);
            g_session.question.clear();
            break;
        case UiAction::FollowChanged:
            SaveFollow();
            break;
        case UiAction::PanelSettings:
            StartTool(Job::Settings, WithDevArguments({"--events", "--settings"}));
            break;
        case UiAction::OpenDataFolder: {
            std::string error;
            CreateFolderTree(Widen(g_dataFolder), &error);
            OpenUrl(FileUrl(g_dataFolder));
            break;
        }
        case UiAction::About:
            StartTool(Job::About, {"--version"});
            break;
        case UiAction::OpenRecordings:
            OpenUrl(FileUrl(RecordingsFolder()));
            break;
        case UiAction::CopyLog:
            CopyLog();
            break;
        case UiAction::OpenYouTube:
            OpenUrl("https://www.youtube.com/@HOUNGOUNGAGNE69");
            break;
        case UiAction::OpenX:
            OpenUrl("https://x.com/kauffinger");
            break;
        case UiAction::None:
            break;
    }
}

static void OnDemoGiven(const std::string& path) {
    if (path.empty()) {
        SDL_RestoreWindow(g_window);
        SDL_RaiseWindow(g_window);
        return;
    }
    std::string full = Narrow(FullPath(Widen(path)));
    if (IsChildRunning()) {
        Remember(full);
        g_ui.note = "One demo at a time: " + FileName(full) + " waits in Recent.";
        return;
    }
    StartSession(full);
}

// One window: a second cs-demo-ui hands its demo to the first through this socket, then exits.
static std::string InstanceAddress() { return "cs-demo-ui-window-" + std::to_string(getuid()); }

static socklen_t AbstractAddress(sockaddr_un* address) {
    std::string name = InstanceAddress();
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
    memcpy(address->sun_path + 1, name.data(), name.size());
    return (socklen_t)(offsetof(sockaddr_un, sun_path) + 1 + name.size());
}

static bool HandToRunningWindow(const std::string& demo) {
    int other = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un address;
    socklen_t length = AbstractAddress(&address);
    if (other < 0 || connect(other, (sockaddr*)&address, length) != 0) {
        if (other >= 0) {
            close(other);
        }
        return false;
    }
    std::string path = demo.empty() ? "" : Narrow(FullPath(Widen(demo)));
    ssize_t written = write(other, path.data(), path.size());
    (void)written;
    close(other);
    return true;
}

static void ListenForOthers() {
    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un address;
    socklen_t length = AbstractAddress(&address);
    if (listener < 0 || bind(listener, (sockaddr*)&address, length) != 0 || listen(listener, 4) != 0) {
        if (listener >= 0) {
            close(listener);
        }
        return;
    }
    g_listener = listener;
    std::thread([listener] {
        while (true) {
            int other = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
            if (other < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return;
            }
            timeval timeout = {2, 0};
            setsockopt(other, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            std::string path;
            char buffer[1024];
            ssize_t read;
            while ((read = recv(other, buffer, sizeof(buffer), 0)) > 0 && path.size() < 65536) {
                path.append(buffer, (size_t)read);
            }
            close(other);
            Give(path);
        }
    }).detach();
}

// A window that is closing takes no more demos: a new cs-demo-ui opens its own window instead.
static void StopListening() {
    int listener = g_listener.exchange(-1);
    if (listener >= 0) {
        shutdown(listener, SHUT_RDWR);
    }
}

static constexpr uint64_t kFnv1aOffsetBasis = 14695981039346656037ull;
static constexpr uint64_t kFnv1aPrime = 1099511628211ull;

static uint64_t DrawHash(const ImDrawData* data) {
    uint64_t hash = kFnv1aOffsetBasis;
    auto mix = [&hash](const void* bytes, size_t size) {
        const unsigned char* p = (const unsigned char*)bytes;
        for (size_t i = 0; i < size; i++) {
            hash = (hash ^ p[i]) * kFnv1aPrime;
        }
    };
    for (int n = 0; n < data->CmdListsCount; n++) {
        const ImDrawList* list = data->CmdLists[n];
        mix(list->VtxBuffer.Data, (size_t)list->VtxBuffer.Size * sizeof(ImDrawVert));
        mix(list->IdxBuffer.Data, (size_t)list->IdxBuffer.Size * sizeof(ImDrawIdx));
    }
    return hash;
}

static void Render() {
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    UiResult result = DrawWindowUi(&g_ui);
    ImGui::Render();
    uint64_t hash = DrawHash(ImGui::GetDrawData());
    if (hash != g_lastDrawHash && g_settleFrames < 30) {
        g_framesLeft = g_framesLeft > 0 ? g_framesLeft : 1;
        g_settleFrames++;
    }
    g_lastDrawHash = hash;
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(g_window, &width, &height);
    glViewport(0, 0, width, height);
    glClearColor(14.f / 255.f, 16.f / 255.f, 19.f / 255.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    SDL_GL_SwapWindow(g_window);
    Do(result);
}

// The size of one of window_ui's DIPs in window points: the desktop's scale, without the pixel density that SDL and
// ImGui already handle.
static float ContentScale() {
    float density = SDL_GetWindowPixelDensity(g_window);
    float scale = SDL_GetWindowDisplayScale(g_window);
    return density > 0.f && scale > 0.f ? scale / density : 1.f;
}

static void FitWindow() {
    SDL_SetWindowSize(g_window, (int)(kWindowWidthDips * g_scale), (int)(kWindowHeightDips * g_scale));
}

int main(int argc, char** argv) {
    std::vector<std::string> demos;
    for (int i = 1; i < argc; i++) {
        std::string argument = argv[i];
        if (argument == "--version") {
            printf("cs-demo-ui " HUD_VERSION " (Linux)\n");
            return 0;
        }
        if (argument.rfind("file://", 0) == 0) {
            argument = argument.substr(7);
        }
        if (!argument.empty() && argument[0] != '-') {
            demos.push_back(argument);
        }
    }
    if (HandToRunningWindow(demos.empty() ? "" : demos[0])) {
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    g_dataFolder = Narrow(HudDataFolder());

    SDL_SetHint(SDL_HINT_APP_ID, "cs-demo-ui");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "cs-demo-ui: can't open a window: %s\n", SDL_GetError());
        return 1;
    }
    g_wakeEvent = SDL_RegisterEvents(1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    g_window = SDL_CreateWindow("cs-demo-ui", (int)kWindowWidthDips, (int)kWindowHeightDips,
                                SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (g_window == nullptr) {
        fprintf(stderr, "cs-demo-ui: can't open a window: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GLContext gl = SDL_GL_CreateContext(g_window);
    if (gl == nullptr) {
        fprintf(stderr, "cs-demo-ui: OpenGL 3 isn't available: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_MakeCurrent(g_window, gl);
    SDL_GL_SetSwapInterval(1);
    g_scale = ContentScale();
    FitWindow();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    SetUpWindowFonts();
    SetUpWindowStyle(g_scale);
    ImGui_ImplSDL3_InitForOpenGL(g_window, gl);
    ImGui_ImplOpenGL3_Init("#version 130");

    std::string recentText;
    if (ReadText(RecentPath(), &recentText)) {
        g_recent = ParseRecent(recentText);
    }
    LoadFollow();
    RefreshRecent();
    RefreshChecks();
    ListenForOthers();
    SDL_ShowWindow(g_window);
    for (size_t i = demos.size(); i-- > 1;) {
        AddRecent(&g_recent, FullPath(Widen(demos[i])));
    }
    if (!demos.empty()) {
        OnDemoGiven(demos[0]);
    }

    bool isRunning = true;
    bool isMinimized = false;
    Uint64 lastChecks = SDL_GetTicks();
    while (isRunning) {
        bool isTyping = io.WantTextInput;
        Sint32 timeout = g_framesLeft > 0 ? 0 : (isTyping ? 50 : (Sint32)kChecksMilliseconds);
        SDL_Event event;
        bool hasEvent = SDL_WaitEventTimeout(&event, timeout);
        while (hasEvent) {
            g_framesLeft = 3;
            g_settleFrames = 0;
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == g_wakeEvent) {
                OnWake();
            } else {
                switch (event.type) {
                    case SDL_EVENT_QUIT:
                        // Logout or a signal: ask the launcher to stop, so the line leaves gameinfo.gi in time.
                        StopListening();
                        if (IsChildRunning()) {
                            SendCommand(kCommandStop);
                            WaitForChild(kQuitStopWaitMs);
                        }
                        isRunning = false;
                        break;
                    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                        if (g_job == Job::Session || g_job == Job::Cleanup) {
                            SDL_MinimizeWindow(g_window);
                        } else {
                            StopListening();
                            isRunning = false;
                        }
                        break;
                    case SDL_EVENT_WINDOW_MINIMIZED:
                        isMinimized = true;
                        break;
                    case SDL_EVENT_WINDOW_RESTORED:
                    case SDL_EVENT_WINDOW_SHOWN:
                        isMinimized = false;
                        break;
                    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: {
                        float scale = ContentScale();
                        if (scale != g_scale) {
                            g_scale = scale;
                            SetUpWindowStyle(g_scale);
                            FitWindow();
                        }
                        break;
                    }
                    case SDL_EVENT_DROP_FILE:
                        if (event.drop.data != nullptr) {
                            OnDemoGiven(event.drop.data);
                            RefreshRecent();
                        }
                        break;
                    default:
                        break;
                }
            }
            hasEvent = SDL_PollEvent(&event);
        }
        if (SDL_GetTicks() - lastChecks >= kChecksMilliseconds) {
            lastChecks = SDL_GetTicks();
            if (g_ui.phase == WindowPhase::Ready && !IsChildRunning()) {
                RefreshChecks();
            }
        }
        if (!isRunning || isMinimized || (g_framesLeft == 0 && !isTyping)) {
            continue;
        }
        g_framesLeft = g_framesLeft > 0 ? g_framesLeft - 1 : 0;
        Render();
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(g_window);
    SDL_Quit();
    return 0;
}
