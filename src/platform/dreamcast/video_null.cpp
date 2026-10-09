// video_null.cpp - no FMV decoder yet on the Dreamcast.
//
// plat_video_init returning FALSE means "no FMV available, skip the movie"
// (platform.h), so the game carries on past every movie.
#include "../platform.h"

void plat_video_set_overlay_callback(PlatVideoOverlayCallback) {}
BOOL plat_video_init(void) { return FALSE; }
BOOL plat_video_open_and_play(const char*, int) { return FALSE; }
void plat_video_play_from(int) {}
void plat_video_stop(void) {}
void plat_video_close(void) {}
BOOL plat_video_is_active(void) { return FALSE; }
BOOL plat_video_take_end_event(void) { return FALSE; }
void plat_video_tick(void) {}
void plat_video_set_window_mode(BOOL) {}
