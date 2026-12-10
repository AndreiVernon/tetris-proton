#include <stdint.h>
#include <stdbool.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "multiplayer.h"
#include "tetris.h"
#include "main.h"
#include "board.h"
#include "sound.h"
#include "scores.h"

#define UART_INST uart0
#define UART_IRQ UART_IRQ_NUM(UART_INST)

static volatile bool awaiting_ping_pong = false;
static volatile bool received_pong = false;

//the other console's level timer arrives as two nibbles; bit 0 = low received, bit 1 = high
static volatile uint8_t grav_opt_parts = 0;
static volatile uint8_t grav_opt_temp = 0;

volatile bool received_ping = false;
volatile bool mp_sync_ready = false;
volatile bool mp_sync_awaiting = false;
volatile int mp_pause_received = 0; //1 = pause, -1 = unpause
volatile bool mp_game_conn_received = false;

//send a raw byte (blocking)
static inline bool mp_send_byte(uint8_t b) {
	uart_putc_raw(UART_INST, b);
	return true;
}

//send single-message (lower nibble)
bool mp_send_msg(mp_msg_t msg) {
	uint8_t b = msg & 0x0F;
	return mp_send_byte(b);
}

//send packed: upper4=arg lower4=msg
bool mp_send_msg_packed(mp_msg_t msg, uint8_t arg) {
	uint8_t code = msg & 0x0F;
	uint8_t b = ((arg & 0x0F) << 4) | code;
	return mp_send_byte(b);
}

void mp_send_bulk(mp_msg_t msg, uint8_t arg) {
	while (!(uart_get_hw(UART_INST)->fr & UART_UARTFR_TXFE_BITS)) tight_loop_contents();
	uart_get_hw(UART_INST)->dr = ((arg & 0x0F) << 4) | (msg & 0x0F);
}

//blocking drain of UART RX (useful during startup to clear noise)
void mp_drain_rx() {
	while (uart_is_readable(UART_INST)) {
		(void)uart_getc(UART_INST);
	}
}

//internal IRQ handler
//reads all bytes available and updates globals
static void mp_on_uart_irq() {
	//read all pending bytes
	while (uart_is_readable(UART_INST)) {
		//drop bytes with line errors (noise, an unplugged cable)
		uint32_t dr = uart_get_hw(UART_INST)->dr;
		if (dr & (UART_UARTDR_OE_BITS | UART_UARTDR_BE_BITS | UART_UARTDR_PE_BITS | UART_UARTDR_FE_BITS)) continue;

		uint8_t msg_byte = dr & 0xFF;
		uint8_t arg = (msg_byte >> 4) & 0x0F; //upper nibble
		uint8_t msg = msg_byte & 0x0F;       //lower nibble

        switch(msg) {
            case mp_msg_ping:
				//generic handshake
				if (arg == 0) {
					mp_send_msg(mp_msg_pong);
					if (awaiting_ping_pong) received_ping = true;
				}

				//sync
				if (arg == 2 && mp_sync_awaiting) {
					mp_send_msg_packed(mp_msg_pong, 2);
					mp_sync_ready = true;
				}

				if (arg == 3) {
					if (in_game) mp_game_conn_received = true;

					//if you quit after disconnection, quit other player too
					if (!in_game) mp_send_msg_packed(mp_msg_game_over, 2);
				}
                break;

            case mp_msg_pong:
				if (arg == 0 && awaiting_ping_pong) received_pong = true;
				if (arg == 2) mp_sync_ready = true;
                break;

            case mp_msg_send_lines:
				if (multiplayer) garbage_queue -= arg;
                break;

            case mp_msg_game_over:
				//first result wins: a late quit can't overwrite a win, and a simultaneous loss stays a loss
				if (!multiplayer || game_over != 0) break;
				if (arg == 0) game_over = -1;
				if (arg == 2) game_over = 2;
                break;

			case mp_msg_pause:
				if (multiplayer && in_game) {
					if (arg == 0) mp_pause_received = 1;
					if (arg == 1) mp_pause_received = -1;
				}
				break;

			case mp_msg_level_opt:
				if (multiplayer) {
					if (arg < start_level) start_level_effective = arg;
				}
				break;
			
			case mp_msg_grav_opt:
			case mp_msg_grav_opt_hi:
				if (!multiplayer) break;
				if (msg == mp_msg_grav_opt) {
					grav_opt_temp |= arg;
					grav_opt_parts |= 1;
				} else {
					grav_opt_temp |= arg << 4;
					grav_opt_parts |= 2;
				}

				if (grav_opt_parts == 3 && grav_opt_temp > mp_level_timer) mp_level_timer_effective = grav_opt_temp;
				break;

			case mp_msg_music_want:
				sound_peer_want(arg);
				break;

			case mp_msg_music_pos:
				sound_peer_pos_nibble(arg);
				break;

			case mp_msg_music_now:
				sound_peer_now(arg);
				break;

			case mp_msg_ctrl:
				if (arg == mp_ctrl_music_off) sound_peer_off();
				if (arg == mp_ctrl_music_playing) sound_peer_pause(false);
				if (arg == mp_ctrl_music_paused) sound_peer_pause(true);
				if (arg == mp_ctrl_scores_summary || arg == mp_ctrl_scores_run) scores_peer_ctrl(arg);
				if (arg == mp_ctrl_admin_lock) scores_peer_admin_lock();
				if (arg >= mp_ctrl_power_sleep && arg <= mp_ctrl_power_wake) power_peer(arg);
				break;

			case mp_msg_scores:
				scores_peer_nibble(arg);
				break;

			case mp_msg_settings:
				sound_peer_settings(arg);
				break;

			case mp_msg_settings_end:
				sound_peer_settings_end(arg);
				break;

            default:
                break;
        }
	}
}

void mp_uart_init() {
	uart_init(UART_INST, MP_BAUD);
	//UART_FUNCSEL_NUM: pins 30/31 and 16/17 use the RP2350's alternate UART function
	gpio_set_function(board.uart_tx, UART_FUNCSEL_NUM(UART_INST, board.uart_tx));
	gpio_set_function(board.uart_rx, UART_FUNCSEL_NUM(UART_INST, board.uart_rx));
	gpio_pull_up(board.uart_rx);  //unplugged reads as an idle line instead of a constant break

	//disable fifo thresholds/tweaks, use default settings
	uart_set_format(UART_INST, 8, 1, UART_PARITY_NONE);
	//no hw flow control
	uart_set_hw_flow(UART_INST, false, false);

    mp_drain_rx();

	//install IRQ handler for RX-only
	irq_set_exclusive_handler(UART_IRQ, mp_on_uart_irq);
	irq_set_enabled(UART_IRQ, true);
	uart_set_irq_enables(UART_INST, true, false);
}

//call before the other console can send its options
void mp_reset_opts() {
	grav_opt_parts = 0;
	grav_opt_temp = 0;
}

//try handshake by sending ping and waiting for pong
bool mp_handshake_blocking(uint64_t timeout_us) {
	bool success = false;

	received_pong = false;
	received_ping = false;
	awaiting_ping_pong = true;
	mp_send_msg(mp_msg_ping);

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
