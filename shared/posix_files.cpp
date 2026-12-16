// win_files.h on Linux. Paths stay std::wstring so the shared code reads the same on both platforms; on Linux a
// wchar_t is a UTF-32 code point and paths are UTF-8 bytes.

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "hud_contract.h"
#include "win_files.h"

std::wstring Widen(const std::string& utf8) {
    std::wstring wide;
    wide.reserve(utf8.size());
    size_t i = 0;
    while (i < utf8.size()) {
        unsigned char c = (unsigned char)utf8[i];
        int extra = c < 0x80 ? 0 : (c >> 5) == 0x6 ? 1 : (c >> 4) == 0xE ? 2 : (c >> 3) == 0x1E ? 3 : -1;
        if (extra < 0) {
            // Not UTF-8: keep the byte so the path still round-trips through Narrow.
            wide.push_back((wchar_t)c);
            i++;
            continue;
        }
        uint32_t point = extra == 0 ? c : (c & (0x3F >> extra));
        bool ok = true;
        for (int k = 1; k <= extra; k++) {
            if (i + k >= utf8.size() || ((unsigned char)utf8[i + k] >> 6) != 0x2) {
                ok = false;
                break;
            }
            point = (point << 6) | ((unsigned char)utf8[i + k] & 0x3F);
        }
        if (!ok) {
            wide.push_back((wchar_t)c);
            i++;
            continue;
        }
        wide.push_back((wchar_t)point);
        i += extra + 1;
    }
    return wide;
}

std::wstring WidenCLibraryPath(const std::string& path) { return Widen(path); }

std::string Narrow(const std::wstring& wide) {
    std::string utf8;
    utf8.reserve(wide.size());
    for (wchar_t w : wide) {
        uint32_t c = (uint32_t)w;
        if (c < 0x80) {
            utf8.push_back((char)c);
        } else if (c < 0x800) {
            utf8.push_back((char)(0xC0 | (c >> 6)));
            utf8.push_back((char)(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            utf8.push_back((char)(0xE0 | (c >> 12)));
            utf8.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            utf8.push_back((char)(0x80 | (c & 0x3F)));
        } else {
            utf8.push_back((char)(0xF0 | (c >> 18)));
            utf8.push_back((char)(0x80 | ((c >> 12) & 0x3F)));
            utf8.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            utf8.push_back((char)(0x80 | (c & 0x3F)));
        }
    }
    return utf8;
}

std::string ErrorText(unsigned long error) {
    return std::string(strerror((int)error)) + " (error " + std::to_string(error) + ")";
}

std::wstring GetEnv(const wchar_t* name) {
    const char* value = getenv(Narrow(name).c_str());
    return value != nullptr ? Widen(value) : L"";
}

// $XDG_STATE_HOME/cs-demo-ui, ~/.local/state/cs-demo-ui by default.
std::wstring HudDataFolder() {
    std::wstring state = GetEnv(L"XDG_STATE_HOME");
    if (state.empty()) {
        std::wstring home = GetEnv(L"HOME");
        if (home.empty()) {
            return L"";
        }
        state = home + L"/.local/state";
    }
    return state + L"/" + Widen(kHudDataFolder);
}

static bool StatMode(const std::wstring& path, mode_t* mode) {
    struct stat info;
    if (stat(Narrow(path).c_str(), &info) != 0) {
        return false;
    }
    *mode = info.st_mode;
    return true;
}

bool FileExists(const std::wstring& path) {
    mode_t mode;
    return StatMode(path, &mode) && !S_ISDIR(mode);
}

bool DirectoryExists(const std::wstring& path) {
    mode_t mode;
    return StatMode(path, &mode) && S_ISDIR(mode);
}

std::wstring FullPath(const std::wstring& path) {
    std::string narrow = Narrow(path);
    std::string full;
    if (!narrow.empty() && narrow[0] == '/') {
        full = narrow;
    } else {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof(cwd)) == nullptr) {
            return path;
        }
        full = std::string(cwd) + "/" + narrow;
    }
    while (full.size() > 1 && full.back() == '/') {
        full.pop_back();
    }
    return Widen(full);
}

bool CreateFolderTree(const std::wstring& path, std::string* error) {
    std::string full = Narrow(FullPath(path));
    int failure = ENOENT;
    for (size_t i = 1; i <= full.size(); i++) {
        if (i == full.size() || full[i] == '/') {
            std::string prefix = full.substr(0, i);
            if (mkdir(prefix.c_str(), 0755) != 0 && errno != EEXIST) {
                failure = errno;
            }
        }
    }
    if (!DirectoryExists(Widen(full))) {
        *error = "can't create " + full + ": " + ErrorText(failure);
        return false;
    }
    return true;
}

static bool WriteAndRename(const std::wstring& path, const std::wstring& tempPath, const std::string& bytes,
                           bool isReplacing, bool* alreadyThere, std::string* error) {
    std::string target = Narrow(path);
    std::string temp = Narrow(tempPath);
    int file = open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (file < 0) {
        *error = "can't create " + temp + ": " + ErrorText(errno);
        return false;
    }
    size_t done = 0;
    bool ok = true;
    while (ok && done < bytes.size()) {
        ssize_t written = write(file, bytes.data() + done, bytes.size() - done);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        ok = written > 0;
        if (ok) {
            done += (size_t)written;
        }
    }
    ok = ok && fsync(file) == 0;
    int writeError = errno;
    close(file);
    if (!ok) {
        unlink(temp.c_str());
        *error = "can't write " + temp + ": " + ErrorText(writeError);
        return false;
    }
    // rename() replaces silently; link() then unlink() fails when the target exists, which is what a new file needs.
    int result = isReplacing ? rename(temp.c_str(), target.c_str()) : link(temp.c_str(), target.c_str());
    int moveError = errno;
    if (!isReplacing || result != 0) {
        unlink(temp.c_str());
    }
    if (result != 0) {
        if (alreadyThere != nullptr) {
            *alreadyThere = moveError == EEXIST;
        }
        *error = (isReplacing ? "can't replace " : "can't create ") + target + ": " + ErrorText(moveError);
        return false;
    }
    return true;
}

bool WriteFileAtomic(const std::wstring& path, const std::wstring& tempPath, const std::string& bytes,
                     std::string* error) {
    return WriteAndRename(path, tempPath, bytes, true, nullptr, error);
}

bool WriteNewFileAtomic(const std::wstring& path, const std::wstring& tempPath, const std::string& bytes,
                        bool* alreadyThere, std::string* error) {
    *alreadyThere = false;
    return WriteAndRename(path, tempPath, bytes, false, alreadyThere, error);
}
