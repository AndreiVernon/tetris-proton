#ifndef __DISPLAY_H__
#define __DISPLAY_H__

#include "pico/stdlib.h"

//panel dimensions
#define PANEL_WIDTH 64
#define PANEL_HEIGHT 64

//framebuffer[id][row][col][rgb] - 3d array that stores what to display
extern uint8_t framebuffer[2][PANEL_HEIGHT][PANEL_WIDTH][3];
//which framebuffer is ready to present
extern volatile bool fbf_rdy;
extern volatile bool fbf_swap_request;

void display_clear();

void pio_init();
void pio_loop();

#endif