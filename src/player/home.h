// src/player/home.h — home screen / file browser entry point (core 0). Renders
// to the active sinks (LCD + DVI), runs the IR input loop, and returns the movie
// file index the user chose to play. Button Guide and Karaoke screens are handled
// internally (they return to the browser). Reads the published playlist from
// g_source; never returns until a movie is selected.
#ifndef HOME_H
#define HOME_H
int home_run(void);   // returns selected movie file index (0-based into g_source.list_names)
#endif
