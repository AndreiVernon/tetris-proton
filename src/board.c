#include "pico/stdlib.h"
#include "board.h"

//tied to GND on console A and 3V3 on console B; unconnected reads as A
#define STRAP_PIN 47

//both consoles share a breadboard, A on the left. GPIO n on header 2 is in the same row as GPIO 47-n
//on header 1, so A's header-1 pins face B's header-2 pins: each UART line is one straight resistor
//(A30-B17, A31-B16) and both audio filters sit in the middle next to the jack.
//avoided: 21-26 (onboard buttons and LEDs), 0-1 (default stdio UART), 40-47 for the 5 V NES data line
//(the ADC pins aren't 5 V tolerant)
static const board_pins_t pins_a = {
    .audio = 27,
    .uart_tx = 30, .uart_rx = 31,
    .nes_clk = 18, .nes_lat = 19, .nes_d0 = 20,
};

static const board_pins_t pins_b = {
    .audio = 20,
    .uart_tx = 16, .uart_rx = 17,
    .nes_clk = 27, .nes_lat = 28, .nes_d0 = 29,  //reversed so B's controller wires don't cross
};

board_pins_t board;
bool board_is_b;

//call before any other pin is set up
void board_detect() {
    gpio_init(STRAP_PIN);
    gpio_pull_down(STRAP_PIN);
    busy_wait_us_32(10);
    board_is_b = gpio_get(STRAP_PIN);
    board = board_is_b ? pins_b : pins_a;
}
