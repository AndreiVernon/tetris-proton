#ifndef __SOUND_H__
#define __SOUND_H__

#include <stdint.h>
#include <stdbool.h>
#include "multiplayer.h"

#define SILENCE_SONG 0
#define THEMEA_SONG 1
#define THEMEB_SONG 2
#define THEMEC_SONG 3
#define THEMED_SONG 4
#define TITLE_SONG 5
#define ENDING_SONG 6
#define LAST_THEME_SONG THEMED_SONG

#define SILENCE_SFX 0
#define CLEAR_SFX 1
#define CLEAR4_SFX 2
#define GAME_OVER_SFX 3
#define GAME_START_SFX 4
#define MOVE_SFX 5
#define ROTATE_SFX 6
#define PIECE_LOCK_SFX 7
#define SELECT_OPTION_SFX 8
#define SWITCH_OPTION_SFX 9
#define STAGE_CLEAR_SFX 10
#define TOUCH_SURFACE_SFX 11
#define GARBAGE_SFX 12
#define PAUSE_SFX 13
#define SOFT_DROP_SFX 14
#define GAME_WIN_SFX 15

#define CHOSEN_SONG 7   //song_choice, followed when it changes
#define PREVIEW_SONG 8  //audio page preview of song_choice; outranks other menu music

#define VOLUME_MAX 100
#define VOLUME_STEP 10
#define SONG_VOLUME_DEFAULT 70
#define SFX_VOLUME_DEFAULT 100
#define SONG_CHOICE_DEFAULT THEMEA_SONG
extern int song_volume;
extern int sfx_volume;
extern bool song_paused;
extern int song_choice;

void init_audio();
void play_audio(int id, int is_sfx);

//call after changing song_choice, song_volume or sfx_volume
void audio_settings_changed();
//call after changing a display setting; sends every synced setting to the other console
void settings_changed();
void reset_audio_settings();
//ms until the title song ends and loops, -1 if it isn't what's playing
int sound_title_ms_left();
//silent while asleep, out of the shared music like with it turned off
void sound_sleep(bool asleep);

//called from the UART interrupt
void sound_peer_sync(const mp_music_sync_t *sync);
void sound_peer_want(uint8_t want);
void sound_peer_off();
void sound_peer_pause(uint8_t paused);
void sound_peer_settings(const mp_settings_t *settings);

#endif