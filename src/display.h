#ifndef __DISPLAY_H__
#define __DISPLAY_H__

#include "pico/stdlib.h"

//panel dimensions
#define PANEL_WIDTH 64
#define PANEL_HEIGHT 64

//gamma correction: framebuffer values are perceptual (128 looks about half as bright as 255) and
//are mapped to the panel's linear on-time
#define GAMMA_CORRECT 0
#define DISPLAY_GAMMA 2.2f

//framebuffer[row][col][rgb], row 0 at the bottom; rendered into, then shown with display_present
extern uint8_t framebuffer[PANEL_HEIGHT][PANEL_WIDTH][3];

void display_clear();
//encode the framebuffer and show it from the next refresh on; returns once it is showing
void display_present();
//refreshes since boot
uint32_t display_refresh_count();

//most bit planes per color (bit depth). Framebuffer values are 8-bit, but with gamma the dark end
//needs more than 8 bits of on-time levels to stay smooth.
#define DISPLAY_MAX_BITS 10

//brightness is relative to the default; refresh_hz 0 = the fastest the brightness allows
//slower than that is fine, faster is clamped. bits: planes per color, 1 to DISPLAY_MAX_BITS.
//Takes effect from the next refresh.
void display_configure(float brightness, uint32_t refresh_hz, int bits);
uint32_t display_max_refresh(float brightness, int bits);
//fastest refresh the panel can do at a bit depth (1-cycle pulses, limited by shifting)
uint32_t display_peak_refresh(int bits);

//shortest on-time used for the least significant bit-plane. Shorter allows faster refresh at
//low brightness, but below what the panel's drivers can show, the darkest levels break down.
//Stepped in clk_sys cycles; apply with display_configure.
uint32_t display_min_pulse_ns();
bool display_step_min_pulse(int delta);  //false if already at the limit
void display_reset_min_pulse();

void pio_init();
void pio_loop();

#endif
