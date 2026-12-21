#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOGDI
#define NOGDI
#endif
#include <curl/curl.h>
#include <windows.h>
#include <ctime>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

inline time_t timegm(struct tm* value) {
    return _mkgmtime(value);
}

inline struct tm* gmtime_r(const time_t* time, struct tm* result) {
    return gmtime_s(result, time) == 0 ? result : nullptr;
}

inline int mkdir(const char* path, int) {
    return _mkdir(path);
}

inline char* strptime(const char* text, const char* format, struct tm* value) {
    *value = {};
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    input >> std::get_time(value, format);
    return input.fail() ? nullptr : const_cast<char*>(text);
}

inline CURL* msa_curl_easy_init() {
    CURL* curl = curl_easy_init();
    if (curl == nullptr)
        return curl;
    char path[MAX_PATH];
    DWORD size = GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (size == 0 || size >= MAX_PATH)
        return curl;
    std::string bundle(path, size);
    bundle.resize(bundle.find_last_of("\\/") + 1);
    bundle += "ca-bundle.crt";
    if (GetFileAttributesA(bundle.c_str()) != INVALID_FILE_ATTRIBUTES)
        curl_easy_setopt(curl, CURLOPT_CAINFO, bundle.c_str());
    return curl;
}

#define curl_easy_init msa_curl_easy_init
