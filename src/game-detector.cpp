#include "game-detector.hpp"
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <algorithm>
#include <cstring>
#include <sstream>
#include <vector>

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

static bool is_generic_engine_exe(const std::string &exe_name) {
    std::string lower = exe_name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower.find("-win64-shipping.exe") != std::string::npos ||
           lower.find("-win32-shipping.exe") != std::string::npos ||
           lower == "game.exe" || lower == "client.exe" || lower == "launcher.exe";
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

// 模仿 Hadowplay 邏輯：從執行檔完整路徑往上回溯，過濾掉 Binaries/Win64/Client/Game 等子資料夾，取出真正的遊戲資料夾名稱
static std::string extract_game_folder_from_path(const std::wstring &exe_path) {
    std::vector<std::string> parts;
    std::string utf8_path = wide_to_utf8(exe_path);
    std::stringstream ss(utf8_path);
    std::string segment;
    while (std::getline(ss, segment, '\\')) {
        if (!segment.empty()) parts.push_back(segment);
    }
    if (parts.size() < 2) return "";

    // 移除最後一項 (.exe 檔名)，從最靠近執行檔的資料夾開始往回找
    parts.pop_back();

    auto is_ignored_dir = [](const std::string &dir) -> bool {
        std::string lower = dir;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        return lower == "win64" || lower == "win32" || lower == "binaries" ||
               lower == "client" || lower == "game" || lower == "engine" ||
               lower == "bin" || lower == "x64" || lower == "x86" ||
               lower == "shipping" || lower == "retail" || lower == "release" ||
               lower == "common" || lower == "steamapps" || lower == "games" ||
               lower == "program files" || lower == "program files (x86)" ||
               (lower.size() == 2 && lower[1] == ':');
    };

    for (int i = static_cast<int>(parts.size()) - 1; i >= 0; --i) {
        std::string dir = parts[i];
        if (is_ignored_dir(dir)) continue;

        // 若遇到像 "Wuthering Waves Game" 這種帶有 " Game" 後綴的資料夾，自動去掉後綴使其與 Hadowplay 完全一致
        if (dir.size() > 5 && dir.substr(dir.size() - 5) == " Game") {
            dir = dir.substr(0, dir.size() - 5);
        }
        std::string clean = sanitize_filename(dir);
        if (!clean.empty()) return clean;
    }
    return "";
}

static std::string get_friendly_exe_name(const std::wstring &exe_path, const std::string &exe_filename) {
    // 1. 若為通用引擎執行檔 (如 Client-Win64-Shipping.exe)，優先仿照 Hadowplay 從安裝路徑提取英文遊戲名稱
    if (is_generic_engine_exe(exe_filename)) {
        std::string folder_name = extract_game_folder_from_path(exe_path);
        if (!folder_name.empty()) return folder_name;
    }

    // 2. 讀取 .exe 內建的 FileDescription 或 ProductName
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

    // 3. 若依然沒有描述，再嘗試從安裝資料夾名稱提取
    std::string fallback_folder = extract_game_folder_from_path(exe_path);
    if (!fallback_folder.empty() && !is_generic_engine_exe(exe_filename)) {
        // 保留一般遊戲的 exe 名稱作為次要選擇
    } else if (!fallback_folder.empty()) {
        return fallback_folder;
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

static std::string apply_hado_aliases(const std::string &name) {
    // 常見遊戲中英文別名對照，確保與 Hadowplay 完全一致
    if (name == "\xE9\xB3\xB4\xE6\xBD\xAE") return "Wuthering Waves"; // 鳴潮
    if (name == "\xE5\x8E\x9F\xE7\xA5\x9E") return "Genshin Impact";   // 原神
    if (name == "\xE5\xB4\xA9\xE5\xA3\x9E\xEF\xBC\x9A\xE6\x98\x9F\xE7\xA9\xB9\xE9\x90\xB5\xE9\x81\x93") return "Honkai: Star Rail";
    if (name == "\xE7\xB5\x95\xE5\x8D\x80\xE9\x9B\xB6") return "Zenless Zone Zero"; // 絕區零
    return name;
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

    // 若依然是通用引擎名稱 (例如權限不足沒抓到安裝路徑)，才退回使用視窗標題
    if ((is_generic_engine_exe(exe_name) || friendly == base) && !window_title.empty()) {
        std::string clean_title = sanitize_filename(window_title);
        if (!clean_title.empty()) {
            friendly = clean_title;
        }
    }

    friendly = sanitize_filename(apply_hado_aliases(friendly));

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
