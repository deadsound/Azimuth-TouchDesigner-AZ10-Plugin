// SPDX-License-Identifier: MIT
// UTF-8 paths and 64-bit seeks on every platform.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#ifdef _WIN32
#include <windows.h>
inline std::wstring az_wide(const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
#endif
inline FILE *az_open_file(const std::string &path, bool write) {
#ifdef _WIN32
    return _wfopen(az_wide(path).c_str(), write ? L"wb" : L"rb");
#else
    return std::fopen(path.c_str(), write ? "wb" : "rb");
#endif
}
inline bool az_seek_file(FILE *f, int64_t pos) {
#ifdef _WIN32
    return _fseeki64(f, pos, SEEK_SET) == 0;
#else
    return fseeko(f, pos, SEEK_SET) == 0;
#endif
}
