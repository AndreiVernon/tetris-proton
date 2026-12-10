#include <string.h>
#include "pico/stdlib.h"
#include "pico/rand.h"
#include "pico/multicore.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "scores.h"
#include "multiplayer.h"
#include "tetris.h"

//a ring of 16-byte records at the end of flash, which uploads don't erase. A save programs one
//record into blank flash (~1 ms); erasing only happens at boot, when the records are compacted.
#define STORE_SECTORS 8
#define STORE_OFFSET (PICO_FLASH_SIZE_BYTES - STORE_SECTORS * FLASH_SECTOR_SIZE)
#define RECORD_SIZE 16
#define RECORD_DATA 14  //then a CRC-16
#define RECORD_MAGIC 0x5C  //a classic score
#define EPOCH_MAGIC 0x5D   //the table's epoch, the first record of a compacted table
#define BOARD_MAGIC 0x60   //+ board, a score on another board
#define SLOTS_PER_PAGE ((int)(FLASH_PAGE_SIZE / RECORD_SIZE))
#define SLOTS_PER_SECTOR ((int)(FLASH_SECTOR_SIZE / RECORD_SIZE))
#define TOTAL_SLOTS (STORE_SECTORS * SLOTS_PER_SECTOR)

//compacting writes a full copy of the table before erasing the old one
_Static_assert(1 + NUM_BOARDS * BOARD_MAX <= STORE_SECTORS / 2 * SLOTS_PER_SECTOR, "two copies of the table must fit");

//each console sends a checksum of its table every SUMMARY_MS; on a mismatch the other sends its
//whole table, a run of RUN_ENTRIES every RUN_MS. Both then hold the merged top BOARD_MAX of each board.
//Removing scores raises the epoch: a console that sees a higher one drops its table for the other's,
//so the removed scores can't merge back in.
#define SUMMARY_MS 1000
#define RUN_MS 50
#define RUN_ENTRIES 10
#define RX_QUEUE 20
#define ADMIN_LOCK_US 200000
#define ADMIN_LOCK_TIMEOUT_US 500000

score_entry_t high_scores[NUM_BOARDS][BOARD_KEEP];
int num_high_scores[NUM_BOARDS];
static int num_kept[NUM_BOARDS];  //shown and below

static uint16_t epoch;
static bool needs_compact;  //the table was replaced by the other console's
//after the other console removes scores, its table is collected here and replaces this one once it's
//whole (matches the other's checksum), so the old table stays up instead of an empty one
static score_entry_t staged[NUM_BOARDS][BOARD_KEEP];
static int num_staged[NUM_BOARDS];
static bool staging;
static uint32_t staging_target;
static int write_slot = -1;  //-1: none known

static int send_pos = -1;  //next entry of a whole-table send, counting through the boards; -1 when not sending
static score_entry_t send_new[4];
static int num_send_new;
static uint32_t last_summary_ms, last_run_ms;

static volatile bool peer_sum_ready;
static volatile uint32_t peer_sum;
static volatile uint16_t peer_epoch;

static bool admin_active;
static uint32_t last_lock_us;
static volatile bool peer_lock_heard;
static volatile uint32_t peer_lock_us;
static score_entry_t rx_queue[RX_QUEUE];
static volatile int rx_queued;

static const char code_chars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
#define NUM_CHAR_CODES ((int)sizeof(code_chars) - 1)

static int char_code(char c) {
    const char *p = c ? strchr(code_chars, c) : NULL;
    return p ? p - code_chars : -1;
}

char name_char_step(char c, int dir) {
    int code = char_code(c);
    if (code < 0) code = 0;
    return code_chars[(code + dir + NUM_CHAR_CODES) % NUM_CHAR_CODES];
}

//left aligned: leading spaces moved to the end
static void tidy_name(char name[NAME_LEN]) {
    int lead = 0;
    while (lead < NAME_LEN && name[lead] == ' ') lead++;
    memmove(name, name + lead, NAME_LEN - lead);
    memset(name + NAME_LEN - lead, ' ', lead);
}

void name_text(const char name[NAME_LEN], char text[NAME_LEN + 1]) {
    int len = NAME_LEN;
    while (len > 0 && name[len - 1] == ' ') len--;
    memcpy(text, name, len);
    text[len] = '\0';
}

static uint16_t crc16(const uint8_t *data, int len) {
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    return crc;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, int len) {
    for (int i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
    }
    return crc;
}

//best first; equal values by id, so both consoles keep the same order
static bool ranks_above(const score_entry_t *a, const score_entry_t *b) {
    if (a->score != b->score) return board_info[a->board].lower_better ? a->score < b->score : a->score > b->score;
    return a->id < b->id;
}

static bool same_entry(const score_entry_t *a, const score_entry_t *b) {
    return a->id == b->id && a->score == b->score && a->board == b->board && !memcmp(a->name, b->name, NAME_LEN);
}

//returns its place, -1 if it didn't make the kept ones or is already in them
static int insert_into(score_entry_t tables[][BOARD_KEEP], int counts[], const score_entry_t *e) {
    score_entry_t *table = tables[e->board];
    int *count = &counts[e->board];

    for (int i = 0; i < *count; i++) {
        if (same_entry(&table[i], e)) return -1;
    }

    int pos = 0;
    while (pos < *count && ranks_above(&table[pos], e)) pos++;
    if (pos >= BOARD_KEEP) return -1;

    const int kept = *count < BOARD_KEEP ? *count : BOARD_KEEP - 1;
    memmove(&table[pos + 1], &table[pos], (kept - pos) * sizeof(score_entry_t));
    table[pos] = *e;
    if (*count < BOARD_KEEP) (*count)++;
    return pos;
}

static void count_shown() {
    for (int b = 0; b < NUM_BOARDS; b++) num_high_scores[b] = num_kept[b] < BOARD_MAX ? num_kept[b] : BOARD_MAX;
}

static int insert_entry(const score_entry_t *e) {
    const int place = insert_into(high_scores, num_kept, e);
    count_shown();
    return place;
}

static int total_scores() {
    int n = 0;
    for (int b = 0; b < NUM_BOARDS; b++) n += num_high_scores[b];
    return n;
}

//the k-th score counting through the boards in order
static score_entry_t *entry_at(int k) {
    for (int b = 0; b < NUM_BOARDS; b++) {
        if (k < num_high_scores[b]) return &high_scores[b][k];
        k -= num_high_scores[b];
    }
    return NULL;
}

int scores_place(board_t board, uint32_t value) {
    if (board < 0 || board >= NUM_BOARDS) return -1;
    if (value > SCORE_MAX) value = SCORE_MAX;

    const bool lower = board_info[board].lower_better;
    const score_entry_t *table = high_scores[board];
    int place = 0;
    while (place < num_high_scores[board] && (lower ? table[place].score <= value : table[place].score >= value)) place++;
    return place < BOARD_MAX ? place : -1;
}

static bool valid_entry(const score_entry_t *e) {
    if (e->board >= NUM_BOARDS) return false;
    for (int i = 0; i < NAME_LEN; i++) {
        if (char_code(e->name[i]) < 0) return false;
    }
    return e->score <= SCORE_MAX;
}

static void seal_record(uint8_t *rec) {
    const uint16_t crc = crc16(rec, RECORD_DATA);
    rec[14] = crc;
    rec[15] = crc >> 8;
}

static bool record_ok(const uint8_t *rec, uint8_t magic) {
    return rec[0] == magic && crc16(rec, RECORD_DATA) == (rec[14] | rec[15] << 8);
}

//each board's number in flash records. A removed board's number isn't reused: its old records are
//dropped instead of landing on another board
static const uint8_t board_codes[NUM_BOARDS] = {
    [BOARD_CLASSIC] = 0, [BOARD_SPRINT_20] = 1, [BOARD_SPRINT_40] = 2,
    [BOARD_CHEESE_10] = 3, [BOARD_CHEESE_20] = 4, [BOARD_CHEESE_40] = 5,
    //6: cheese 100
    [BOARD_BLITZ] = 7, [BOARD_SURVIVAL] = 8,
};
#define MAX_BOARD_CODE 8
_Static_assert(BOARD_MAGIC + MAX_BOARD_CODE < 0x100, "board record magic");

static uint8_t record_magic(int board) {
    return board ? BOARD_MAGIC + board_codes[board] : RECORD_MAGIC;
}

//-1 if it isn't a score, or is on a removed board
static int record_board(const uint8_t *rec) {
    if (rec[0] == RECORD_MAGIC) return 0;
    if (rec[0] <= BOARD_MAGIC || rec[0] > BOARD_MAGIC + MAX_BOARD_CODE) return -1;
    for (int b = 1; b < NUM_BOARDS; b++) {
        if (board_codes[b] == rec[0] - BOARD_MAGIC) return b;
    }
    return -1;
}

static void encode_record(const score_entry_t *e, uint8_t *rec) {
    rec[0] = record_magic(e->board);
    memcpy(&rec[1], e->name, NAME_LEN);
    for (int i = 0; i < 3; i++) rec[7 + i] = e->score >> (8 * i);
    for (int i = 0; i < 4; i++) rec[10 + i] = e->id >> (8 * i);
    seal_record(rec);
}

static void encode_epoch(uint8_t *rec) {
    memset(rec, 0, RECORD_DATA);
    rec[0] = EPOCH_MAGIC;
    rec[1] = epoch;
    rec[2] = epoch >> 8;
    seal_record(rec);
}

static bool decode_record(const uint8_t *rec, score_entry_t *e) {
    const int board = record_board(rec);
    if (board < 0 || !record_ok(rec, rec[0])) return false;
    e->board = board;
    memcpy(e->name, &rec[1], NAME_LEN);
    tidy_name(e->name);
    e->score = 0;
    for (int i = 0; i < 3; i++) e->score |= (uint32_t)rec[7 + i] << (8 * i);
    e->id = 0;
    for (int i = 0; i < 4; i++) e->id |= (uint32_t)rec[10 + i] << (8 * i);
    e->stored = true;
    return valid_entry(e);
}

static const uint8_t *slot_ptr(int slot) {
    return (const uint8_t *)(XIP_BASE + STORE_OFFSET + slot * RECORD_SIZE);
}

static bool slot_blank(int slot) {
    const uint8_t *p = slot_ptr(slot);
    for (int i = 0; i < RECORD_SIZE; i++) {
        if (p[i] != 0xFF) return false;
    }
    return true;
}

static bool sector_blank(int sector) {
    for (int i = 0; i < SLOTS_PER_SECTOR; i++) {
        if (!slot_blank(sector * SLOTS_PER_SECTOR + i)) return false;
    }
    return true;
}

//the blank slot right after the used ones, -1 if there's none
static int find_write_slot() {
    bool any_used = false;
    for (int slot = 0; slot < TOTAL_SLOTS; slot++) {
        if (!slot_blank(slot)) {
            any_used = true;
        } else if (!slot_blank((slot + TOTAL_SLOTS - 1) % TOTAL_SLOTS)) {
            return slot;
        }
    }
    return any_used ? -1 : 0;
}

//nothing can read flash while it's written: core 1 waits in RAM (once it's running) and interrupts are off
static void flash_op(uint32_t offset, const uint8_t *page) {
    const bool lockout = multicore_lockout_victim_is_initialized(1);
    if (lockout) multicore_lockout_start_blocking();
    const uint32_t irq = save_and_disable_interrupts();
    if (page) flash_range_program(offset, page, FLASH_PAGE_SIZE);
    else flash_range_erase(offset, FLASH_SECTOR_SIZE);
    restore_interrupts(irq);
    if (lockout) multicore_lockout_end_blocking();
}

//false when the store is full
static bool store_entry(score_entry_t *e) {
    if (write_slot < 0 || !slot_blank(write_slot)) write_slot = find_write_slot();
    if (write_slot < 0) return false;

    //programming 0xFF leaves the other records in the page as they are
    uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof(page));
    encode_record(e, &page[(write_slot % SLOTS_PER_PAGE) * RECORD_SIZE]);
    flash_op(STORE_OFFSET + (write_slot / SLOTS_PER_PAGE) * FLASH_PAGE_SIZE, page);

    write_slot = (write_slot + 1) % TOTAL_SLOTS;
    e->stored = true;
    return true;
}

//records in a compacted table, and the sectors they take
static int table_records() {
    return (epoch > 0) + total_scores();
}

static int table_sectors() {
    const int records = table_records();
    return records ? (records + SLOTS_PER_SECTOR - 1) / SLOTS_PER_SECTOR : 1;
}

//sector is one of the run of count sectors from first, around the ring
static bool in_run(int sector, int first, int count) {
    return (sector - first + STORE_SECTORS) % STORE_SECTORS < count;
}

//rewrites the table into a run of blank sectors, then erases the rest; a reset midway leaves both copies
static void compact() {
    const int sectors = table_sectors();
    int target = -1;
    const int start = write_slot >= 0 ? write_slot / SLOTS_PER_SECTOR : 0;
    for (int i = 0; i < STORE_SECTORS && target < 0; i++) {
        const int first = (start + i) % STORE_SECTORS;
        bool blank = true;
        for (int s = 0; s < sectors && blank; s++) blank = sector_blank((first + s) % STORE_SECTORS);
        if (blank) target = first;
    }
    if (target < 0) {
        target = 0;
        for (int s = 0; s < sectors; s++) flash_op(STORE_OFFSET + s * FLASH_SECTOR_SIZE, NULL);
    }

    const int has_epoch = epoch > 0;
    const int records = table_records();
    uint8_t page[FLASH_PAGE_SIZE];
    for (int i = 0; i < records; i += SLOTS_PER_PAGE) {
        memset(page, 0xFF, sizeof(page));
        for (int j = 0; j < SLOTS_PER_PAGE && i + j < records; j++) {
            const int k = i + j - has_epoch;
            if (k < 0) {
                encode_epoch(&page[j * RECORD_SIZE]);
            } else {
                score_entry_t *e = entry_at(k);
                encode_record(e, &page[j * RECORD_SIZE]);
                e->stored = true;
            }
        }
        const int slot = (target * SLOTS_PER_SECTOR + i) % TOTAL_SLOTS;  //pages don't cross sectors
        flash_op(STORE_OFFSET + slot * RECORD_SIZE, page);
    }

    for (int sector = 0; sector < STORE_SECTORS; sector++) {
        if (!in_run(sector, target, sectors) && !sector_blank(sector)) flash_op(STORE_OFFSET + sector * FLASH_SECTOR_SIZE, NULL);
    }
    write_slot = (target * SLOTS_PER_SECTOR + records) % TOTAL_SLOTS;
    needs_compact = false;
}

void scores_init() {
    extern char __flash_binary_end;
    hard_assert((uintptr_t)&__flash_binary_end - XIP_BASE <= STORE_OFFSET);

    memset(num_kept, 0, sizeof(num_kept));
    int used_sectors = 0;
    for (int sector = 0; sector < STORE_SECTORS; sector++) {
        bool used = false;
        for (int i = 0; i < SLOTS_PER_SECTOR; i++) {
            const int slot = sector * SLOTS_PER_SECTOR + i;
            if (slot_blank(slot)) continue;
            used = true;
            const uint8_t *rec = slot_ptr(slot);
            score_entry_t e;
            if (decode_record(rec, &e)) {
                insert_entry(&e);
            } else if (record_ok(rec, EPOCH_MAGIC)) {
                const uint16_t found = rec[1] | rec[2] << 8;
                if (found > epoch) epoch = found;
            }
        }
        used_sectors += used;
    }

    //flash can still hold records that were pushed below the shown ones: they're gone from here on
    for (int b = 0; b < NUM_BOARDS; b++) {
        if (num_kept[b] > BOARD_MAX) num_kept[b] = BOARD_MAX;
    }
    count_shown();

    write_slot = find_write_slot();
    if (used_sectors > table_sectors()) compact();
}

void scores_flush() {
    if (needs_compact) {
        compact();
        return;
    }
    for (int b = 0; b < NUM_BOARDS; b++) {
        for (int i = 0; i < num_high_scores[b]; i++) {
            if (!high_scores[b][i].stored && !store_entry(&high_scores[b][i])) return;
        }
    }
}

int scores_save(board_t board, const char name[NAME_LEN], uint32_t value) {
    score_entry_t e;
    memcpy(e.name, name, NAME_LEN);
    tidy_name(e.name);
    e.score = value > SCORE_MAX ? SCORE_MAX : value;
    e.id = get_rand_32();
    e.board = board;
    e.stored = false;

    const int place = insert_entry(&e);
    if (place < 0) return -1;
    if (staging) insert_into(staged, num_staged, &e);
    scores_flush();
    if (num_send_new < (int)count_of(send_new)) send_new[num_send_new++] = e;
    return place < BOARD_MAX ? place : -1;
}

static void table_replaced() {
    epoch++;
    staging = false;
    num_send_new = 0;
    send_pos = -1;
    last_summary_ms = to_ms_since_boot(get_absolute_time()) - SUMMARY_MS;  //tell the other console now
    compact();
}

void scores_remove(board_t board, int index) {
    if (board < 0 || board >= NUM_BOARDS || index < 0 || index >= num_high_scores[board]) return;
    score_entry_t *table = high_scores[board];
    memmove(&table[index], &table[index + 1], (num_kept[board] - index - 1) * sizeof(score_entry_t));
    num_kept[board]--;
    count_shown();  //the best one below the shown moves up into them
    table_replaced();
}

void scores_reset(board_t board) {
    if (board < 0 || board >= NUM_BOARDS) return;
    num_kept[board] = 0;
    count_shown();
    table_replaced();
}

static void encode_entry(const score_entry_t *e, mp_scores_entry_t *out) {
    uint64_t name = 0;
    for (int i = 0; i < NAME_LEN; i++) name = (name << 6) | char_code(e->name[i]);
    out->epoch = epoch;
    out->name_score = name | (uint64_t)e->score << (6 * NAME_LEN) | (uint64_t)e->board << (6 * NAME_LEN + 24);
    out->id = e->id;
}

static bool decode_entry(const mp_scores_entry_t *in, score_entry_t *e) {
    uint64_t bits = in->name_score;
    for (int i = NAME_LEN - 1; i >= 0; i--) {
        const int code = bits & 0x3F;
        if (code >= NUM_CHAR_CODES) return false;
        e->name[i] = code_chars[code];
        bits >>= 6;
    }
    tidy_name(e->name);
    e->score = bits & 0xFFFFFF;
    e->board = bits >> 24;
    e->id = in->id;
    e->stored = false;
    return valid_entry(e);
}

//of the shown ones
static uint32_t sum_of(score_entry_t tables[][BOARD_KEEP], const int counts[]) {
    uint32_t crc = 0xFFFFFFFF;
    uint8_t rec[RECORD_SIZE];
    for (int b = 0; b < NUM_BOARDS; b++) {
        for (int i = 0; i < counts[b] && i < BOARD_MAX; i++) {
            encode_record(&tables[b][i], rec);
            crc = crc32_update(crc, rec, RECORD_DATA);
        }
    }
    return ~crc;
}

//while staging, the table being collected: the other console sees what's still missing
static uint32_t table_sum() {
    return staging ? sum_of(staged, num_staged) : sum_of(high_scores, num_high_scores);
}

static void send_entry(const score_entry_t *e) {
    mp_scores_entry_t entry;
    encode_entry(e, &entry);
    mp_send(MP_SCORES_ENTRY, &entry, sizeof(entry));
}

void scores_tick() {
    score_entry_t got[RX_QUEUE];
    const uint32_t irq = save_and_disable_interrupts();
    const int num_got = rx_queued;
    memcpy(got, rx_queue, num_got * sizeof(score_entry_t));
    rx_queued = 0;
    const bool sum_ready = peer_sum_ready;
    const uint32_t sum = peer_sum;
    const uint16_t sum_epoch = peer_epoch;
    peer_sum_ready = false;
    restore_interrupts(irq);

    //written at the next screen change (scores_flush) or with this console's next save
    for (int i = 0; i < num_got; i++) {
        if (staging) insert_into(staged, num_staged, &got[i]);
        else insert_entry(&got[i]);
    }

    //newer by less than half the range, so the epoch can wrap around
    if (sum_ready && (int16_t)(sum_epoch - epoch) > 0) {
        epoch = sum_epoch;
        staging = true;
        memset(num_staged, 0, sizeof(num_staged));
        num_send_new = 0;
        send_pos = -1;
        last_summary_ms = to_ms_since_boot(get_absolute_time()) - SUMMARY_MS;  //ask for the table now
    }

    if (sum_ready && sum_epoch == epoch) {
        if (staging) staging_target = sum;
        else if (sum != table_sum() && send_pos < 0) send_pos = 0;
    }

    if (staging && (sum_ready || num_got) && sum_of(staged, num_staged) == staging_target) {
        memcpy(high_scores, staged, sizeof(staged));
        memcpy(num_kept, num_staged, sizeof(num_staged));
        count_shown();
        staging = false;
        needs_compact = true;
    }

    if (admin_active && time_us_32() - last_lock_us >= ADMIN_LOCK_US) {
        mp_send(MP_ADMIN_LOCK, NULL, 0);
        last_lock_us = time_us_32();
    }

    if (in_game) return;

    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (now - last_run_ms >= RUN_MS) {
        if (num_send_new) {
            for (int i = 0; i < num_send_new; i++) send_entry(&send_new[i]);
            num_send_new = 0;
            last_run_ms = now;
        } else if (send_pos >= 0) {
            const int total = total_scores();
            for (int i = 0; i < RUN_ENTRIES && send_pos < total; i++) send_entry(entry_at(send_pos++));
            if (send_pos >= total) send_pos = -1;
            last_run_ms = now;
        }
    }

    if (now - last_summary_ms >= SUMMARY_MS) {
        const mp_scores_summary_t summary = {.sum = table_sum(), .epoch = epoch};
        mp_send(MP_SCORES_SUMMARY, &summary, sizeof(summary));
        last_summary_ms = now;
    }
}

bool scores_admin_begin() {
    const uint32_t irq = save_and_disable_interrupts();
    const bool busy = peer_lock_heard && time_us_32() - peer_lock_us < ADMIN_LOCK_TIMEOUT_US;
    if (!busy) peer_lock_heard = false;  //from here on, any lock heard means both are in
    restore_interrupts(irq);
    if (busy) return false;

    admin_active = true;
    last_lock_us = time_us_32();
    mp_send(MP_ADMIN_LOCK, NULL, 0);
    return true;
}

bool scores_admin_contested() {
    return peer_lock_heard;
}

void scores_admin_end() {
    admin_active = false;
}

void scores_peer_admin_lock() {
    peer_lock_us = time_us_32();
    peer_lock_heard = true;
}

void scores_peer_summary(const mp_scores_summary_t *summary) {
    peer_sum = summary->sum;
    peer_epoch = summary->epoch;
    peer_sum_ready = true;
}

void scores_peer_entry(const mp_scores_entry_t *entry) {
    if (entry->epoch != epoch) return;  //from before a removal, or after one not seen yet
    if (rx_queued >= RX_QUEUE) return;  //the next checksum mismatch sends it again
    if (decode_entry(entry, &rx_queue[rx_queued])) rx_queued++;
}

//blocked anywhere in a name
static const char *const rude_parts[] = {
    "NIGG", "NIGA", "NIGR", "NIGER", "NIBBA", "FAG", "KIKE", "KYKE", "CHINK", "WETBAK",
    "TRANNY", "TRANNI", "RETARD", "BEANER", "JIGABO",
};
//blocked only as a whole word (or its plural), since they're also inside normal words: spice, raccoon
static const char *const rude_words[] = {"NIG", "SPIC", "COON", "PAKI", "GOOK", "DYKE", "SAMBO"};

static bool is_word(const char *token, int len, const char *word) {
    const int word_len = strlen(word);
    if (len != word_len && !(len == word_len + 1 && token[word_len] == 'S')) return false;
    return !strncmp(token, word, word_len);
}

bool name_is_rude(const char name[NAME_LEN]) {
    //look-alike digits read as letters; the anywhere check ignores spaces
    static const char digit_letters[] = "OIZEASGTBG";
    char plain[NAME_LEN + 1], joined[NAME_LEN + 1];
    int joined_len = 0;
    for (int i = 0; i < NAME_LEN; i++) {
        char c = name[i];
        if (c >= '0' && c <= '9') c = digit_letters[c - '0'];
        plain[i] = c;
        if (c != ' ') joined[joined_len++] = c;
    }
    plain[NAME_LEN] = '\0';
    joined[joined_len] = '\0';

    for (size_t i = 0; i < count_of(rude_parts); i++) {
        if (strstr(joined, rude_parts[i])) return true;
    }

    for (size_t i = 0; i < count_of(rude_words); i++) {
        if (is_word(joined, joined_len, rude_words[i])) return true;
        for (const char *p = plain; *p;) {
            while (*p == ' ') p++;
            const char *start = p;
            while (*p && *p != ' ') p++;
            if (p > start && is_word(start, p - start, rude_words[i])) return true;
        }
    }
    return false;
}
