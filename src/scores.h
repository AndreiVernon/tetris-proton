#ifndef __SCORES_H__
#define __SCORES_H__

#include <stdint.h>
#include <stdbool.h>
#include "multiplayer.h"
#include "modes.h"

//shown, saved and synced per board
#define BOARD_MAX 50
//kept in RAM until the next boot, so a removal can bring the ones below the shown back up
#define BOARD_KEEP 100
#define NAME_LEN 6

typedef struct {
    char name[NAME_LEN];  //' ', A-Z, 0-9
    uint32_t score;       //a score, or a time in ms
    uint32_t id;          //random: tells apart equal scores when merging with the other console
    uint8_t board;
    bool stored;          //written to flash
} score_entry_t;

//best first; num_high_scores counts the shown ones, at most BOARD_MAX
extern score_entry_t high_scores[NUM_BOARDS][BOARD_KEEP];
extern int num_high_scores[NUM_BOARDS];

//at boot, before core 1 and the UART start
void scores_init();

//0-based place a new value would take, -1 if it doesn't make the board
int scores_place(board_t board, uint32_t value);
//adds the value, writes it and anything pending to flash and sends it to the other console;
//returns its place
int scores_save(board_t board, const char name[NAME_LEN], uint32_t value);
//writes scores received from the other console
void scores_flush();
//admin: rewrite the flash (the display and audio stall for ~50 ms) and replace the other console's table
void scores_remove(board_t board, int index);
void scores_reset(board_t board);
//every frame: syncs the table with the other console
void scores_tick();

//the name character after c (dir 1) or before it (dir -1): blank, A-Z, 0-9
char name_char_step(char c, int dir);
bool name_is_rude(const char name[NAME_LEN]);
//the name as a string, without trailing spaces
void name_text(const char name[NAME_LEN], char text[NAME_LEN + 1]);

//only one console at a time in the admin panel. false if the other console is in it
bool scores_admin_begin();
//true once the other console has entered too (both at once): both leave
bool scores_admin_contested();
void scores_admin_end();

//called from the UART interrupt
void scores_peer_summary(const mp_scores_summary_t *summary);
void scores_peer_entry(const mp_scores_entry_t *entry);
void scores_peer_admin_lock();

#endif
