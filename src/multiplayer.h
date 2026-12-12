#ifndef __MULTIPLAYER_H__
#define __MULTIPLAYER_H__

#include "pico/stdlib.h"

#define MP_BAUD 460800

//a frame is the type, the payload and a CRC-16, COBS encoded and ended by a 0x00 byte. A frame
//with a lost or garbled byte fails its CRC and is dropped; the next one is read normally.
#define MP_MAX_PAYLOAD 21
#define MP_FRAME_BYTES(payload) ((payload) + 5)  //type, CRC, COBS overhead, delimiter
//bit times from a frame starting to go out to its handler running: the receive interrupt fires every
//4 bytes, and a last partial group waits for the UART's 32-bit receive timeout
#define MP_FRAME_BITS(payload) (MP_FRAME_BYTES(payload) * 10 + (MP_FRAME_BYTES(payload) % 4 ? 32 : 0))

typedef enum {
    MP_PING = 1,        //u8 mp_ping_t
    MP_PONG,            //u8 mp_ping_t
    MP_LINES,           //u8 garbage lines sent
    MP_GAME_OVER,       //u8 mp_over_t
    MP_PAUSE,           //u8 paused
    MP_LOBBY,           //mp_lobby_t, repeated while in the multiplayer lobby
    MP_FINAL,           //u32 blitz score at time up
    MP_MUSIC_SYNC,      //mp_music_sync_t
    MP_MUSIC_WANT,      //u8 song wanted | game flag
    MP_MUSIC_PAUSE,     //u8 paused
    MP_MUSIC_OFF,
    MP_SETTINGS,        //mp_settings_t
    MP_SCORES_SUMMARY,  //mp_scores_summary_t
    MP_SCORES_ENTRY,    //mp_scores_entry_t, one score of a table send
    MP_ADMIN_LOCK,      //repeated while in the admin panel
    MP_POWER,           //u8 mp_power_t
    MP_SLEEP_READY,     //u8, repeated: idle on the title screen long enough to sleep, or asleep
    MP_NUM_TYPES
} mp_type_t;

typedef enum { mp_ping_hello, mp_ping_sync, mp_ping_game } mp_ping_t;
typedef enum { mp_over_lost, mp_over_quit, mp_over_won } mp_over_t;
//sleep, restart and demo (the idle demo) are followed only on the title screen
typedef enum { mp_power_sleep, mp_power_restart, mp_power_wake, mp_power_demo } mp_power_t;
//the host is choosing, or has chosen and waits for a guest
typedef enum { mp_lobby_guest, mp_lobby_choosing, mp_lobby_ready } mp_lobby_role_t;

typedef struct __attribute__((packed)) mp_lobby_s {
    uint8_t role;
    uint32_t nonce;  //two consoles entering at once both host: the lower nonce joins instead
    //the host's choice, once ready
    uint8_t mode;
    uint8_t level;
    uint8_t length;
    uint8_t timer;
} mp_lobby_t;

typedef struct __attribute__((packed)) {
    uint32_t pos;    //song sample at the output as the frame starts going out
    uint8_t now;     //song playing | game flag
    uint8_t want;
    uint8_t paused;
} mp_music_sync_t;

typedef struct __attribute__((packed)) {
    uint8_t song_choice;
    uint8_t music;   //volume steps
    uint8_t sfx;
    uint8_t flags;
    uint16_t display;
} mp_settings_t;

typedef struct __attribute__((packed)) {
    uint32_t sum;
    uint16_t epoch;
} mp_scores_summary_t;

typedef struct __attribute__((packed)) {
    uint16_t epoch;
    uint64_t name_score;  //6-bit character codes, first highest, the score from bit 36, the board from 60
    uint32_t id;
} mp_scores_entry_t;

extern volatile bool received_ping;
extern volatile bool mp_sync_ready;
extern volatile bool mp_sync_awaiting;
extern volatile int mp_pause_received;
extern volatile bool mp_game_conn_received;
extern volatile bool mp_peer_final_heard;
extern volatile uint32_t mp_peer_final_score;

//a reply takes ~0.4 ms (two frames plus the UART's receive timeout on each side);
//this only limits how long "no console found" takes, a found console returns as soon as it replies
#define MP_HANDSHAKE_TIMEOUT_US 3000

void mp_uart_init();
//queues a frame, from anywhere; false if the queue is full. Music and handshake frames go out first
bool mp_send(mp_type_t type, const void *payload, int len);
static inline bool mp_send_u8(mp_type_t type, uint8_t value) { return mp_send(type, &value, 1); }
//with interrupts off: how long until a frame of this type sent now starts going out
uint32_t mp_send_delay_ns(mp_type_t type);
void mp_drain_rx();

//try handshake by sending ping and waiting for pong
bool mp_handshake_blocking(uint64_t timeout_us);

#endif
