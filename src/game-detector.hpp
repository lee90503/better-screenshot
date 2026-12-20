#pragma once
#include <string>
#include <vector>
#include <obs.h>

struct GameDetectConfig {
    bool auto_subfolder = true;
    std::string fallback_name = "Desktop";
    std::string exclusions_csv = "explorer.exe, chrome.exe, msedge.exe, firefox.exe, Discord.exe";
};

std::string detect_current_game_name(const GameDetectConfig &cfg);
std::string sanitize_filename(const std::string &raw);
