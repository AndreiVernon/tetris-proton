#ifndef __MULTIPLAYER_H__
#define __MULTIPLAYER_H__

#include "pico/stdlib.h"

typedef enum {
    mp_msg_none        = 0x00,
	mp_msg_ping        = 0x01, //0 = generic, 2 = sync, 3 = game connection
	mp_msg_pong        = 0x02,
	mp_msg_send_lines  = 0x03,
	mp_msg_game_over   = 0x04, //0 = win/lose, 2 = quit
	mp_msg_pause       = 0x05, //0 = pause, 1 = unpause
	mp_msg_level_opt   = 0x06,
	mp_msg_grav_opt    = 0x07,
	mp_msg_grav_opt_hi = 0x08,
	mp_msg_music_want  = 0x09, //both ways: song asked for, bit 3 = from a game
	mp_msg_music_pos   = 0x0A, //both ways: one nibble of the song position, high first, 6 per update
	mp_msg_music_now   = 0x0B, //both ways: song playing at the position just sent, bit 3 = a game's
	mp_msg_music_off   = 0x0C, //both ways: music turned off here, play as if alone
	mp_msg_music_pause = 0x0D, //both ways: 1 = this console's game is paused
} mp_msg_t;

extern volatile bool received_ping;
extern volatile bool mp_sync_ready;
extern volatile bool mp_sync_awaiting;
extern volatile int mp_pause_received;
extern volatile bool mp_game_conn_received;

//a reply takes ~0.75 ms (two bytes plus the UART's ~280 us receive timeout on each side);
//this only limits how long "no console found" takes, a found console returns as soon as it replies
#define MP_HANDSHAKE_TIMEOUT_US 3000

void mp_uart_init();
bool mp_send_msg(mp_msg_t msg);
bool mp_send_msg_packed(mp_msg_t msg, uint8_t arg);
void mp_drain_rx();
void mp_reset_opts();

//try handshake by sending ping and waiting for pong
bool mp_handshake_blocking(uint64_t timeout_us);


#endif