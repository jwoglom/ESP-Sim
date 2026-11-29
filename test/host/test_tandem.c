/*
 * Host tests for the simulated Tandem pump. The message codec and the framing
 * are checked against what faketandem's own Go code gives
 * (tools/tandemgen/gen.sh writes golden_tandem.h and golden_tandem_msgs.inc).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "golden_tandem.h"
#include "tandem.h"
#include "test.h"

int failures, checks;

static inline uint32_t td_f32_bits(float f)
{
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    return bits;
}

/* ---- the generated codec ---------------------------------------------------- */

static void test_messages_against_faketandem(void)
{
#include "golden_tandem_msgs.inc"
}

static void test_message_table(void)
{
    CHECK(strcmp(td_msg_table[TD_API_VERSION_REQUEST].name, "ApiVersionRequest") == 0);
    CHECK(td_msg_table[TD_API_VERSION_REQUEST].pair == TD_API_VERSION_RESPONSE);
    CHECK(td_msg_table[TD_API_VERSION_RESPONSE].pair == TD_API_VERSION_REQUEST);
    CHECK(td_msg_find(TD_CHR_CURRENT_STATUS, TD_OP_API_VERSION_REQUEST, true) == TD_API_VERSION_REQUEST);
    CHECK(td_msg_find(TD_CHR_CURRENT_STATUS, TD_OP_API_VERSION_RESPONSE, false) == TD_API_VERSION_RESPONSE);
    CHECK(td_msg_find(TD_CHR_CONTROL, TD_OP_INITIATE_BOLUS_REQUEST, true) == TD_INITIATE_BOLUS_REQUEST);
    CHECK(td_msg_table[TD_INITIATE_BOLUS_REQUEST].flags & TD_MSG_SIGNED);
    CHECK(td_msg_table[TD_INITIATE_BOLUS_REQUEST].flags & TD_MSG_MODIFIES_INSULIN);
    CHECK(td_msg_find(TD_CHR_CONTROL, 0x01, true) == TD_MSG_COUNT);
    /* One request to an opcode on a characteristic, so a lookup has one
     * answer. (The control stream has no requests, only pumpX2's stand-ins
     * for them, and its messages share opcodes.) */
    for (int i = 0; i < TD_MSG_COUNT; i++) {
        const td_msg_info_t *m = &td_msg_table[i];
        if ((m->flags & TD_MSG_REQUEST) && m->chr != TD_CHR_CONTROL_STREAM) {
            CHECK(td_msg_find((td_chr_t)m->chr, m->opcode, true) == (td_msg_t)i);
        }
    }
}

/* ---- framing ------------------------------------------------------------------ */

static void test_frames_against_faketandem(void)
{
    for (size_t k = 0; k < sizeof golden_td_frames / sizeof golden_td_frames[0]; k++) {
        const golden_td_frame_t *g = &golden_td_frames[k];
        uint8_t body[TD_BODY_MAX];
        size_t n = td_body_build(g->opcode, g->tx_id, g->cargo, g->cargo_len, g->is_signed ? g->key : NULL, g->key_len,
                                 g->since_reset, body);
        CHECK(n > 0);
        CHECK(td_fragment_count(n, g->chunk) == g->n_frames);

        /* Each fragment, and the message put back together from them. */
        td_reassembly_t r;
        td_reassembly_reset(&r);
        td_message_t msg = {0};
        const uint8_t *want = g->frames;
        int done = 0;
        for (int i = 0; i < g->n_frames; i++) {
            uint8_t frag[TD_FRAGMENT_MAX];
            size_t len = td_fragment(body, n, g->tx_id, g->chunk, i, frag);
            CHECK_BYTES(frag, len, want + 1, want[0]);
            done = td_reassembly_add(&r, want + 1, want[0], &msg);
            CHECK(done == (i == g->n_frames - 1 ? 1 : 0));
            want += 1 + want[0];
        }
        CHECK(want == g->frames + g->frames_len);
        CHECK(td_fragment(body, n, g->tx_id, g->chunk, g->n_frames, body) == 0);
        if (done != 1) {
            continue;
        }
        CHECK(msg.opcode == g->opcode && msg.tx_id == g->tx_id);
        if (g->is_signed) {
            uint32_t since = 0;
            CHECK(td_signature_ok(&msg, g->key, g->key_len, &since));
            CHECK(since == g->since_reset);
            CHECK_BYTES(msg.payload, msg.payload_len - TD_TRAILER, g->cargo, g->cargo_len);
            uint8_t other[4] = {1, 2, 3, 4};
            CHECK(!td_signature_ok(&msg, other, sizeof other, NULL));
        } else {
            CHECK_BYTES(msg.payload, msg.payload_len, g->cargo, g->cargo_len);
        }
    }
}

static void test_reassembly_refuses_damage(void)
{
    uint8_t body[TD_BODY_MAX], frag[TD_FRAGMENT_MAX];
    uint8_t cargo[30] = {1, 2, 3};
    size_t n = td_body_build(0x29, 7, cargo, sizeof cargo, NULL, 0, 0, body);
    td_reassembly_t r;
    td_reassembly_reset(&r);
    td_message_t msg;

    /* A flipped byte: the CRC no longer holds. */
    size_t len = td_fragment(body, n, 7, TD_CHUNK_DEFAULT, 0, frag);
    frag[5] ^= 0x40;
    CHECK(td_reassembly_add(&r, frag, len, &msg) == 0);
    len = td_fragment(body, n, 7, TD_CHUNK_DEFAULT, 1, frag);
    CHECK(td_reassembly_add(&r, frag, len, &msg) == -1);

    /* A message abandoned part-way: the next transaction starts clean. */
    len = td_fragment(body, n, 7, TD_CHUNK_DEFAULT, 0, frag);
    CHECK(td_reassembly_add(&r, frag, len, &msg) == 0);
    size_t n2 = td_body_build(0x20, 8, NULL, 0, NULL, 0, 0, body);
    len = td_fragment(body, n2, 8, TD_CHUNK_DEFAULT, 0, frag);
    CHECK(td_reassembly_add(&r, frag, len, &msg) == 1);
    CHECK(msg.opcode == 0x20 && msg.tx_id == 8 && msg.payload_len == 0);

    /* Too short to be a fragment, and a length byte that disagrees. */
    CHECK(td_reassembly_add(&r, frag, 1, &msg) == -1);
    uint8_t lie[] = {0, 9, 0x20, 9, 5, 0, 0};
    CHECK(td_reassembly_add(&r, lie, sizeof lie, &msg) == -1);

    CHECK(td_chunk_for_mtu(23) == 18);
    CHECK(td_chunk_for_mtu(20) == 18);
    CHECK(td_chunk_for_mtu(185) == 180);
    CHECK(td_chunk_for_mtu(247) == 242);
    /* More than 255 bytes of payload has no length byte. */
    uint8_t big[240] = {0};
    uint8_t key[4] = {1};
    CHECK(td_body_build(1, 1, big, sizeof big, key, sizeof key, 0, body) == 0);
}

/* ---- EC-JPAKE ------------------------------------------------------------------- */

static void counting_random(void *ctx, uint8_t *out, size_t n)
{
    uint32_t *state = ctx;
    for (size_t i = 0; i < n; i++) {
        *state = *state * 1664525u + 1013904223u;
        out[i] = (uint8_t)(*state >> 24);
    }
}

static void test_jpake_agrees_with_itself(void)
{
    /* This seed's first proof would come out a byte short: td_jpake_write_round1 draws again. */
    uint32_t seed_a = 1, seed_b = 2;
    const uint8_t code[] = "123456";
    td_jpake_t *pump = td_jpake_new(true, code, 6, counting_random, &seed_a);
    td_jpake_t *phone = td_jpake_new(false, code, 6, counting_random, &seed_b);
    CHECK(pump && phone);
    uint8_t a1[TD_JPAKE_ROUND1], b1[TD_JPAKE_ROUND1], a2[200], b2[200], ka[32], kb[32];
    size_t a2n = 0, b2n = 0;
    CHECK(td_jpake_write_round1(phone, b1));
    CHECK(td_jpake_write_round1(pump, a1));
    CHECK(td_jpake_read_round1(pump, b1));
    CHECK(td_jpake_read_round1(phone, a1));
    CHECK(td_jpake_write_round2(pump, a2, sizeof a2, &a2n) && a2n == TD_JPAKE_ROUND2_SERVER);
    CHECK(td_jpake_write_round2(phone, b2, sizeof b2, &b2n) && b2n == TD_JPAKE_ROUND2_CLIENT);
    CHECK(td_jpake_read_round2(pump, b2, b2n));
    CHECK(td_jpake_read_round2(phone, a2, a2n));
    CHECK(td_jpake_secret(pump, ka) && td_jpake_secret(phone, kb));
    CHECK(memcmp(ka, kb, 32) == 0);
    td_jpake_free(pump);
    td_jpake_free(phone);

    /* Another code: the proofs still verify, the secrets differ. */
    pump = td_jpake_new(true, code, 6, counting_random, &seed_a);
    phone = td_jpake_new(false, (const uint8_t *)"654321", 6, counting_random, &seed_b);
    CHECK(td_jpake_write_round1(phone, b1) && td_jpake_write_round1(pump, a1));
    CHECK(td_jpake_read_round1(pump, b1) && td_jpake_read_round1(phone, a1));
    CHECK(td_jpake_write_round2(pump, a2, sizeof a2, &a2n) && td_jpake_write_round2(phone, b2, sizeof b2, &b2n));
    CHECK(td_jpake_read_round2(pump, b2, b2n) && td_jpake_read_round2(phone, a2, a2n));
    CHECK(td_jpake_secret(pump, ka) && td_jpake_secret(phone, kb));
    CHECK(memcmp(ka, kb, 32) != 0);
    td_jpake_free(pump);
    td_jpake_free(phone);
}

/* ---- the pump --------------------------------------------------------------------- */

/* A board for the pump: a clock the test sets, numbers from a seed, and what
 * the pump sent, kept in order. */
typedef struct {
    td_chr_t chr;
    uint8_t data[TD_FRAGMENT_MAX];
    size_t len;
} sent_t;

static struct {
    tandem_t pump;
    int64_t now_ms;
    uint32_t seed;
    sent_t sent[1024];
    int n_sent, taken;
    int drops, saves;
    tandem_state_t saved;
} board;

static int64_t board_now(void *ctx)
{
    return board.now_ms;
}

static int32_t board_offset(void *ctx)
{
    return 0;
}

static void board_random(void *ctx, uint8_t *out, size_t n)
{
    counting_random(&board.seed, out, n);
}

static void board_notify(void *ctx, td_chr_t chr, const uint8_t *p, size_t n)
{
    if (board.n_sent < (int)(sizeof board.sent / sizeof board.sent[0])) {
        sent_t *s = &board.sent[board.n_sent++];
        s->chr = chr;
        s->len = n;
        memcpy(s->data, p, n);
    }
}

static void board_disconnect(void *ctx)
{
    board.drops++;
    tandem_on_disconnect(&board.pump);
}

static void board_save(void *ctx, const tandem_state_t *st)
{
    board.saves++;
    board.saved = *st;
}

static const tandem_io_t board_io = {
    .now_ms = board_now,
    .utc_offset = board_offset,
    .random = board_random,
    .notify = board_notify,
    .disconnect = board_disconnect,
    .save = board_save,
};

static void board_start(const tandem_state_t *st)
{
    memset(&board, 0, sizeof board);
    board.now_ms = 1773480413000LL;
    board.seed = 99;
    tandem_state_t fresh;
    if (!st) {
        tandem_state_default(&fresh);
        st = &fresh;
    }
    tandem_init(&board.pump, st, &board_io);
}

static void board_connect(uint16_t mtu)
{
    CHECK(tandem_on_connect(&board.pump, mtu));
    for (int c = 0; c < TD_CHR_COUNT; c++) {
        tandem_on_subscribe(&board.pump, (td_chr_t)c, true);
    }
}

/* What faketandem answered, step for step. */
static void test_sessions_against_faketandem(void)
{
    for (size_t k = 0; k < sizeof golden_td_sessions / sizeof golden_td_sessions[0]; k++) {
        const golden_td_session_t *se = &golden_td_sessions[k];
        board_start(NULL);
        bool started = false;
        for (size_t i = 0; i < se->n; i++) {
            const golden_td_step_t *st = &se->steps[i];
            bool expects = st->kind == 'N' || st->kind == 'X';
            if (!expects) {
                /* Everything the step before made the pump do was expected. */
                if (board.taken != board.n_sent || board.drops) {
                    failures++;
                    fprintf(stderr, "FAIL session %s, before step %zu: the pump did more than faketandem\n", se->name, i);
                }
                board.n_sent = board.taken = board.drops = 0;
            }
            switch (st->kind) {
            case 'T':
                board.now_ms = st->at_ms;
                if (!started) {
                    /* The pump starts at the first clock. */
                    tandem_state_t fresh;
                    tandem_state_default(&fresh);
                    tandem_init(&board.pump, &fresh, &board_io);
                    started = true;
                }
                break;
            case 'R':
                tandem_set_reservoir(&board.pump, (double)st->at_ms / 1000);
                break;
            case 'B':
                tandem_set_battery(&board.pump, st->number);
                break;
            case 'E':
                tandem_raise(&board.pump, (td_note_t)st->chr, (uint8_t)st->number, (uint32_t)st->at_ms);
                break;
            case 'Y':
                tandem_set_basal_cycle(&board.pump, st->number != 0);
                break;
            case 'K':
                tandem_tick(&board.pump);
                break;
            case 'C':
                CHECK(tandem_on_connect(&board.pump, st->number));
                break;
            case 'S':
                tandem_on_subscribe(&board.pump, (td_chr_t)st->chr, st->number != 0);
                break;
            case 'W':
                tandem_on_write(&board.pump, (td_chr_t)st->chr, st->data, st->len);
                break;
            case 'D':
                tandem_on_disconnect(&board.pump);
                break;
            case 'A':
                tandem_set_authenticated(&board.pump, st->data, st->len);
                break;
            case 'N':
                checks++;
                if (board.taken >= board.n_sent) {
                    failures++;
                    fprintf(stderr, "FAIL session %s, step %zu: the pump sent nothing\n", se->name, i);
                    break;
                }
                CHECK(board.sent[board.taken].chr == (td_chr_t)st->chr);
                CHECK_BYTES(board.sent[board.taken].data, board.sent[board.taken].len, st->data, st->len);
                board.taken++;
                break;
            case 'X':
                CHECK(board.drops == 1);
                board.drops = 0;
                break;
            default:
                CHECK(!"a step of a kind the test knows");
            }
        }
        CHECK(board.taken == board.n_sent);
    }
}

/* A phone: writes a request in fragments, and reads the answer's payload. */
static uint8_t phone_tx;

static size_t phone_exchange(td_chr_t chr, td_msg_t request, const uint8_t *cargo, size_t n, uint8_t *payload)
{
    uint8_t body[TD_BODY_MAX], frag[TD_FRAGMENT_MAX];
    size_t len = td_body_build(td_msg_table[request].opcode, ++phone_tx, cargo, n, NULL, 0, 0, body);
    board.n_sent = 0;
    for (int i = 0; i < td_fragment_count(len, TD_CHUNK_DEFAULT); i++) {
        size_t flen = td_fragment(body, len, phone_tx, TD_CHUNK_DEFAULT, i, frag);
        tandem_on_write(&board.pump, chr, frag, flen);
    }
    td_reassembly_t r;
    td_reassembly_reset(&r);
    td_message_t msg = {0};
    for (int i = 0; i < board.n_sent; i++) {
        if (td_reassembly_add(&r, board.sent[i].data, board.sent[i].len, &msg) == 1) {
            const td_msg_info_t *want = &td_msg_table[td_msg_table[request].pair];
            CHECK(msg.opcode == want->opcode && msg.tx_id == phone_tx && board.sent[i].chr == (td_chr_t)want->chr);
            memcpy(payload, msg.payload, msg.payload_len);
            return msg.payload_len;
        }
    }
    return 0;
}

/* The last two requests of a pairing, against a secret. True when the pump
 * confirmed it; *key is then the session's. */
static bool phone_confirm_key(const uint8_t secret[32], uint8_t key[32])
{
    uint8_t reply[TD_PAYLOAD_MAX], rq[TD_SIZE_JPAKE4_KEY_CONFIRMATION_REQUEST] = {0};
    uint8_t param[2] = {0, 0};
    if (phone_exchange(TD_CHR_AUTHORIZATION, TD_JPAKE3_SESSION_KEY_REQUEST, param, sizeof param, reply) != 18) {
        return false;
    }
    td_session_key(reply + 2, secret, key);
    memcpy(rq + 2, "phonenon", 8);
    td_hmac_sha256(key, 32, rq + 2, 8, rq + 18);
    if (phone_exchange(TD_CHR_AUTHORIZATION, TD_JPAKE4_KEY_CONFIRMATION_REQUEST, rq, sizeof rq, reply) != 50) {
        return false;
    }
    uint8_t digest[32];
    td_hmac_sha256(key, 32, reply + 2, 8, digest);
    CHECK(memcmp(digest, reply + 18, 32) == 0);
    return true;
}

/* All five requests, with this pairing code. True when the pump confirmed the key. */
static bool phone_pair(const char *code, uint8_t secret[32], uint8_t key[32])
{
    uint32_t seed = 4242;
    td_jpake_t *me = td_jpake_new(false, (const uint8_t *)code, strlen(code), counting_random, &seed);
    uint8_t mine[TD_JPAKE_ROUND1], theirs[TD_JPAKE_ROUND1], rq[2 + TD_JPAKE_HALF] = {0}, reply[TD_PAYLOAD_MAX];
    bool ok = td_jpake_write_round1(me, mine);
    memcpy(rq + 2, mine, TD_JPAKE_HALF);
    ok = ok && phone_exchange(TD_CHR_AUTHORIZATION, TD_JPAKE1A_REQUEST, rq, sizeof rq, reply) == 2 + TD_JPAKE_HALF;
    memcpy(theirs, reply + 2, TD_JPAKE_HALF);
    memcpy(rq + 2, mine + TD_JPAKE_HALF, TD_JPAKE_HALF);
    ok = ok && phone_exchange(TD_CHR_AUTHORIZATION, TD_JPAKE1B_REQUEST, rq, sizeof rq, reply) == 2 + TD_JPAKE_HALF;
    memcpy(theirs + TD_JPAKE_HALF, reply + 2, TD_JPAKE_HALF);
    ok = ok && td_jpake_read_round1(me, theirs);
    size_t len = 0;
    ok = ok && td_jpake_write_round2(me, rq + 2, TD_JPAKE_ROUND2_CLIENT, &len);
    ok = ok && phone_exchange(TD_CHR_AUTHORIZATION, TD_JPAKE2_REQUEST, rq, sizeof rq, reply) == 2 + TD_JPAKE_ROUND2_SERVER;
    ok = ok && td_jpake_read_round2(me, reply + 2, TD_JPAKE_ROUND2_SERVER) && td_jpake_secret(me, secret);
    td_jpake_free(me);
    return ok && phone_confirm_key(secret, key);
}

static void test_pairing(void)
{
    uint8_t secret[32], key[32], other[32];
    board_start(NULL);
    board_connect(23);
    CHECK(!board.pump.authenticated);
    CHECK(phone_pair("123456", secret, key));
    CHECK(board.pump.authenticated && board.pump.auth_key_len == 32 && memcmp(board.pump.auth_key, key, 32) == 0);
    CHECK(board.pump.st.paired && memcmp(board.pump.st.long_term_key, secret, 32) == 0);
    tandem_tick(&board.pump);
    CHECK(board.saves == 1 && board.saved.paired);

    /* The session ends with the connection; the pairing does not. */
    tandem_on_disconnect(&board.pump);
    CHECK(!board.pump.authenticated && board.pump.st.paired);
    board_connect(23);
    CHECK(phone_confirm_key(secret, other));
    CHECK(board.pump.authenticated && memcmp(other, key, 32) != 0); /* a new nonce, a new key */
    tandem_on_disconnect(&board.pump);

    /* The same pump after a restart, from what it saved. */
    tandem_state_t kept = board.saved;
    board_start(&kept);
    board_connect(23);
    CHECK(phone_confirm_key(secret, other) && board.pump.authenticated);
    tandem_on_disconnect(&board.pump);

    /* A secret that is not the pump's: no confirmation, and the phone is dropped. */
    board_connect(23);
    memset(other, 7, sizeof other);
    CHECK(!phone_confirm_key(other, key));
    CHECK(board.drops == 1 && !board.pump.connected && !board.pump.authenticated);

    /* Forgotten on the pump: the phone has to pair in full. */
    board.drops = 0;
    tandem_forget_pairing(&board.pump);
    board_connect(23);
    CHECK(!phone_confirm_key(secret, key));
    CHECK(board.drops == 1);
    board_connect(23);
    CHECK(phone_pair("123456", secret, key));
    tandem_on_disconnect(&board.pump);
}

static void test_pairing_refuses_a_wrong_code(void)
{
    uint8_t secret[32], key[32];
    board_start(NULL);
    board_connect(23);
    CHECK(!phone_pair("000000", secret, key));
    CHECK(board.drops == 1 && !board.pump.authenticated && !board.pump.st.paired);

    /* The code set on the panel is the one that pairs. */
    CHECK(!tandem_set_pairing_code(&board.pump, "12345"));
    CHECK(!tandem_set_pairing_code(&board.pump, "12345x"));
    CHECK(tandem_set_pairing_code(&board.pump, "000000"));
    board_connect(23);
    CHECK(phone_pair("000000", secret, key));
    CHECK(board.pump.authenticated);

    /* Out of turn: a round 2 with no round 1. */
    tandem_on_disconnect(&board.pump);
    board_connect(23);
    board.drops = 0;
    uint8_t rq[2 + TD_JPAKE_HALF] = {0}, reply[TD_PAYLOAD_MAX];
    CHECK(phone_exchange(TD_CHR_AUTHORIZATION, TD_JPAKE2_REQUEST, rq, sizeof rq, reply) == 0);
    CHECK(board.drops == 1);
}

static void test_link(void)
{
    board_start(NULL);
    /* Not discoverable: no connection. Leaving it while connected drops the phone. */
    tandem_set_pairing_state(&board.pump, TD_NOT_DISCOVERABLE);
    CHECK(!tandem_on_connect(&board.pump, 23));
    tandem_set_pairing_state(&board.pump, TD_DISCOVERABLE);
    CHECK(tandem_on_connect(&board.pump, 23));
    CHECK(!tandem_on_connect(&board.pump, 23)); /* one phone at a time */
    tandem_set_pairing_state(&board.pump, TD_NOT_DISCOVERABLE);
    CHECK(board.drops == 1 && !board.pump.connected);

    /* Nothing is sent on a characteristic the phone has not subscribed to. */
    tandem_set_pairing_state(&board.pump, TD_PAIR_STEP1);
    CHECK(tandem_on_connect(&board.pump, 23));
    uint8_t reply[TD_PAYLOAD_MAX];
    CHECK(phone_exchange(TD_CHR_CURRENT_STATUS, TD_API_VERSION_REQUEST, NULL, 0, reply) == 0);
    tandem_on_subscribe(&board.pump, TD_CHR_CURRENT_STATUS, true);
    CHECK(phone_exchange(TD_CHR_CURRENT_STATUS, TD_API_VERSION_REQUEST, NULL, 0, reply) == 4);
    td_api_version_response_t v;
    CHECK(td_api_version_response_parse(reply, 4, &v) && v.major_version == 3 && v.minor_version == 5);

    /* The pump's clock: seconds since 2008 in its own, local, time. */
    td_time_since_reset_response_t t;
    board.now_ms += 5000;
    CHECK(phone_exchange(TD_CHR_CURRENT_STATUS, TD_TIME_SINCE_RESET_REQUEST, NULL, 0, reply) == 8);
    CHECK(td_time_since_reset_response_parse(reply, 8, &t));
    CHECK(t.pump_time_since_reset == 5 && t.current_time == (uint32_t)(board.now_ms / 1000 - 1199145600));

    uint8_t md[3];
    td_manufacturer_data(TD_PAIR_STEP1, md);
    CHECK(md[0] == 0x00 && md[1] == 0x01 && md[2] == 0x11);
    td_manufacturer_data(TD_DISCOVERABLE, md);
    CHECK(md[2] == 0x10);
    char name[24];
    tandem_name(&board.pump.st, name);
    CHECK(strcmp(name, "Tandem Mobi 344") == 0);

    /* A new pump is its own: another serial and code each time. */
    tandem_state_t a, b;
    tandem_state_fresh(&a, &board_io);
    tandem_state_fresh(&b, &board_io);
    CHECK(tandem_state_valid(&a) && tandem_state_valid(&b));
    CHECK(strcmp(a.serial, b.serial) != 0 && strcmp(a.pairing_code, b.pairing_code) != 0);
    CHECK(strlen(a.serial) == 8 && strlen(a.pairing_code) == 6);
    a.magic = 0;
    CHECK(!tandem_state_valid(&a));
}

int main(void)
{
    test_message_table();
    test_messages_against_faketandem();
    test_frames_against_faketandem();
    test_reassembly_refuses_damage();
    test_jpake_agrees_with_itself();
    test_sessions_against_faketandem();
    test_link();
    test_pairing();
    test_pairing_refuses_a_wrong_code();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
