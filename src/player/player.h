// src/player/player.h — stream-fed FWMV v2 playback off the core-1 source.
#ifndef PLAYER_H
#define PLAYER_H

#include "input/ir_roku.h"
#include "player/out_mode.h"
#include <stdbool.h>

// Boots into the home screen (home_run). On a movie selection, streams and
// auto-advances files until HOME/BACK is pressed, then returns to the home
// screen. Never returns.
void player_loop(void) __attribute__((noreturn));

// Handle volume/mute/output/audio-destination commands (context-independent).
// Returns true if the command was one of them. Shared with the home screen.
bool player_global_cmd(ir_cmd_t c, bool is_repeat);

// Current output routing (BOTH/LCD/DVI). Read by the home screen to pick sinks.
out_mode_t player_out_mode(void);

// Karaoke toggle (RAM only). Set from the home screen; read when a movie starts.
bool player_karaoke_enabled(void);
void player_set_karaoke(bool on);

#endif
