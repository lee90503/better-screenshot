#include "game-detector.hpp"
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <sstream>

#pragma comment(lib, "version.lib")
#pragma comment(lib, "psapi.lib")

std::string sanitize_filename(const std::string &raw) {
    std::string out = raw;
    const std::string invalid = "\\/:*?\"<>|";
    for (char &c : out) {
        if (invalid.find(c) != std::string::npos || static_cast<unsigned char>(c) < 32) {
            c = '_';
        }
    }
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    return out;
}

static std::string wide_to_utf8(const std::wstring &wstr) {
    if (wstr.empty()) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string str(size - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, &str[0], size, nullptr, nullptr);
    return str;
}

static std::wstring utf8_to_wide(const std::string &str) {
    if (str.empty()) return L"";
    int size = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
    std::wstring wstr(size - 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, &wstr[0], size);
    return wstr;
}

static std::string get_friendly_exe_name(const std::wstring &exe_path, const std::string &exe_filename) {
    DWORD handle = 0;
    DWORD ver_size = GetFileVersionInfoSizeW(exe_path.c_str(), &handle);
    if (ver_size > 0) {
        std::vector<BYTE> ver_data(ver_size);
        if (GetFileVersionInfoW(exe_path.c_str(), handle, ver_size, ver_data.data())) {
            struct LANGANDCODEPAGE { WORD wLanguage; WORD wCodePage; } *lpTranslate;
            UINT cbTranslate = 0;
            if (VerQueryValueW(ver_data.data(), L"\\VarFileInfo\\Translation", (LPVOID*)&lpTranslate, &cbTranslate) && cbTranslate >= sizeof(LANGANDCODEPAGE)) {
                wchar_t sub_block[64];
                LPVOID buffer = nullptr;
                UINT len = 0;

                swprintf_s(sub_block, L"\\StringFileInfo\\%04x%04x\\FileDescription", lpTranslate[0].wLanguage, lpTranslate[0].wCodePage);
                if (VerQueryValueW(ver_data.data(), sub_block, &buffer, &len) && len > 1) {
                    std::string desc = sanitize_filename(wide_to_utf8(static_cast<wchar_t*>(buffer)));
                    if (!desc.empty()) return desc;
                }

                swprintf_s(sub_block, L"\\StringFileInfo\\%04x%04x\\ProductName", lpTranslate[0].wLanguage, lpTranslate[0].wCodePage);
                if (VerQueryValueW(ver_data.data(), sub_block, &buffer, &len) && len > 1) {
                    std::string prod = sanitize_filename(wide_to_utf8(static_cast<wchar_t*>(buffer)));
                    if (!prod.empty()) return prod;
                }
            }
        }
    }
    size_t dot = exe_filename.rfind('.');
    std::string base = (dot != std::string::npos) ? exe_filename.substr(0, dot) : exe_filename;
    return sanitize_filename(base);
}

static bool is_excluded(const std::string &exe_name, const std::string &csv) {
    std::string lower_exe = exe_name;
    std::transform(lower_exe.begin(), lower_exe.end(), lower_exe.begin(), ::tolower);

    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item.erase(0, item.find_first_not_of(" \t"));
        item.erase(item.find_last_not_of(" \t") + 1);
        std::transform(item.begin(), item.end(), item.begin(), ::tolower);
        if (!item.empty() && item == lower_exe) return true;
    }
    return false;
}

static std::wstring find_exe_path_by_name(const std::string &target_exe) {
    std::wstring w_target = utf8_to_wide(target_exe);
    std::transform(w_target.begin(), w_target.end(), w_target.begin(), ::towlower);

    DWORD procs[1024], needed;
    if (!EnumProcesses(procs, sizeof(procs), &needed)) return L"";
    unsigned int count = needed / sizeof(DWORD);

    for (unsigned int i = 0; i < count; i++) {
        if (procs[i] == 0) continue;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, procs[i]);
        if (hProc) {
            wchar_t path[MAX_PATH];
            DWORD size = MAX_PATH;
            if (QueryFullProcessImageNameW(hProc, 0, path, &size)) {
                std::wstring full_path(path);
                size_t slash = full_path.find_last_of(L"\\/");
                std::wstring fname = (slash != std::wstring::npos) ? full_path.substr(slash + 1) : full_path;
                std::transform(fname.begin(), fname.end(), fname.begin(), ::towlower);
                if (fname == w_target) {
                    CloseHandle(hProc);
                    return full_path;
                }
            }
            CloseHandle(hProc);
        }
    }
    return L"";
}

struct EnumData {
    const GameDetectConfig *cfg;
    std::string found_game;
};

static bool check_scene_item(obs_scene_t *, obs_sceneitem_t *item, void *param) {
    auto *data = static_cast<EnumData*>(param);
    if (!data->found_game.empty()) return false;
    if (!obs_sceneitem_visible(item)) return true;

    obs_source_t *src = obs_sceneitem_get_source(item);
    const char *id = obs_source_get_unversioned_id(src);
    if (!id) return true;

    if (strcmp(id, "game_capture") == 0 || strcmp(id, "window_capture") == 0) {
        obs_data_t *settings = obs_source_get_settings(src);
        const char *win_str = obs_data_get_string(settings, "window");
        if (win_str && *win_str) {
            std::string s(win_str);
            size_t last_colon = s.rfind(':');
            if (last_colon != std::string::npos) {
                std::string exe_name = s.substr(last_colon + 1);
                if (!exe_name.empty() && !is_excluded(exe_name, data->cfg->exclusions_csv)) {
                    static std::string cached_exe;
                    static std::string cached_friendly_name;
                    if (exe_name == cached_exe && !cached_friendly_name.empty()) {
                        data->found_game = cached_friendly_name;
                    } else {
                        std::wstring full_path = find_exe_path_by_name(exe_name);
                        std::string friendly = !full_path.empty()
                            ? get_friendly_exe_name(full_path, exe_name)
                            : sanitize_filename(exe_name.substr(0, exe_name.rfind('.')));
                        cached_exe = exe_name;
                        cached_friendly_name = friendly;
                        data->found_game = friendly;
                    }
                }
            }
        }
        obs_data_release(settings);
    }
    return data->found_game.empty();
}

std::string detect_current_game_name(const GameDetectConfig &cfg) {
    obs_source_t *scene_src = obs_frontend_get_current_scene();
    if (!scene_src) return sanitize_filename(cfg.fallback_name);

    obs_scene_t *scene = obs_scene_from_source(scene_src);
    EnumData data{ &cfg, "" };
    if (scene) {
        obs_scene_enum_items(scene, check_scene_item, &data);
    }
    obs_source_release(scene_src);

    if (!data.found_game.empty()) return data.found_game;
    return sanitize_filename(cfg.fallback_name);
}
