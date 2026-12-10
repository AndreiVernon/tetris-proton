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
#define RECORD_MAGIC 0x5C
#define EPOCH_MAGIC 0x5D  //the table's epoch, the first record of a compacted table
#define SLOTS_PER_PAGE ((int)(FLASH_PAGE_SIZE / RECORD_SIZE))
#define SLOTS_PER_SECTOR ((int)(FLASH_SECTOR_SIZE / RECORD_SIZE))
#define TOTAL_SLOTS (STORE_SECTORS * SLOTS_PER_SECTOR)

//each console sends a checksum of its table every SUMMARY_MS; on a mismatch the other sends its
//whole table, a run of RUN_ENTRIES every RUN_MS. Both then hold the merged top MAX_SCORES.
//Removing scores raises the epoch: a console that sees a higher one drops its table for the other's,
//so the removed scores can't merge back in.
#define SUMMARY_MS 1000
#define RUN_MS 50
#define RUN_ENTRIES 10
#define ENTRY_NIBBLES 23  //name 36 bits, score 24, id 32
#define SUMMARY_NIBBLES 12  //checksum, epoch
#define RUN_NIBBLES (4 + RUN_ENTRIES * ENTRY_NIBBLES + 4)  //epoch, entries, CRC
#define RX_QUEUE 20
#define ADMIN_LOCK_US 200000
#define ADMIN_LOCK_TIMEOUT_US 500000

score_entry_t high_scores[MAX_SCORES];
int num_high_scores;

static uint16_t epoch;
static bool needs_compact;  //the table was replaced by the other console's
//after the other console removes scores, its table is collected here and replaces this one once it's
//whole (matches the other's checksum), so the old table stays up instead of an empty one
static score_entry_t staged[MAX_SCORES];
static int num_staged;
static bool staging;
static uint32_t staging_target;
static int write_slot = -1;  //-1: none known

static int send_pos = -1;  //next entry of a whole-table send, -1 when not sending
static score_entry_t send_new[4];
static int num_send_new;
static uint32_t last_summary_ms, last_run_ms;

static uint8_t rx_nibbles[RUN_NIBBLES];
static int rx_count;  //past RUN_NIBBLES after an overflow, until the next end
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

//highest score first; equal scores by id, so both consoles keep the same order
static bool ranks_above(const score_entry_t *a, const score_entry_t *b) {
    return a->score != b->score ? a->score > b->score : a->id < b->id;
}

static bool same_entry(const score_entry_t *a, const score_entry_t *b) {
    return a->id == b->id && a->score == b->score && !memcmp(a->name, b->name, NAME_LEN);
}

//returns its place, -1 if it didn't make the table or is already in it
static int insert_into(score_entry_t *table, int *count, const score_entry_t *e) {
    for (int i = 0; i < *count; i++) {
        if (same_entry(&table[i], e)) return -1;
    }

    int pos = 0;
    while (pos < *count && ranks_above(&table[pos], e)) pos++;
    if (pos >= MAX_SCORES) return -1;

    const int kept = *count < MAX_SCORES ? *count : MAX_SCORES - 1;
    memmove(&table[pos + 1], &table[pos], (kept - pos) * sizeof(score_entry_t));
    table[pos] = *e;
    if (*count < MAX_SCORES) (*count)++;
    return pos;
}

static int insert_entry(const score_entry_t *e) {
    return insert_into(high_scores, &num_high_scores, e);
}

int scores_place(uint32_t score) {
    if (score < MIN_SAVED_SCORE) return -1;
    int place = 0;
    while (place < num_high_scores && high_scores[place].score >= score) place++;
    return place < MAX_SCORES ? place : -1;
}

static bool valid_entry(const score_entry_t *e) {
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

static void encode_record(const score_entry_t *e, uint8_t *rec) {
    rec[0] = RECORD_MAGIC;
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
    if (!record_ok(rec, RECORD_MAGIC)) return false;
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

//rewrites the table into one blank sector, then erases the rest; a reset midway leaves both copies
static void compact() {
    int target = -1;
    const int start = write_slot >= 0 ? write_slot / SLOTS_PER_SECTOR : 0;
    for (int i = 0; i < STORE_SECTORS && target < 0; i++) {
        const int sector = (start + i) % STORE_SECTORS;
        if (sector_blank(sector)) target = sector;
    }
    if (target < 0) {
        target = 0;
        flash_op(STORE_OFFSET, NULL);
    }

    const int has_epoch = epoch > 0;
    const int records = has_epoch + num_high_scores;
    uint8_t page[FLASH_PAGE_SIZE];
    for (int i = 0; i < records; i += SLOTS_PER_PAGE) {
        memset(page, 0xFF, sizeof(page));
        for (int j = 0; j < SLOTS_PER_PAGE && i + j < records; j++) {
            const int k = i + j - has_epoch;
            if (k < 0) {
                encode_epoch(&page[j * RECORD_SIZE]);
            } else {
                encode_record(&high_scores[k], &page[j * RECORD_SIZE]);
                high_scores[k].stored = true;
            }
        }
        flash_op(STORE_OFFSET + target * FLASH_SECTOR_SIZE + i * RECORD_SIZE, page);
    }

    for (int sector = 0; sector < STORE_SECTORS; sector++) {
        if (sector != target && !sector_blank(sector)) flash_op(STORE_OFFSET + sector * FLASH_SECTOR_SIZE, NULL);
    }
    write_slot = target * SLOTS_PER_SECTOR + records;
    needs_compact = false;
}

void scores_init() {
    extern char __flash_binary_end;
    hard_assert((uintptr_t)&__flash_binary_end - XIP_BASE <= STORE_OFFSET);

    num_high_scores = 0;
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

    write_slot = find_write_slot();
    if (used_sectors > 1) compact();
}

void scores_flush() {
    if (needs_compact) {
        compact();
        return;
    }
    for (int i = 0; i < num_high_scores; i++) {
        if (!high_scores[i].stored && !store_entry(&high_scores[i])) return;
    }
}

int scores_save(const char name[NAME_LEN], uint32_t score) {
    score_entry_t e;
    memcpy(e.name, name, NAME_LEN);
    tidy_name(e.name);
    e.score = score > SCORE_MAX ? SCORE_MAX : score;
    e.id = get_rand_32();
    e.stored = false;

    const int place = insert_entry(&e);
    if (place < 0) return -1;
    if (staging) insert_into(staged, &num_staged, &e);
    scores_flush();
    if (num_send_new < (int)count_of(send_new)) send_new[num_send_new++] = e;
    return place;
}

static void table_replaced() {
    epoch++;
    staging = false;
    num_send_new = 0;
    send_pos = -1;
    last_summary_ms = to_ms_since_boot(get_absolute_time()) - SUMMARY_MS;  //tell the other console now
    compact();
}

void scores_remove(int index) {
    if (index < 0 || index >= num_high_scores) return;
    memmove(&high_scores[index], &high_scores[index + 1], (num_high_scores - index - 1) * sizeof(score_entry_t));
    num_high_scores--;
    table_replaced();
}

void scores_reset() {
    num_high_scores = 0;
    table_replaced();
}

static int put_nibbles(uint8_t *out, int pos, uint64_t value, int bits) {
    for (int shift = bits - 4; shift >= 0; shift -= 4) out[pos++] = (value >> shift) & 0xF;
    return pos;
}

static uint64_t get_nibbles(const uint8_t *in, int *pos, int bits) {
    uint64_t value = 0;
    for (int i = 0; i < bits / 4; i++) value = (value << 4) | in[(*pos)++];
    return value;
}

static int encode_entry(const score_entry_t *e, uint8_t *out, int pos) {
    uint64_t name = 0;
    for (int i = 0; i < NAME_LEN; i++) name = (name << 6) | char_code(e->name[i]);
    pos = put_nibbles(out, pos, name, 6 * NAME_LEN);
    pos = put_nibbles(out, pos, e->score, 24);
    return put_nibbles(out, pos, e->id, 32);
}

static bool decode_entry(const uint8_t *in, score_entry_t *e) {
    int pos = 0;
    uint64_t name = get_nibbles(in, &pos, 6 * NAME_LEN);
    for (int i = NAME_LEN - 1; i >= 0; i--) {
        const int code = name & 0x3F;
        if (code >= NUM_CHAR_CODES) return false;
        e->name[i] = code_chars[code];
        name >>= 6;
    }
    tidy_name(e->name);
    e->score = get_nibbles(in, &pos, 24);
    e->id = get_nibbles(in, &pos, 32);
    e->stored = false;
    return e->score <= SCORE_MAX;
}

static uint32_t sum_of(const score_entry_t *table, int count) {
    uint32_t crc = 0xFFFFFFFF;
    uint8_t rec[RECORD_SIZE];
    for (int i = 0; i < count; i++) {
        encode_record(&table[i], rec);
        crc = crc32_update(crc, rec, RECORD_DATA);
    }
    return ~crc;
}

//while staging, the table being collected: the other console sees what's still missing
static uint32_t table_sum() {
    return staging ? sum_of(staged, num_staged) : sum_of(high_scores, num_high_scores);
}

static void send_nibbles(const uint8_t *nibbles, int count) {
    for (int i = 0; i < count; i++) mp_send_bulk(mp_msg_scores, nibbles[i]);
}

static void send_run(const score_entry_t *entries, int count) {
    uint8_t nibbles[RUN_NIBBLES];
    int n = put_nibbles(nibbles, 0, epoch, 16);
    for (int i = 0; i < count; i++) n = encode_entry(&entries[i], nibbles, n);
    n = put_nibbles(nibbles, n, crc16(nibbles, n), 16);
    send_nibbles(nibbles, n);
    mp_send_bulk(mp_msg_ctrl, mp_ctrl_scores_run);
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
        if (staging) insert_into(staged, &num_staged, &got[i]);
        else insert_entry(&got[i]);
    }

    //newer by less than half the range, so the epoch can wrap around
    if (sum_ready && (int16_t)(sum_epoch - epoch) > 0) {
        epoch = sum_epoch;
        staging = true;
        num_staged = 0;
        num_send_new = 0;
        send_pos = -1;
        last_summary_ms = to_ms_since_boot(get_absolute_time()) - SUMMARY_MS;  //ask for the table now
    }

    if (sum_ready && sum_epoch == epoch) {
        if (staging) staging_target = sum;
        else if (sum != table_sum() && send_pos < 0) send_pos = 0;
    }

    if (staging && (sum_ready || num_got) && sum_of(staged, num_staged) == staging_target) {
        memcpy(high_scores, staged, num_staged * sizeof(score_entry_t));
        num_high_scores = num_staged;
        staging = false;
        needs_compact = true;
    }

    if (admin_active && time_us_32() - last_lock_us >= ADMIN_LOCK_US) {
        mp_send_bulk(mp_msg_ctrl, mp_ctrl_admin_lock);
        last_lock_us = time_us_32();
    }

    if (in_game) return;

    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (now - last_run_ms >= RUN_MS) {
        if (num_send_new) {
            send_run(send_new, num_send_new);
            num_send_new = 0;
            last_run_ms = now;
        } else if (send_pos >= 0) {
            int count = num_high_scores - send_pos;
            if (count > RUN_ENTRIES) count = RUN_ENTRIES;
            if (count > 0) send_run(&high_scores[send_pos], count);
            send_pos += RUN_ENTRIES;
            if (send_pos >= num_high_scores) send_pos = -1;
            last_run_ms = now;
        }
    }

    if (now - last_summary_ms >= SUMMARY_MS) {
        uint8_t nibbles[SUMMARY_NIBBLES];
        const int n = put_nibbles(nibbles, 0, table_sum(), 32);
        send_nibbles(nibbles, put_nibbles(nibbles, n, epoch, 16));
        mp_send_bulk(mp_msg_ctrl, mp_ctrl_scores_summary);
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
    mp_send_bulk(mp_msg_ctrl, mp_ctrl_admin_lock);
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

void scores_peer_nibble(uint8_t nibble) {
    if (rx_count < RUN_NIBBLES) rx_nibbles[rx_count] = nibble;
    if (rx_count <= RUN_NIBBLES) rx_count++;
}

void scores_peer_ctrl(uint8_t ctrl) {
    const int n = rx_count;
    rx_count = 0;

    if (ctrl == mp_ctrl_scores_summary) {
        if (n != SUMMARY_NIBBLES) return;
        int pos = 0;
        peer_sum = get_nibbles(rx_nibbles, &pos, 32);
        peer_epoch = get_nibbles(rx_nibbles, &pos, 16);
        peer_sum_ready = true;
    } else if (ctrl == mp_ctrl_scores_run) {
        if (n > RUN_NIBBLES || n < ENTRY_NIBBLES + 8 || (n - 8) % ENTRY_NIBBLES) return;
        int pos = n - 4;
        if (get_nibbles(rx_nibbles, &pos, 16) != crc16(rx_nibbles, n - 4)) return;
        pos = 0;
        if (get_nibbles(rx_nibbles, &pos, 16) != epoch) return;  //from before a removal, or after one not seen yet

        const int count = (n - 8) / ENTRY_NIBBLES;
        if (rx_queued + count > RX_QUEUE) return;  //the next checksum mismatch sends them again
        for (int i = 0; i < count; i++) {
            if (decode_entry(&rx_nibbles[4 + i * ENTRY_NIBBLES], &rx_queue[rx_queued])) rx_queued++;
        }
    }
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
