// First start: copy the game's files out of the player's own APK and OBB.
#pragma once
#include <string>
#include <functional>

namespace setup {
struct Found {
    std::string apk, obb;
};
using Progress = std::function<void(float)>;

// Look in a folder (or beside a chosen file) for the game's APK (version 1.0.3) and its OBB.
bool find_copy(const std::string& where, Found& out, std::string& why);
// Copy lib/, assets/ (from the APK) and data/ (the OBB) into game_dir.
bool install(const Found& src, const std::string& game_dir, Progress progress, std::string& err);
struct Check {
    bool ok;
    std::string message;  // what it is, or why it can't be used
};
Check check_apk(const std::string& path);  // the game, version 1.0.3, any regional edition
Check check_obb(const std::string& path);  // its data file
std::string find_obb_beside(const std::string& apk);  // "" when there is none
extern std::string g_script;           // tests: steps for the window (setup_ui.cpp)
// The setup window; returns true once the files are in game_dir.
bool first_start(const std::string& game_dir);
#ifdef __APPLE__
std::string documents_dir();  // the app's folder in the Files app, with a "/" at the end
#endif
}
