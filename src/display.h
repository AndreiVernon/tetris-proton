#ifndef __DISPLAY_H__
#define __DISPLAY_H__

#include "pico/stdlib.h"

//panel dimensions
#define PANEL_WIDTH 64
#define PANEL_HEIGHT 64

//framebuffer[row][col][rgb], row 0 at the bottom; rendered into, then shown with display_present
extern uint8_t framebuffer[PANEL_HEIGHT][PANEL_WIDTH][3];

void display_clear();
//encode the framebuffer and show it from the next refresh on; returns once it is showing
void display_present();
//refreshes since boot
uint32_t display_refresh_count();

void pio_init();
void pio_loop();

#endif
