#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "multiplayer.h"
#include "tetris.h"
#include "main.h"
#include "board.h"
#include "sound.h"
#include "scores.h"
#include "modes.h"

#define UART_INST uart0
#define UART_IRQ UART_IRQ_NUM(UART_INST)
#define UART_FIFO 32
#define MAX_FRAME MP_FRAME_BYTES(MP_MAX_PAYLOAD)
#define QUEUE_SIZE 512  //a power of two
#define RX_ERRORS (UART_UARTDR_OE_BITS | UART_UARTDR_BE_BITS | UART_UARTDR_PE_BITS | UART_UARTDR_FE_BITS)

//the transmit interrupt fires at 4 bytes left: any frame must fit then, with a byte to spare for timing
_Static_assert(MAX_FRAME <= UART_FIFO - 6, "frames must fit the transmit FIFO");

//payload length of each type; priority frames go out before the others
static const struct {
    int8_t len;
    bool priority;
} types[MP_NUM_TYPES] = {
    [MP_PING]           = {1, true},
    [MP_PONG]           = {1, true},
    [MP_LINES]          = {1, false},
    [MP_GAME_OVER]      = {1, false},
    [MP_PAUSE]          = {1, false},
    [MP_LOBBY]          = {sizeof(mp_lobby_t), false},
    [MP_FINAL]          = {4, false},
    [MP_MUSIC_SYNC]     = {sizeof(mp_music_sync_t), true},
    [MP_MUSIC_WANT]     = {1, true},
    [MP_MUSIC_PAUSE]    = {1, true},
    [MP_MUSIC_OFF]      = {0, true},
    [MP_SETTINGS]       = {sizeof(mp_settings_t), false},
    [MP_SCORES_SUMMARY] = {sizeof(mp_scores_summary_t), false},
    [MP_SCORES_ENTRY]   = {sizeof(mp_scores_entry_t), false},
    [MP_ADMIN_LOCK]     = {0, false},
    [MP_POWER]          = {1, false},
    [MP_SLEEP_READY]    = {1, false},
};
_Static_assert(sizeof(mp_scores_entry_t) <= MP_MAX_PAYLOAD, "payload too long");

//encoded frames waiting for room in the FIFO, each after its length
typedef struct {
    uint8_t buf[QUEUE_SIZE];
    uint32_t head, tail;  //free-running
    uint32_t bytes;       //frame bytes, without the lengths
} tx_queue_t;

static tx_queue_t queues[2];  //priority, then the rest
static uint32_t byte_ns;
static uint64_t tx_done_ns;   //when the bytes written to the UART so far will have gone out

static uint8_t rx_buf[MAX_FRAME];
static int rx_len;
static bool rx_bad;  //a line error or overflow: the frame is dropped at its delimiter

static volatile bool awaiting_ping_pong = false;
static volatile bool received_pong = false;

volatile bool received_ping = false;
volatile bool mp_sync_ready = false;
volatile bool mp_sync_awaiting = false;
volatile int mp_pause_received = 0; //1 = pause, -1 = unpause
volatile bool mp_game_conn_received = false;
volatile bool mp_peer_final_heard = false;
volatile uint32_t mp_peer_final_score;

static uint16_t crc16(const uint8_t *data, int len) {
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    return crc;
}

//frames are shorter than 254 bytes, so every code byte is a block length
static int cobs_encode(const uint8_t *in, int len, uint8_t *out) {
    int code_at = 0, o = 1;
    for (int i = 0; i < len; i++) {
        if (in[i]) {
            out[o++] = in[i];
        } else {
            out[code_at] = o - code_at;
            code_at = o++;
        }
    }
    out[code_at] = o - code_at;
    return o;
}

static int cobs_decode(const uint8_t *in, int len, uint8_t *out) {
    int i = 0, o = 0;
    while (i < len) {
        const int code = in[i++];
        if (i + code - 1 > len) return -1;
        for (int k = 1; k < code; k++) out[o++] = in[i++];
        if (i < len) out[o++] = 0;
    }
    return o;
}

static uint64_t now_ns() {
    return time_us_64() * 1000;
}

//bytes written to the UART and not sent yet, the one being shifted out included
static int tx_in_flight(uint64_t now) {
    if (!(uart_get_hw(UART_INST)->fr & UART_UARTFR_BUSY_BITS)) return 0;
    if (tx_done_ns <= now) return 1;
    return (tx_done_ns - now + byte_ns - 1) / byte_ns;
}

//moves whole frames into the FIFO while they fit; interrupts off
static void tx_pump() {
    const uint64_t now = now_ns();
    int in_flight = tx_in_flight(now);
    if (!in_flight || tx_done_ns < now) tx_done_ns = now;
    bool waiting = false;

    for (int q = 0; q < 2 && !waiting; q++) {
        tx_queue_t *tq = &queues[q];
        while (tq->head != tq->tail) {
            const int len = tq->buf[tq->tail % QUEUE_SIZE];
            if (in_flight + len > UART_FIFO) {
                waiting = true;
                break;
            }
            tq->tail++;
            for (int i = 0; i < len; i++) uart_putc_raw(UART_INST, tq->buf[tq->tail++ % QUEUE_SIZE]);
            tq->bytes -= len;
            in_flight += len;
            tx_done_ns += (uint64_t)len * byte_ns;
        }
    }

    //a frame that didn't fit leaves the FIFO above its interrupt level, so the interrupt comes
    if (waiting) hw_set_bits(&uart_get_hw(UART_INST)->imsc, UART_UARTIMSC_TXIM_BITS);
    else hw_clear_bits(&uart_get_hw(UART_INST)->imsc, UART_UARTIMSC_TXIM_BITS);
}

bool mp_send(mp_type_t type, const void *payload, int len) {
    if (type <= 0 || type >= MP_NUM_TYPES || len != types[type].len) return false;

    uint8_t raw[MP_MAX_PAYLOAD + 3];
    raw[0] = type;
    if (len) memcpy(&raw[1], payload, len);
    const uint16_t crc = crc16(raw, len + 1);
    raw[len + 1] = crc;
    raw[len + 2] = crc >> 8;

    uint8_t frame[MAX_FRAME];
    int n = cobs_encode(raw, len + 3, frame);
    frame[n++] = 0;

    tx_queue_t *q = &queues[!types[type].priority];
    const uint32_t irq = save_and_disable_interrupts();
    const bool room = QUEUE_SIZE - (q->head - q->tail) >= (uint32_t)n + 1;
    if (room) {
        q->buf[q->head++ % QUEUE_SIZE] = n;
        for (int i = 0; i < n; i++) q->buf[q->head++ % QUEUE_SIZE] = frame[i];
        q->bytes += n;
        tx_pump();
    }
    restore_interrupts(irq);
    return room;
}

//the line stays busy from here on, so the bytes ahead set the delay
uint32_t mp_send_delay_ns(mp_type_t type) {
    const uint64_t now = now_ns();
    const uint64_t done = tx_in_flight(now) && tx_done_ns > now ? tx_done_ns : now;
    const uint32_t ahead = queues[0].bytes + (types[type].priority ? 0 : queues[1].bytes);
    return (uint32_t)(done - now) + ahead * byte_ns;
}

static void handle(mp_type_t type, const uint8_t *p) {
    switch (type) {
        case MP_PING:
            if (p[0] == mp_ping_hello) {
                mp_send_u8(MP_PONG, mp_ping_hello);
                if (awaiting_ping_pong) received_ping = true;
            }
            if (p[0] == mp_ping_sync && mp_sync_awaiting) {
                mp_send_u8(MP_PONG, mp_ping_sync);
                mp_sync_ready = true;
            }
            if (p[0] == mp_ping_game) {
                if (in_game) mp_game_conn_received = true;
                else mp_send_u8(MP_GAME_OVER, mp_over_quit);  //quit after a disconnect: quit the other too
            }
            break;

        case MP_PONG:
            if (p[0] == mp_ping_hello && awaiting_ping_pong) received_pong = true;
            if (p[0] == mp_ping_sync) mp_sync_ready = true;
            break;

        case MP_LINES:
            if (multiplayer) garbage_queue -= p[0];
            break;

        case MP_GAME_OVER:
            //sprint race: both finished before hearing the other
            if (multiplayer && in_game && cur_mode == MODE_SPRINT && game_over == -1 && p[0] == mp_over_won) {
                game_over = 4;
                break;
            }
            //first result wins: a late quit can't overwrite a win, and a simultaneous loss stays a loss
            if (!multiplayer || game_over != 0) break;
            if (p[0] == mp_over_lost) game_over = -1;
            if (p[0] == mp_over_quit) game_over = 2;
            if (p[0] == mp_over_won) game_over = 1;
            break;

        case MP_PAUSE:
            if (multiplayer && in_game) mp_pause_received = p[0] ? 1 : -1;
            break;

        case MP_LOBBY:
            lobby_peer((const mp_lobby_t *)p);
            break;

        case MP_FINAL:
            if (!multiplayer) break;
            memcpy((void *)&mp_peer_final_score, p, 4);
            mp_peer_final_heard = true;
            break;

        case MP_MUSIC_SYNC:
            sound_peer_sync((const mp_music_sync_t *)p);
            break;

        case MP_MUSIC_WANT:
            sound_peer_want(p[0]);
            break;

        case MP_MUSIC_PAUSE:
            sound_peer_pause(p[0]);
            break;

        case MP_MUSIC_OFF:
            sound_peer_off();
            break;

        case MP_SETTINGS:
            sound_peer_settings((const mp_settings_t *)p);
            break;

        case MP_SCORES_SUMMARY:
            scores_peer_summary((const mp_scores_summary_t *)p);
            break;

        case MP_SCORES_ENTRY:
            scores_peer_entry((const mp_scores_entry_t *)p);
            break;

        case MP_ADMIN_LOCK:
            scores_peer_admin_lock();
            break;

        case MP_POWER:
            if (p[0] <= mp_power_demo) power_peer(p[0]);
            break;

        case MP_SLEEP_READY:
            power_peer_sleep_ready(p[0]);
            break;

        default:
            break;
    }
}

static void rx_frame() {
    uint8_t raw[MAX_FRAME];
    const int n = cobs_decode(rx_buf, rx_len, raw);
    if (n < 3) return;
    if (crc16(raw, n - 2) != (raw[n - 2] | raw[n - 1] << 8)) return;

    const int type = raw[0];
    if (type <= 0 || type >= MP_NUM_TYPES || n - 3 != types[type].len) return;
    handle(type, &raw[1]);
}

static void rx_byte(uint32_t dr) {
    const uint8_t b = dr & 0xFF;
    if (dr & RX_ERRORS) {
        rx_bad = true;  //noise, an unplugged cable
    } else if (b) {
        if (rx_len < (int)sizeof(rx_buf)) rx_buf[rx_len++] = b;
        else rx_bad = true;
    } else {
        if (!rx_bad && rx_len) rx_frame();
        rx_len = 0;
        rx_bad = false;
    }
}

static void mp_on_uart_irq() {
    uart_hw_t *hw = uart_get_hw(UART_INST);
    if (hw->mis & UART_UARTMIS_TXMIS_BITS) {
        hw->icr = UART_UARTICR_TXIC_BITS;
        const uint32_t irq = save_and_disable_interrupts();
        tx_pump();
        restore_interrupts(irq);
    }

    while (uart_is_readable(UART_INST)) rx_byte(hw->dr);
}

//drops received bytes, a partial frame included
void mp_drain_rx() {
    const uint32_t irq = save_and_disable_interrupts();
    while (uart_is_readable(UART_INST)) (void)uart_get_hw(UART_INST)->dr;
    rx_len = 0;
    rx_bad = false;
    restore_interrupts(irq);
}

void mp_uart_init() {
    const uint baud = uart_init(UART_INST, MP_BAUD);
    byte_ns = (10 * 1000000000ull + baud / 2) / baud;
    //UART_FUNCSEL_NUM: pins 30/31 and 16/17 use the RP2350's alternate UART function
    gpio_set_function(board.uart_tx, UART_FUNCSEL_NUM(UART_INST, board.uart_tx));
    gpio_set_function(board.uart_rx, UART_FUNCSEL_NUM(UART_INST, board.uart_rx));
    gpio_pull_up(board.uart_rx);  //unplugged reads as an idle line instead of a constant break

    uart_set_format(UART_INST, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(UART_INST, false, false);

    mp_drain_rx();

    irq_set_exclusive_handler(UART_IRQ, mp_on_uart_irq);
    irq_set_enabled(UART_IRQ, true);
    uart_set_irq_enables(UART_INST, true, false);
    //the transmit interrupt, enabled while frames wait, at 4 bytes left
    hw_write_masked(&uart_get_hw(UART_INST)->ifls, 0 << UART_UARTIFLS_TXIFLSEL_LSB, UART_UARTIFLS_TXIFLSEL_BITS);
}

//try handshake by sending ping and waiting for pong
bool mp_handshake_blocking(uint64_t timeout_us) {
    bool success = false;

    received_pong = false;
    received_ping = false;
    awaiting_ping_pong = true;
    mp_send_u8(MP_PING, mp_ping_hello);

    uint64_t wait_until_us = to_us_since_boot(get_absolute_time()) + timeout_us;

    while (to_us_since_boot(get_absolute_time()) < wait_until_us) {
        if (received_pong || received_ping) {
            success = true;
            break;
        }
    }

    received_pong = false;
    received_ping = false;
    awaiting_ping_pong = false;

    return success;
}
