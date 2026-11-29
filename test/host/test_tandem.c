/*
 * Host tests for the simulated Tandem pump. The message codec and the framing
 * are checked against what faketandem's own Go code gives
 * (tools/tandemgen/gen.sh writes golden_tandem.h and golden_tandem_msgs.inc).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "golden_tandem.h"
#include "tandem_crypto.h"
#include "tandem_frame.h"
#include "tandem_msgs.h"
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

int main(void)
{
    test_message_table();
    test_messages_against_faketandem();
    test_frames_against_faketandem();
    test_reassembly_refuses_damage();
    test_jpake_agrees_with_itself();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
