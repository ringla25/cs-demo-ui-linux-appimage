#pragma once

#include <string>

std::wstring Widen(const std::string& utf8);
std::string Narrow(const std::wstring& wide);
std::wstring WidenCLibraryPath(const std::string& path);
std::string ErrorText(unsigned long error);

std::wstring GetEnv(const wchar_t* name);
std::wstring HudDataFolder();

bool FileExists(const std::wstring& path);
bool DirectoryExists(const std::wstring& path);
std::wstring FullPath(const std::wstring& path);
bool CreateFolderTree(const std::wstring& path, std::string* error);

bool WriteFileAtomic(const std::wstring& path, const std::wstring& tempPath, const std::string& bytes,
                     std::string* error);
// A path as the C library opens it: wide on Windows, UTF-8 bytes elsewhere.
#ifdef _WIN32
inline const wchar_t* HudPathArg(const std::wstring& path) { return path.c_str(); }
#else
struct HudNarrowPath {
    std::string bytes;
    operator const char*() const { return bytes.c_str(); }
};
inline HudNarrowPath HudPathArg(const std::wstring& path) { return {Narrow(path)}; }
#endif

bool WriteNewFileAtomic(const std::wstring& path, const std::wstring& tempPath, const std::string& bytes,
                        bool* alreadyThere, std::string* error);
