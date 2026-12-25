// Optional replacement for the title-screen music: a song file the player puts next to the game themselves
// (alt_title_theme.mp3 / .m4a / .wav / .wma / .flac). Nothing is shipped or downloaded. Off by default.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace title_music {
void init(const std::string& exe_dir, const std::string& save_dir);  // loads the song now if the option is on
std::string find_file();             // "" when the player has not added one
bool enabled();                      // the Options setting
bool set_enabled(bool on);           // false: turning it on failed (no song file)
void set_on_title(bool on);          // from the menus, every frame
bool is_game_theme(const std::string& path);  // the game's own title theme file
bool replacing();                    // the game's theme must be silent now
void game_theme_playing();           // the game has its theme queued: this is when ours may start
extern thread_local bool t_read_theme;  // this thread just read the theme file (its next AL queue call is the theme's)
void mix(float* frames, size_t n, int channels, int rate);  // audio thread: adds the song (-1..1)
}
