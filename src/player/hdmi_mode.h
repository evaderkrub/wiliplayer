// src/player/hdmi_mode.h — boot-latched output-mode accessor shared by main.c
// and the player. The mode is read once at boot from the config_store flash
// sector (see config_load_hdmi_audio); STAR + OK at runtime rewrites the
// sector and reboots. Constant for program life.
#ifndef HDMI_MODE_H
#define HDMI_MODE_H
#include <stdbool.h>

// True when the player must drive video+audio over HDMI (LCD + codec + mic are
// never inited). Latched once at boot; constant for program life.
bool hdmi_audio_mode(void);

#endif
