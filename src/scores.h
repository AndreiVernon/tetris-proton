#ifndef __SCORES_H__
#define __SCORES_H__

#include <stdint.h>
#include <stdbool.h>

#define MAX_SCORES 100
#define NAME_LEN 6
#define MIN_SAVED_SCORE 1000

typedef struct {
    char name[NAME_LEN];  //' ', A-Z, 0-9
    uint32_t score;
    uint32_t id;          //random: tells apart equal scores when merging with the other console
    bool stored;          //written to flash
} score_entry_t;

//highest first
extern score_entry_t high_scores[MAX_SCORES];
extern int num_high_scores;

//at boot, before core 1 and the UART start
void scores_init();

//0-based place a new score would take, -1 if it doesn't make the table
int scores_place(uint32_t score);
//adds the score, writes it and anything pending to flash and sends it to the other console;
//returns its place
int scores_save(const char name[NAME_LEN], uint32_t score);
//writes scores received from the other console
void scores_flush();
//every frame: syncs the table with the other console
void scores_tick();

//the name character after c (dir 1) or before it (dir -1): blank, A-Z, 0-9
char name_char_step(char c, int dir);
bool name_is_rude(const char name[NAME_LEN]);

//called from the UART interrupt
void scores_peer_nibble(uint8_t nibble);
void scores_peer_ctrl(uint8_t ctrl);

#endif
