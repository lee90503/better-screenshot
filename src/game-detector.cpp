#include "game-detector.hpp"
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <algorithm>
#include <cstring>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "version.lib")
#pragma comment(lib, "psapi.lib")
#endif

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

#ifdef _WIN32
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
                    // 過濾掉 Unreal Engine 等通用引擎預設描述
                    if (!desc.empty() && desc != "Unreal Engine" && desc != "Client-Win64-Shipping") return desc;
                }

                swprintf_s(sub_block, L"\\StringFileInfo\\%04x%04x\\ProductName", lpTranslate[0].wLanguage, lpTranslate[0].wCodePage);
                if (VerQueryValueW(ver_data.data(), sub_block, &buffer, &len) && len > 1) {
                    std::string prod = sanitize_filename(wide_to_utf8(static_cast<wchar_t*>(buffer)));
                    if (!prod.empty() && prod != "Unreal Engine" && prod != "Client-Win64-Shipping") return prod;
                }
            }
        }
    }
    size_t dot = exe_filename.rfind('.');
    std::string base = (dot != std::string::npos) ? exe_filename.substr(0, dot) : exe_filename;
    return sanitize_filename(base);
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
#endif

static bool is_excluded(const std::string &exe_name, const std::string &csv) {
    std::string lower_exe = exe_name;
    std::transform(lower_exe.begin(), lower_exe.end(), lower_exe.begin(), ::tolower);

    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item.erase(0, item.find_first_not_of(" \t"));
        size_t last = item.find_last_not_of(" \t");
        if (last != std::string::npos) item.erase(last + 1);
        std::transform(item.begin(), item.end(), item.begin(), ::tolower);
        if (!item.empty() && item == lower_exe) return true;
    }
    return false;
}

static bool is_generic_engine_exe(const std::string &exe_name) {
    std::string lower = exe_name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower.find("-win64-shipping.exe") != std::string::npos ||
           lower.find("-win32-shipping.exe") != std::string::npos ||
           lower == "game.exe" || lower == "client.exe" || lower == "launcher.exe";
}

static std::string resolve_friendly_name(const std::string &exe_name, const std::string &window_title) {
    static std::string cached_key;
    static std::string cached_friendly_name;
    std::string key = exe_name + "|" + window_title;
    if (key == cached_key && !cached_friendly_name.empty()) {
        return cached_friendly_name;
    }

    size_t dot = exe_name.rfind('.');
    std::string base = (dot != std::string::npos) ? exe_name.substr(0, dot) : exe_name;
    std::string friendly = sanitize_filename(base);

#ifdef _WIN32
    std::wstring full_path = find_exe_path_by_name(exe_name);
    if (!full_path.empty()) {
        friendly = get_friendly_exe_name(full_path, exe_name);
    }
#endif

    // 若解析結果仍是通用引擎名稱 (如 Client-Win64-Shipping)，優先改用視窗標題
    if ((is_generic_engine_exe(exe_name) || friendly == base) && !window_title.empty()) {
        std::string clean_title = sanitize_filename(window_title);
        if (!clean_title.empty()) {
            friendly = clean_title;
        }
    }

    cached_key = key;
    cached_friendly_name = friendly;
    return friendly;
}

struct EnumData {
    const GameDetectConfig *cfg;
    std::string found_game;
    bool found_is_game_capture = false;
};

static void check_source(obs_source_t *src, EnumData *data) {
    if (data->found_is_game_capture) return;
    const char *id = obs_source_get_unversioned_id(src);
    if (!id) return;

    const bool is_game = strcmp(id, "game_capture") == 0;
    if (!is_game && strcmp(id, "window_capture") != 0 && strcmp(id, "xcomposite_input") != 0)
        return;

    std::string exe_name;
    std::string win_title;
    bool is_actively_hooked = false;

    // 1. 只抓取目前 OBS 確實有掛載成功的執行中視窗 (hooked == true)
    proc_handler_t *ph = obs_source_get_proc_handler(src);
    if (ph) {
        calldata_t cd = {};
        if (proc_handler_call(ph, "get_hooked", &cd) && calldata_bool(&cd, "hooked")) {
            is_actively_hooked = true;
            const char *exec = calldata_string(&cd, "executable");
            if (!exec || !*exec) exec = calldata_string(&cd, "class");
            if (exec && *exec) exe_name = exec;

            const char *title = calldata_string(&cd, "title");
            if (!title || !*title) title = calldata_string(&cd, "name");
            if (title && *title) win_title = title;
        }
        calldata_free(&cd);
    }

    // 若該來源目前根本沒有遊戲在跑 (未 hook)，直接跳過，避免抓到其他沒開的遊戲！
    if (!is_actively_hooked || exe_name.empty()) return;

    if (!is_excluded(exe_name, data->cfg->exclusions_csv)) {
        if (data->found_game.empty() || is_game) {
            data->found_game = resolve_friendly_name(exe_name, win_title);
            data->found_is_game_capture = is_game;
        }
    }
}

std::string detect_current_game_name(const GameDetectConfig &cfg) {
    obs_source_t *scene_src = obs_frontend_get_current_scene();
    if (!scene_src) return sanitize_filename(cfg.fallback_name);

    EnumData data{ &cfg, "", false };
    obs_source_enum_active_tree(
        scene_src,
        [](obs_source_t *, obs_source_t *child, void *param) {
            check_source(child, static_cast<EnumData *>(param));
        },
        &data);
    obs_source_release(scene_src);

    if (!data.found_game.empty()) return data.found_game;
    return sanitize_filename(cfg.fallback_name);
}
