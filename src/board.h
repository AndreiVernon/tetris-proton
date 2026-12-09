#pragma once
#include "pico/types.h"

typedef struct {
    uint audio;
    uint uart_tx, uart_rx;
    uint nes_clk, nes_lat, nes_d0;
} board_pins_t;

extern board_pins_t board;
extern bool board_is_b;

void board_detect();
