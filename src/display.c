#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include <string.h>
#include "hub75.pio.h"
#include "display.h"

// 64x64 RGB LED Matrix - 3mm Pitch - 192mm x 192mm; Product ID: 4732
// https://www.adafruit.com/product/4732
// ------------------------------------------------------------------------
// correct pinout
// R1 [x x] G1
// B1 [x x] GND
// R2 [x x] G2
// B2 [x x] E
// A  [x x] B
// C  [x x] D
// CLK[x x] LAT
// OE [x x] GND

// https://docs.cirkitdesigner.com/component/885af448-2bdb-49bc-ae1b-0e781522c801/hub75
// ------------------------------------------------------------------------

//assigning GPIOs to data cable ports for adafruit display ---> adjust numbers as needed
#define DATA_BASE_PIN 2
#define R1 (DATA_BASE_PIN + 0)   //red data for top half
#define G1 (DATA_BASE_PIN + 1)   //green data for top half
#define B1 (DATA_BASE_PIN + 2)   //blue data for top half
#define R2 (DATA_BASE_PIN + 3)   //red data for bottom half
#define G2 (DATA_BASE_PIN + 4)   //green data for bottom half
#define B2 (DATA_BASE_PIN + 5)   //blue data for bottom half
#define ROW_BASE_PIN 8  //C, E, B, D, LAT, A are GPIO 8-13: one 6-bit OUT group for the row state machine
#define A 13    //row select bit 0
#define B 10    //row select bit 1
#define C 8    //row select bit 2
#define D 11    //row select bit 3
#define E 9    //row select bit 4
#define CLK 14  //clock (shift register)
#define LAT 12  //stores shifted data into output register --> latch
#define OE 15   //active low output enable

//https://github.com/hzeller/rpi-rgb-led-matrix

//BCM configuration (tunable)
#define BCM_BITS 8              //bit planes per color, from the top bits of each channel (max 8)
#define LSB_NS 100              //on-time of the least significant plane; raise if the darkest levels look wrong
#define BRIGHTNESS 1.5f         //relative to the old 5-bit driver, which lit each row 0.75% of the time
#define PIXEL_CLOCK_HZ 20000000 //shift clock, tested up to 20 MHz
#define ROW_SETTLE_NS 300       //dark time after switching rows, before lighting; raise if rows ghost

#define ROWS (PANEL_HEIGHT / 2)       //row addresses; each drives one row in the top half and one in the bottom
#define ROW_SLOTS (PANEL_WIDTH + 1)   //a leading dummy pixel (shifted off the end) makes 13 whole words
#define ROW_WORDS (ROW_SLOTS / 5)     //5 pixels of 6 bits per word
#define ROW_PLANES (BCM_BITS * ROWS)

static_assert(ROW_SLOTS % 5 == 0, "rows must fill whole words");
static_assert(BCM_BITS >= 1 && BCM_BITS <= 8, "planes come from 8-bit channels");

//rendered into by the game; encoded into bit-planes when presented
uint8_t framebuffer[PANEL_HEIGHT][PANEL_WIDTH][3];

//encoded frames in refresh order: planes MSB first, rows interlaced (even, then odd) within each plane
static uint32_t planes[2][ROW_PLANES][ROW_WORDS];
static volatile uint8_t front;  //plane buffer being displayed
static volatile bool swap_request = false;

//per row-plane: address/latch/settle word and lit/dark word, same order as planes
static uint32_t control[ROW_PLANES][2];

//byte k = bit k of the plane-encoded value (one byte per plane), for spreading a channel across planes
static uint64_t spread[256];

static volatile uint32_t refresh_count;

static PIO pio_hub75 = pio0;
static uint sm_data, sm_row;
static uint dma_data, dma_ctrl;

void display_clear() {
    memset(framebuffer, 0, sizeof(framebuffer));
}

uint32_t display_refresh_count() {
    return refresh_count;
}

static int row_at(int pos) {
    return (pos < ROWS / 2) ? 2 * pos : 2 * (pos - ROWS / 2) + 1;
}

static int pos_of(int row) {
    return (row & 1) ? ROWS / 2 + row / 2 : row / 2;
}

static uint32_t row_pins(int row, bool lat) {
    uint32_t v = 0;
    if (row & 0x01) v |= 1u << (A - ROW_BASE_PIN);
    if (row & 0x02) v |= 1u << (B - ROW_BASE_PIN);
    if (row & 0x04) v |= 1u << (C - ROW_BASE_PIN);
    if (row & 0x08) v |= 1u << (D - ROW_BASE_PIN);
    if (row & 0x10) v |= 1u << (E - ROW_BASE_PIN);
    if (lat) v |= 1u << (LAT - ROW_BASE_PIN);
    return v;
}

static void build_tables() {
    for (int v = 0; v < 256; v++) {
        uint64_t s = 0;
        for (int k = 0; k < BCM_BITS; k++) {
            if ((v >> (8 - BCM_BITS + k)) & 1) s |= 1ull << (8 * k);
        }
        spread[v] = s;
    }

    const uint32_t clk = clock_get_hz(clk_sys);
    const uint32_t lsb = (uint32_t)((uint64_t)clk * LSB_NS / 1000000000);
    const uint32_t settle = (uint32_t)((uint64_t)clk * ROW_SETTLE_NS / 1000000000);
    hard_assert(lsb >= 1 && settle >= 1 && (lsb << (BCM_BITS - 1)) <= 0x10000);

    //row state machine cycles per row-plane besides settle/lit/dark (see hub75_row)
    const uint32_t row_overhead = 15;
    //cycles from a row being latched until the next is shifted: data SM runs at 2 * PIXEL_CLOCK_HZ,
    //2 cycles per pixel plus ~3 per row, plus a few cycles of handoff between the state machines
    const uint32_t shift = (uint32_t)((float)clk / (2.0f * PIXEL_CLOCK_HZ) * (2 * ROW_SLOTS + 3)) + 20;

    //a row-plane lasts as long as the slower of lighting it and shifting the next row
    uint32_t natural = 0;
    for (int k = 0; k < BCM_BITS; k++) {
        uint32_t lit_time = row_overhead + settle + (lsb << k) + 1;
        natural += (lit_time > shift) ? lit_time : shift;
    }
    natural *= ROWS;

    //total time per refresh that lights each row for 1/(0.75% * BRIGHTNESS) of it; the rest is padded
    //onto the MSB plane's rows, which are always limited by their lit time, not by shifting
    const uint32_t target = (uint32_t)(lsb * ((1u << BCM_BITS) - 1) / (0.0075f * BRIGHTNESS));
    uint32_t pad = (target > natural) ? (target - natural) / ROWS : 0;
    if (pad > 0xFFFF) pad = 0xFFFF;

    for (int seq = 0; seq < ROW_PLANES; seq++) {
        const int plane = BCM_BITS - 1 - seq / ROWS;
        const int row = row_at(seq % ROWS);
        const uint32_t dark = 1 + ((plane == BCM_BITS - 1) ? pad : 0);

        control[seq][0] = row_pins(row, true) | (row_pins(row, false) << 6) | ((settle - 1) << 12);
        control[seq][1] = ((lsb << plane) - 1) | ((dark - 1) << 16);
    }
}

static void __not_in_flash_func(encode_frame)(uint32_t (*dst)[ROW_WORDS]) {
    for (int row = 0; row < ROWS; row++) {
        uint8_t (*top)[3] = framebuffer[PANEL_HEIGHT - 1 - row];
        uint8_t (*bot)[3] = framebuffer[ROWS - 1 - row];
        const int pos = pos_of(row);

        uint32_t acc[BCM_BITS] = {0};
        int word = 0;
        int shift = 6;  //slot 0 of the first word is the dummy pixel

        for (int col = 0; col < PANEL_WIDTH; col++) {
            //byte k of p = the 6 pin bits (R1 G1 B1 R2 G2 B2) of this pixel pair in plane k
            const uint64_t p = spread[top[col][0]] | spread[top[col][1]] << 1 | spread[top[col][2]] << 2
                             | spread[bot[col][0]] << 3 | spread[bot[col][1]] << 4 | spread[bot[col][2]] << 5;

            for (int k = 0; k < BCM_BITS; k++) {
                acc[k] |= (uint32_t)((p >> (8 * k)) & 0x3F) << shift;
            }

            shift += 6;
            if (shift == 30) {
                for (int k = 0; k < BCM_BITS; k++) {
                    dst[(BCM_BITS - 1 - k) * ROWS + pos][word] = acc[k];
                    acc[k] = 0;
                }
                word++;
                shift = 0;
            }
        }
    }
}

void display_present() {
    encode_frame(planes[!front]);
    __dmb();  //encoded data visible before the swap is requested
    swap_request = true;
    while (swap_request) tight_loop_contents();
}

static void hub75_pio_init() {
    //data: R1..B2 + CLK
    uint offset = pio_add_program(pio_hub75, &hub75_data_program);
    sm_data = pio_claim_unused_sm(pio_hub75, true);
    pio_sm_config c = hub75_data_program_get_default_config(offset);
    sm_config_set_out_pins(&c, DATA_BASE_PIN, 6);
    sm_config_set_sideset_pins(&c, CLK);
    sm_config_set_out_shift(&c, true, true, 30);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&c, clock_get_hz(clk_sys) / (2.0f * PIXEL_CLOCK_HZ));
    pio_sm_init(pio_hub75, sm_data, offset, &c);

    const uint32_t data_mask = (0x3Fu << DATA_BASE_PIN) | (1u << CLK);
    pio_sm_set_pins_with_mask(pio_hub75, sm_data, 0, data_mask);
    pio_sm_set_pindirs_with_mask(pio_hub75, sm_data, data_mask, data_mask);

    //y = pixels per row - 1, for the pixel loop; then empty the OSR so the first OUT autopulls
    pio_sm_put(pio_hub75, sm_data, ROW_SLOTS - 1);
    pio_sm_exec(pio_hub75, sm_data, pio_encode_pull(false, true));
    pio_sm_exec(pio_hub75, sm_data, pio_encode_mov(pio_y, pio_osr));
    pio_sm_exec(pio_hub75, sm_data, pio_encode_out(pio_null, 32));

    //row: address + LAT on GPIO 8-13, OE on side-set, at full clk_sys for exact on-times
    offset = pio_add_program(pio_hub75, &hub75_row_program);
    sm_row = pio_claim_unused_sm(pio_hub75, true);
    c = hub75_row_program_get_default_config(offset);
    sm_config_set_out_pins(&c, ROW_BASE_PIN, 6);
    sm_config_set_sideset_pins(&c, OE);
    sm_config_set_out_shift(&c, true, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&c, 1.0f);
    pio_sm_init(pio_hub75, sm_row, offset, &c);

    const uint32_t row_mask = (0x3Fu << ROW_BASE_PIN) | (1u << OE);
    pio_sm_set_pins_with_mask(pio_hub75, sm_row, 1u << OE, row_mask);  //OE high: LEDs off
    pio_sm_set_pindirs_with_mask(pio_hub75, sm_row, row_mask, row_mask);

    for (int pin = DATA_BASE_PIN; pin <= OE; pin++) pio_gpio_init(pio_hub75, pin);

    pio_interrupt_clear(pio_hub75, 0);
    pio_interrupt_clear(pio_hub75, 1);
    pio_enable_sm_mask_in_sync(pio_hub75, (1u << sm_data) | (1u << sm_row));
}

static void hub75_dma_init() {
    dma_data = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(dma_data);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(pio_hub75, sm_data, true));
    dma_channel_configure(dma_data, &c, &pio_hub75->txf[sm_data], NULL, ROW_PLANES * ROW_WORDS, false);

    dma_ctrl = dma_claim_unused_channel(true);
    c = dma_channel_get_default_config(dma_ctrl);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(pio_hub75, sm_row, true));
    dma_channel_configure(dma_ctrl, &c, &pio_hub75->txf[sm_row], NULL, ROW_PLANES * 2, false);
}

void pio_init() {
    display_clear();
    build_tables();
    encode_frame(planes[0]);
    encode_frame(planes[1]);
    front = 0;

    hub75_pio_init();
    hub75_dma_init();
}

//runs on core 1: restarts the two DMA streams at the end of each refresh and swaps frames between
//refreshes. The state machines keep the streams in step and do all the timing.
void __not_in_flash_func(pio_loop)() {
    while (true) {
        if (!dma_channel_is_busy(dma_ctrl)) {
            dma_channel_transfer_from_buffer_now(dma_ctrl, control, ROW_PLANES * 2);
        }

        if (!dma_channel_is_busy(dma_data)) {
            if (swap_request) {
                front = !front;
                swap_request = false;
            }
            dma_channel_transfer_from_buffer_now(dma_data, planes[front], ROW_PLANES * ROW_WORDS);
            refresh_count++;
        }
    }
}
