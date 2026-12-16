#include "recent.h"

#include <cstdint>
#include <cstring>
#include <cwchar>

#include "demo_kind.h"
#include "win_files.h"

// Windows paths ignore case; Linux paths don't.
static bool SamePath(const std::wstring& a, const std::wstring& b) {
#ifdef _WIN32
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
#else
    return a == b;
#endif
}

std::vector<std::wstring> ParseRecent(const std::string& text) {
    std::vector<std::wstring> demos;
    size_t start = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            std::wstring demo = Widen(line);
            bool isThere = false;
            for (const std::wstring& known : demos) {
                isThere = isThere || SamePath(known, demo);
            }
            if (!isThere && demos.size() < kRecentDemos) {
                demos.push_back(demo);
            }
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return demos;
}

std::string FormatRecent(const std::vector<std::wstring>& demos) {
    std::string text;
    for (const std::wstring& demo : demos) {
        text += Narrow(demo) + "\n";
    }
    return text;
}

void AddRecent(std::vector<std::wstring>* demos, const std::wstring& demo, size_t keep) {
    for (size_t i = 0; i < demos->size(); i++) {
        if (SamePath((*demos)[i], demo)) {
            demos->erase(demos->begin() + (ptrdiff_t)i);
            break;
        }
    }
    demos->insert(demos->begin(), demo);
    if (demos->size() > keep) {
        demos->resize(keep);
    }
}

namespace {

bool ReadVarint(const std::string& bytes, size_t* at, uint64_t* value) {
    *value = 0;
    for (int shift = 0; shift < 64 && *at < bytes.size(); shift += 7) {
        uint8_t byte = (uint8_t)bytes[(*at)++];
        *value |= (uint64_t)(byte & 0x7F) << shift;
        if ((byte & 0x80) == 0) {
            return true;
        }
    }
    return false;
}

// CDemoFileHeader's map_name is field 5.
constexpr uint64_t kMapNameField = 5;
constexpr uint64_t kDemFileHeader = 1;
constexpr uint64_t kDemIsCompressed = 64;
constexpr size_t kCs2FirstMessage = kDemoMagicBytes + 2 * sizeof(int32_t);

std::string Cs2MapName(const std::string& bytes) {
    size_t at = kCs2FirstMessage;
    uint64_t command = 0, tick = 0, size = 0;
    if (!ReadVarint(bytes, &at, &command) || !ReadVarint(bytes, &at, &tick) || !ReadVarint(bytes, &at, &size) ||
        (command & kDemIsCompressed) != 0 || command != kDemFileHeader) {
        return "";
    }
    size_t end = at + (size_t)size < bytes.size() ? at + (size_t)size : bytes.size();
    while (at < end) {
        uint64_t key = 0;
        if (!ReadVarint(bytes, &at, &key)) {
            return "";
        }
        uint64_t field = key >> 3, wire = key & 7;
        uint64_t value = 0;
        if (wire == 0) {
            if (!ReadVarint(bytes, &at, &value)) {
                return "";
            }
        } else if (wire == 2) {
            if (!ReadVarint(bytes, &at, &value) || at + value > end) {
                return "";
            }
            if (field == kMapNameField) {
                return bytes.substr(at, (size_t)value);
            }
            at += (size_t)value;
        } else if (wire == 1) {
            at += 8;
        } else if (wire == 5) {
            at += 4;
        } else {
            return "";
        }
    }
    return "";
}

}  // namespace

std::string DemoMapName(const std::string& start) {
    switch (DemoGameOf(start)) {
        case DemoGame::Cs2:
            return Cs2MapName(start);
        case DemoGame::Csgo: {
            std::string field = start.substr(kSource1MapOffset, kSource1PathBytes);
            return field.substr(0, field.find('\0'));
        }
        default:
            return "";
    }
}
