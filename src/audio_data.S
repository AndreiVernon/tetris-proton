#include "audio_data.h"

// .incbin paths are relative to the project root, where PlatformIO runs the assembler.
// The build does not track the .bin files: after regenerating audio, clean before building.
.macro audio_track name, file
    .section .rodata.audio.\name, "a"
    .global \name\()_DATA, \name\()_DATA_END
    .type \name\()_DATA, %object
\name\()_DATA:
    .incbin "music/bin/\file\().bin"
\name\()_DATA_END:
    .size \name\()_DATA, . - \name\()_DATA
.endm

    .section .rodata.audio.SILENCE, "a"
    .global SILENCE_DATA, SILENCE_DATA_END
    .type SILENCE_DATA, %object
SILENCE_DATA:
    .fill SILENCE_LENGTH, 1, 0xFF  //mu-law 0
SILENCE_DATA_END:
    .size SILENCE_DATA, . - SILENCE_DATA

audio_track THEMEA, themeA
#if !FAST_MODE
audio_track THEMEB, themeB
audio_track THEMEC, themeC
audio_track TITLE, title
audio_track ENDING, ending
#endif

audio_track CLEAR, clear
audio_track CLEAR4, clear4
audio_track GAME_OVER, game_over
audio_track GAME_START, game_start
audio_track MOVE, move
audio_track ROTATE, rotate
audio_track PIECE_LOCK, piece_lock
audio_track SELECT_OPTION, select_option
audio_track SWITCH_OPTION, switch_option
audio_track STAGE_CLEAR, stage_clear
audio_track TOUCH_SURFACE, touch_surface
audio_track GARBAGE, garbage
audio_track PAUSE, pause
audio_track SOFT_DROP, soft_drop
audio_track GAME_WIN, game_win
