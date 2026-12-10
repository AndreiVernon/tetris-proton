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
	mp_msg_music_want  = 0x09, //bit 3 = from a game
	mp_msg_music_pos   = 0x0A, //6 nibbles, high first
	mp_msg_music_now   = 0x0B, //song at the position just sent, bit 3 = a game's
	mp_msg_ctrl        = 0x0C, //arg = mp_ctrl_t
	mp_msg_scores      = 0x0D, //high score data, ended by an mp_ctrl_scores_* message
	mp_msg_settings    = 0x0E, //song choice, music vol, sfx vol, brightness, refresh, bit depth
	mp_msg_settings_end= 0x0F, //arg = flags
} mp_msg_t;

typedef enum {
	mp_ctrl_music_off     = 0,
	mp_ctrl_music_playing = 1,
	mp_ctrl_music_paused  = 2,
	mp_ctrl_scores_summary= 3, //table checksum
	mp_ctrl_scores_run    = 4, //up to 10 scores
	mp_ctrl_admin_lock    = 5, //repeated while in the admin panel
	mp_ctrl_power_sleep   = 6, //followed only on the title screen
	mp_ctrl_power_restart = 7, //followed only on the title screen
	mp_ctrl_power_wake    = 8,
} mp_ctrl_t;

#define MP_BAUD 460800

extern volatile bool received_ping;
extern volatile bool mp_sync_ready;
extern volatile bool mp_sync_awaiting;
extern volatile int mp_pause_received;
extern volatile bool mp_game_conn_received;

//a reply takes ~0.2 ms (two bytes plus the UART's 32-bit receive timeout on each side);
//this only limits how long "no console found" takes, a found console returns as soon as it replies
#define MP_HANDSHAKE_TIMEOUT_US 3000

void mp_uart_init();
bool mp_send_msg(mp_msg_t msg);
bool mp_send_msg_packed(mp_msg_t msg, uint8_t arg);
//for long streams from the main loop: waits for an empty transmit FIFO, so the music sync sent from
//the audio interrupt is never queued behind it and always has room
void mp_send_bulk(mp_msg_t msg, uint8_t arg);
void mp_drain_rx();
void mp_reset_opts();

//try handshake by sending ping and waiting for pong
bool mp_handshake_blocking(uint64_t timeout_us);


#endif