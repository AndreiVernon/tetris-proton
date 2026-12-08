#ifndef __AUDIO_DATA_H__
#define __AUDIO_DATA_H__

//also included by audio_data.S: keep anything but #defines inside the __ASSEMBLER__ guard

//1 = leave out themes B/C, title and ending (~6.4 MB) for faster uploads
#define FAST_MODE 0

#define SILENCE_LENGTH 512

#ifndef __ASSEMBLER__
#include <stdint.h>

//unsigned 8-bit mono 44.1 kHz samples, embedded from music/bin/ by audio_data.S
//each track spans NAME_DATA up to (not including) NAME_DATA_END
#define AUDIO_TRACK(name) extern const uint8_t name##_DATA[], name##_DATA_END[];

AUDIO_TRACK(SILENCE)

AUDIO_TRACK(THEMEA)
AUDIO_TRACK(THEMEB)
AUDIO_TRACK(THEMEC)
AUDIO_TRACK(TITLE)
AUDIO_TRACK(ENDING)

AUDIO_TRACK(CLEAR)
AUDIO_TRACK(CLEAR4)
AUDIO_TRACK(GAME_OVER)
AUDIO_TRACK(GAME_START)
AUDIO_TRACK(MOVE)
AUDIO_TRACK(ROTATE)
AUDIO_TRACK(PIECE_LOCK)
AUDIO_TRACK(SELECT_OPTION)
AUDIO_TRACK(SWITCH_OPTION)
AUDIO_TRACK(STAGE_CLEAR)
AUDIO_TRACK(TOUCH_SURFACE)
AUDIO_TRACK(GARBAGE)
AUDIO_TRACK(PAUSE)
AUDIO_TRACK(SOFT_DROP)
AUDIO_TRACK(GAME_WIN)

#undef AUDIO_TRACK
#endif

#endif
