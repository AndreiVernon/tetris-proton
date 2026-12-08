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
#define LSB_MIN_NS 7            //default shortest on-time for the least significant plane (1 cycle); adjustable at runtime
#define LSB_MIN_MAX_CYCLES 30   //upper end of that adjustment (200 ns at 150 MHz); the lower end is 1 cycle
#define DEFAULT_DUTY 0.01125f   //fraction of time each row is lit at brightness 1.0 (the old 5-bit driver: 0.0075)
#define PIXEL_CLOCK_HZ 20000000 //shift clock, tested up to 20 MHz
#define ROW_SETTLE_NS 300       //dark time after switching rows, before lighting; raise if rows ghost

//row state machine cycles per row-plane besides settle/lit/dark (see hub75_row)
#define ROW_OVERHEAD 16

#define ROWS (PANEL_HEIGHT / 2)       //row addresses; each drives one row in the top half and one in the bottom
#define ROW_WORDS (PANEL_WIDTH / 4)   //one byte per pixel
#define ROW_PLANES (BCM_BITS * ROWS)

static_assert(PANEL_WIDTH == 64, "hub75_data shifts 16 words per row");
static_assert(BCM_BITS >= 1 && BCM_BITS <= 8, "planes come from 8-bit channels");

//rendered into by the game; encoded into bit-planes when presented
uint8_t framebuffer[PANEL_HEIGHT][PANEL_WIDTH][3];

//encoded frames in refresh order: planes MSB first, rows interlaced (even, then odd) within each plane
static uint32_t planes[2][ROW_PLANES][ROW_WORDS];
static volatile uint8_t front;  //plane buffer being displayed
static volatile bool swap_request = false;

//per row-plane: address/latch/settle, lit and dark words, same order as planes
//double buffered like the frames, so timing changes take effect between refreshes
static uint32_t control[2][ROW_PLANES][3];
static volatile uint8_t control_front;
static volatile bool control_swap_request = false;

//clk_sys cycles
static uint32_t clk_hz, lsb_min, lsb_min_default, settle, shift;

//spread a channel value across planes: byte k of spread_lo = bit for plane k (planes 0-3),
//byte k of spread_hi = bit for plane 4 + k
static uint32_t spread_lo[256], spread_hi[256];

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

//Timing model. Brightness is the fraction of time each row is lit (duty): lsb * 255 / period.
//A row-plane lasts as long as the slower of lighting it and shifting the next row in, so with no
//padding a refresh takes natural_cycles(lsb), and the brightest a given lsb can be is max_duty(lsb).
//For a brightness, the fastest refresh uses the shortest lsb that can still reach it; slower
//refreshes use a longer lsb. Any time left over is spread over the row-planes as dark padding.

static uint32_t row_time(int plane, uint32_t lsb) {
    return ROW_OVERHEAD + settle + (lsb << plane);
}

static uint32_t natural_cycles(uint32_t lsb) {
    uint32_t total = 0;
    for (int k = 0; k < BCM_BITS; k++) {
        uint32_t t = row_time(k, lsb);
        total += (t > shift) ? t : shift;
    }
    return total * ROWS;
}

static float max_duty(uint32_t lsb) {
    return lsb * ((1u << BCM_BITS) - 1) / (float)natural_cycles(lsb);
}

//shortest lsb whose schedule can be lit for `duty`
static uint32_t lsb_for(float duty) {
    if (max_duty(lsb_min) >= duty) return lsb_min;
    uint32_t lo = lsb_min, hi = lsb_min * 2;
    while (max_duty(hi) < duty && hi < (1u << 16)) {  //duty above the panel's limit: as bright as it gets
        lo = hi;
        hi *= 2;
    }
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (max_duty(mid) >= duty) hi = mid;
        else lo = mid;
    }
    return hi;
}

uint32_t display_peak_refresh() {
    return clk_hz / natural_cycles(1);
}

uint32_t display_min_pulse_ns() {
    return (uint32_t)(((uint64_t)lsb_min * 1000000000 + clk_hz / 2) / clk_hz);
}

bool display_step_min_pulse(int delta) {
    int next = (int)lsb_min + delta;
    if (next < 1 || next > LSB_MIN_MAX_CYCLES) return false;
    lsb_min = (uint32_t)next;
    return true;
}

void display_reset_min_pulse() {
    lsb_min = lsb_min_default;
}

uint32_t display_max_refresh(float brightness) {
    const float duty = brightness * DEFAULT_DUTY;
    return (uint32_t)(clk_hz * duty / (lsb_for(duty) * ((1u << BCM_BITS) - 1)) + 0.5f);
}

static void build_control(uint32_t (*table)[3], uint32_t lsb, uint32_t period) {
    uint32_t base[BCM_BITS];
    uint32_t base_sum = 0;
    for (int k = 0; k < BCM_BITS; k++) {
        uint32_t t = row_time(k, lsb);
        base[k] = (t > shift) ? t : shift;
        base_sum += base[k];
    }

    const uint32_t per_row = period / ROWS;
    const uint32_t extra = (per_row > base_sum) ? (per_row - base_sum) / BCM_BITS : 0;

    for (int seq = 0; seq < ROW_PLANES; seq++) {
        const int plane = BCM_BITS - 1 - seq / ROWS;
        const int row = row_at(seq % ROWS);
        //fills any wait for the next row's shift first, so `extra` always lengthens the row-plane
        const uint32_t dark = (base[plane] - row_time(plane, lsb)) + extra;

        table[seq][0] = row_pins(row, true) | (row_pins(row, false) << 6) | ((settle - 1) << 12);
        table[seq][1] = (lsb << plane) - 1;
        table[seq][2] = dark;  //the dark loop runs dark + 1 cycles; ROW_OVERHEAD counts the 1
    }
}

//timing for a brightness (1.0 = DEFAULT_DUTY) and refresh rate (0 = fastest the brightness allows)
static void timing_for(float brightness, uint32_t refresh_hz, uint32_t *lsb, uint32_t *period) {
    const float duty = brightness * DEFAULT_DUTY;
    const uint32_t scale = (1u << BCM_BITS) - 1;
    uint32_t l = lsb_for(duty);

    if (refresh_hz) {
        //a longer lsb at the same duty stretches the refresh; never shorter than the fastest
        uint32_t slower = (uint32_t)(duty * (clk_hz / refresh_hz) / scale + 0.5f);
        if (slower > l) l = slower;
    }

    *lsb = l;
    *period = (uint32_t)(l * scale / duty);
}

void display_configure(float brightness, uint32_t refresh_hz) {
    uint32_t lsb, period;
    timing_for(brightness, refresh_hz, &lsb, &period);

    while (control_swap_request) tight_loop_contents();  //back table may still be pending
    build_control(control[!control_front], lsb, period);
    __dmb();
    control_swap_request = true;
}

static void init_tables() {
    for (int v = 0; v < 256; v++) {
        uint32_t lo = 0, hi = 0;
        for (int k = 0; k < BCM_BITS; k++) {
            if (!((v >> (8 - BCM_BITS + k)) & 1)) continue;
            if (k < 4) lo |= 1u << (8 * k);
            else hi |= 1u << (8 * (k - 4));
        }
        spread_lo[v] = lo;
        spread_hi[v] = hi;
    }

    clk_hz = clock_get_hz(clk_sys);
    lsb_min = lsb_min_default = (uint32_t)((uint64_t)clk_hz * LSB_MIN_NS / 1000000000);
    settle = (uint32_t)((uint64_t)clk_hz * ROW_SETTLE_NS / 1000000000);
    hard_assert(lsb_min >= 1 && lsb_min <= LSB_MIN_MAX_CYCLES && settle >= 1);

    //cycles from a row being latched until the next is shifted: data SM runs at 2 * PIXEL_CLOCK_HZ,
    //2 cycles per pixel plus ~3 per row, plus a few cycles of handoff between the state machines
    shift = (uint32_t)((float)clk_hz / (2.0f * PIXEL_CLOCK_HZ) * (2 * PANEL_WIDTH + 3)) + 20;

    uint32_t lsb, period;
    timing_for(1.0f, 0, &lsb, &period);
    build_control(control[0], lsb, period);
    control_front = 0;
}

static void __not_in_flash_func(encode_frame)(uint32_t (*dst)[ROW_WORDS]) {
    for (int row = 0; row < ROWS; row++) {
        uint8_t (*top)[3] = framebuffer[PANEL_HEIGHT - 1 - row];
        uint8_t (*bot)[3] = framebuffer[ROWS - 1 - row];

        //this row in the MSB plane (byte = column); each lower plane is ROWS rows further on
        uint8_t *out = (uint8_t *)dst[pos_of(row)];

        for (int col = 0; col < PANEL_WIDTH; col++) {
            const uint8_t r1 = top[col][0], g1 = top[col][1], b1 = top[col][2];
            const uint8_t r2 = bot[col][0], g2 = bot[col][1], b2 = bot[col][2];

            //byte k = the 6 pin bits (R1 G1 B1 R2 G2 B2) of this pixel pair in plane k (or 4 + k)
            const uint32_t lo = spread_lo[r1] | spread_lo[g1] << 1 | spread_lo[b1] << 2
                              | spread_lo[r2] << 3 | spread_lo[g2] << 4 | spread_lo[b2] << 5;
            const uint32_t hi = spread_hi[r1] | spread_hi[g1] << 1 | spread_hi[b1] << 2
                              | spread_hi[r2] << 3 | spread_hi[g2] << 4 | spread_hi[b2] << 5;

            //unrolled, one base pointer: ~48 instructions per pixel instead of ~170 with a loop
            #pragma GCC unroll 8
            for (int k = 0; k < BCM_BITS; k++) {
                out[(BCM_BITS - 1 - k) * ROWS * PANEL_WIDTH + col] = (k < 4) ? lo >> (8 * k) : hi >> (8 * (k - 4));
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
    dma_channel_configure(dma_ctrl, &c, &pio_hub75->txf[sm_row], NULL, ROW_PLANES * 3, false);
}

void pio_init() {
    display_clear();
    init_tables();
    encode_frame(planes[0]);
    encode_frame(planes[1]);
    front = 0;

    hub75_pio_init();
    hub75_dma_init();
}

//runs on core 1: restarts the two DMA streams at the end of each refresh and swaps frames and
//timing tables between refreshes. The state machines keep the streams in step and do all the timing.
void __not_in_flash_func(pio_loop)() {
    while (true) {
        if (!dma_channel_is_busy(dma_ctrl)) {
            if (control_swap_request) {
                control_front = !control_front;
                control_swap_request = false;
            }
            dma_channel_transfer_from_buffer_now(dma_ctrl, control[control_front], ROW_PLANES * 3);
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
