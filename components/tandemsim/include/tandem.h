/*
 * A simulated Tandem insulin pump (t:slim X2 / Mobi), as its apps talk to
 * one: pumpX2 (controlX2) and TandemKit (Loop, Trio). It follows faketandem
 * (github.com/jwoglom/faketandem), the Go emulator: the same messages, in a
 * codec generated from faketandem's own (tandem_msgs.h), the same framing and
 * pairing, and the pump behind them rewritten in C.
 *
 * TEST EQUIPMENT ONLY: it delivers nothing; its reservoir, history and
 * readings are made up. Its pairing code and keys are its own.
 *
 * Portable C: the platform supplies a tandem_io_t and the crypto in
 * tandem_crypto.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tandem_crypto.h"
#include "tandem_frame.h"
#include "tandem_msgs.h"

/* ---- GATT ------------------------------------------------------------------- */

/* The pump's service, 0xFDFB (Tandem's 16-bit UUID), and its characteristics,
 * indexed by td_chr_t. All are written and notified but HISTORY_LOG, which is
 * only notified. */
#define TD_SERVICE_UUID16 0xfdfb
const char *td_chr_uuid(td_chr_t chr);
bool td_chr_writable(td_chr_t chr);

/* What the pump's advertisement says of pairing, in the last byte of its
 * manufacturer data (company 0x059d): 00 01 1x. */
typedef enum {
    TD_NOT_DISCOVERABLE = 0, /* takes no connection */
    TD_DISCOVERABLE,         /* a paired phone may reconnect */
    TD_PAIR_STEP1,           /* showing its pairing code */
    TD_PAIR_STEP2,
} td_pairing_state_t;
void td_manufacturer_data(td_pairing_state_t state, uint8_t out[3]);

/* ---- state -------------------------------------------------------------------- */

#define TD_STATE_MAGIC 0x54444d31u /* "TDM1" */
#define TD_STATE_VERSION 1
#define TD_SERIAL_MAX 12
#define TD_KEY_MAX 64

/* What survives a restart. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    char serial[TD_SERIAL_MAX];    /* digits */
    char pairing_code[8];          /* the 6 digits the pump shows */
    uint8_t pairing_state;         /* td_pairing_state_t */
    bool paired;                   /* long_term_key is a finished pairing's */
    uint8_t long_term_key[TD_JPAKE_SECRET];
    uint8_t api_major, api_minor;
} tandem_state_t;

typedef struct {
    void *ctx;
    int64_t (*now_ms)(void *ctx);       /* Unix milliseconds */
    int32_t (*utc_offset)(void *ctx);   /* the board's local zone, seconds east of UTC */
    void (*random)(void *ctx, uint8_t *out, size_t n);
    /* One notification, already cut to the link's MTU. Only called for a
     * characteristic the phone has subscribed to. */
    void (*notify)(void *ctx, td_chr_t chr, const uint8_t *p, size_t n);
    void (*disconnect)(void *ctx);
    void (*save)(void *ctx, const tandem_state_t *st);
    void (*log)(void *ctx, const char *msg);
} tandem_io_t;

/* Pairing: where the JPAKE exchange stands. */
typedef enum {
    TD_JPAKE_IDLE = 0,
    TD_JPAKE_AWAIT_1B,
    TD_JPAKE_AWAIT_2,
    TD_JPAKE_AWAIT_3,
    TD_JPAKE_AWAIT_4,
} td_jpake_step_t;

typedef struct tandem {
    tandem_state_t st;
    const tandem_io_t *io;
    int64_t started_ms;          /* when the pump last reset: its time since reset counts from here */
    /* The connection. */
    bool connected;
    uint16_t att_mtu;
    bool subscribed[TD_CHR_COUNT];
    td_reassembly_t rx[TD_CHR_COUNT];
    /* The session: made by pairing, gone with the connection. */
    bool authenticated;
    uint8_t auth_key[TD_KEY_MAX];
    size_t auth_key_len;
    td_jpake_step_t jpake_step;
    td_jpake_t *jpake;
    bool jpake_quick;            /* rounds 3 and 4 alone, from the long-term key */
    bool jpake_round2_failed;
    uint8_t jpake_client1[TD_JPAKE_ROUND1];
    uint8_t jpake_server1[TD_JPAKE_ROUND1];
    uint8_t jpake_secret[TD_JPAKE_SECRET];
    uint8_t jpake_nonce3[8];
    bool dirty;
} tandem_t;

/* The pump faketandem starts as: serial 11223344, pairing code 123456. */
void tandem_state_default(tandem_state_t *st);
/* A new pump: a serial and a pairing code of its own, not yet paired, showing its code. */
void tandem_state_fresh(tandem_state_t *st, const tandem_io_t *io);
bool tandem_state_valid(const tandem_state_t *st);
void tandem_init(tandem_t *p, const tandem_state_t *st, const tandem_io_t *io);
/* About once a second. */
void tandem_tick(tandem_t *p);

/* The radio's side. tandem_on_connect is false, and the link is to be
 * dropped, when the pump takes no connection. */
bool tandem_on_connect(tandem_t *p, uint16_t att_mtu);
void tandem_on_mtu(tandem_t *p, uint16_t att_mtu);
void tandem_on_disconnect(tandem_t *p);
void tandem_on_subscribe(tandem_t *p, td_chr_t chr, bool on);
/* One ATT write: a fragment of a message, or a qualifying event's acknowledgement. */
void tandem_on_write(tandem_t *p, td_chr_t chr, const uint8_t *data, size_t n);

/* The control panel. */
void tandem_set_pairing_state(tandem_t *p, td_pairing_state_t state);
bool tandem_set_pairing_code(tandem_t *p, const char *six_digits);
void tandem_forget_pairing(tandem_t *p); /* the long-term key: the phone has to pair again */
/* The advertised name: "Tandem Mobi <last three of the serial>". */
void tandem_name(const tandem_state_t *st, char out[24]);
uint32_t tandem_time_since_reset(const tandem_t *p);
/* Seconds since 2008-01-01 on the pump's own clock, which keeps local time. */
uint32_t tandem_pump_time(const tandem_t *p);

/* For tests: a session with this key, as a finished pairing leaves it. */
void tandem_set_authenticated(tandem_t *p, const uint8_t *key, size_t key_len);
/* The session key a pairing ends with: HMAC-SHA256(HMAC-SHA256(nonce, secret), 01),
 * as pumpX2 and TandemKit derive it. */
void td_session_key(const uint8_t nonce[8], const uint8_t secret[TD_JPAKE_SECRET], uint8_t out[32]);
