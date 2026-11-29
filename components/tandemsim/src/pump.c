/* The simulated Tandem pump: its link to the phone and its requests' way to
 * their handlers. See tandem.h.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "tandem_internal.h"

static const char *const chr_uuids[TD_CHR_COUNT] = {
    [TD_CHR_CURRENT_STATUS] = "7b83fff6-9f77-4e5c-8064-aae2c24838b9",
    [TD_CHR_QUALIFYING_EVENTS] = "7b83fff7-9f77-4e5c-8064-aae2c24838b9",
    [TD_CHR_HISTORY_LOG] = "7b83fff8-9f77-4e5c-8064-aae2c24838b9",
    [TD_CHR_AUTHORIZATION] = "7b83fff9-9f77-4e5c-8064-aae2c24838b9",
    [TD_CHR_CONTROL] = "7b83fffc-9f77-4e5c-8064-aae2c24838b9",
    [TD_CHR_CONTROL_STREAM] = "7b83fffd-9f77-4e5c-8064-aae2c24838b9",
};

const char *td_chr_uuid(td_chr_t chr)
{
    return chr < TD_CHR_COUNT ? chr_uuids[chr] : NULL;
}

bool td_chr_writable(td_chr_t chr)
{
    return chr < TD_CHR_COUNT && chr != TD_CHR_HISTORY_LOG;
}

void td_manufacturer_data(td_pairing_state_t state, uint8_t out[3])
{
    out[0] = 0x00;
    out[1] = 0x01;
    out[2] = state == TD_PAIR_STEP1 ? 0x11 : state == TD_PAIR_STEP2 ? 0x12 : 0x10;
}

void td_log(tandem_t *p, const char *fmt, ...)
{
    if (!p->io->log) {
        return;
    }
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    p->io->log(p->io->ctx, line);
}

/* ---- state ------------------------------------------------------------------- */

void tandem_state_default(tandem_state_t *st)
{
    memset(st, 0, sizeof *st);
    st->magic = TD_STATE_MAGIC;
    st->version = TD_STATE_VERSION;
    strcpy(st->serial, "11223344");
    strcpy(st->pairing_code, "123456");
    st->pairing_state = TD_PAIR_STEP1;
    /* The Mobi's. */
    st->api_major = 3;
    st->api_minor = 5;
}

void tandem_state_fresh(tandem_state_t *st, const tandem_io_t *io)
{
    tandem_state_default(st);
    uint8_t r[8];
    io->random(io->ctx, r, sizeof r);
    uint32_t serial = 10000000u + (((uint32_t)r[0] << 16 | (uint32_t)r[1] << 8 | r[2]) % 90000000u);
    snprintf(st->serial, sizeof st->serial, "%08u", (unsigned)serial);
    uint32_t code = ((uint32_t)r[3] << 16 | (uint32_t)r[4] << 8 | r[5]) % 1000000u;
    snprintf(st->pairing_code, sizeof st->pairing_code, "%06u", (unsigned)code);
}

bool tandem_state_valid(const tandem_state_t *st)
{
    return st->magic == TD_STATE_MAGIC && st->version == TD_STATE_VERSION && strlen(st->pairing_code) == 6 &&
           st->pairing_state <= TD_PAIR_STEP2;
}

void tandem_init(tandem_t *p, const tandem_state_t *st, const tandem_io_t *io)
{
    memset(p, 0, sizeof *p);
    p->st = *st;
    p->io = io;
    p->started_ms = io->now_ms(io->ctx);
    p->att_mtu = 23;
}

void tandem_name(const tandem_state_t *st, char out[24])
{
    size_t n = strlen(st->serial);
    snprintf(out, 24, "Tandem Mobi %s", n > 3 ? st->serial + n - 3 : st->serial);
}

uint32_t tandem_time_since_reset(const tandem_t *p)
{
    int64_t ms = p->io->now_ms(p->io->ctx) - p->started_ms;
    return ms < 0 ? 0 : (uint32_t)(ms / 1000);
}

#define TD_EPOCH_UNIX 1199145600LL /* 2008-01-01T00:00:00Z */

uint32_t tandem_pump_time(const tandem_t *p)
{
    int64_t s = p->io->now_ms(p->io->ctx) / 1000 - TD_EPOCH_UNIX + p->io->utc_offset(p->io->ctx);
    return s < 0 ? 0 : (uint32_t)s;
}

static void save_soon(tandem_t *p)
{
    p->dirty = true;
}

void tandem_tick(tandem_t *p)
{
    if (p->dirty && p->io->save) {
        p->dirty = false;
        p->io->save(p->io->ctx, &p->st);
    }
}

/* ---- the control panel --------------------------------------------------------- */

void tandem_set_pairing_state(tandem_t *p, td_pairing_state_t state)
{
    if (state > TD_PAIR_STEP2 || state == (td_pairing_state_t)p->st.pairing_state) {
        return;
    }
    p->st.pairing_state = (uint8_t)state;
    save_soon(p);
    if (state == TD_NOT_DISCOVERABLE && p->connected) {
        td_drop_link(p, "the pump is no longer discoverable");
    }
}

bool tandem_set_pairing_code(tandem_t *p, const char *six_digits)
{
    if (strlen(six_digits) != 6 || strspn(six_digits, "0123456789") != 6) {
        return false;
    }
    if (strcmp(p->st.pairing_code, six_digits) != 0) {
        memcpy(p->st.pairing_code, six_digits, 7);
        save_soon(p);
        if (p->connected) {
            td_drop_link(p, "the pairing code changed");
        }
    }
    return true;
}

void tandem_forget_pairing(tandem_t *p)
{
    p->st.paired = false;
    memset(p->st.long_term_key, 0, sizeof p->st.long_term_key);
    save_soon(p);
    if (p->connected) {
        td_drop_link(p, "the pairing was forgotten");
    }
}

void tandem_set_authenticated(tandem_t *p, const uint8_t *key, size_t key_len)
{
    p->authenticated = true;
    p->auth_key_len = key_len > sizeof p->auth_key ? sizeof p->auth_key : key_len;
    memcpy(p->auth_key, key, p->auth_key_len);
}

/* ---- the link -------------------------------------------------------------------- */

static void session_reset(tandem_t *p)
{
    p->authenticated = false;
    p->auth_key_len = 0;
    memset(p->auth_key, 0, sizeof p->auth_key);
    td_pairing_reset(p);
    for (int c = 0; c < TD_CHR_COUNT; c++) {
        td_reassembly_reset(&p->rx[c]);
    }
}

bool tandem_on_connect(tandem_t *p, uint16_t att_mtu)
{
    if (p->connected || p->st.pairing_state == TD_NOT_DISCOVERABLE) {
        return false;
    }
    p->connected = true;
    p->att_mtu = att_mtu < 23 ? 23 : att_mtu;
    memset(p->subscribed, 0, sizeof p->subscribed);
    session_reset(p);
    return true;
}

void tandem_on_mtu(tandem_t *p, uint16_t att_mtu)
{
    if (p->connected) {
        p->att_mtu = att_mtu < 23 ? 23 : att_mtu;
    }
}

void tandem_on_disconnect(tandem_t *p)
{
    if (!p->connected) {
        return;
    }
    /* A pump makes a new session key for each connection: the next one pairs
     * again, from its long-term key if it has one. */
    p->connected = false;
    p->att_mtu = 23;
    memset(p->subscribed, 0, sizeof p->subscribed);
    session_reset(p);
}

void tandem_on_subscribe(tandem_t *p, td_chr_t chr, bool on)
{
    if (p->connected && chr < TD_CHR_COUNT) {
        p->subscribed[chr] = on;
    }
}

void td_drop_link(tandem_t *p, const char *why)
{
    td_log(p, "dropping the phone: %s", why);
    if (p->io->disconnect) {
        p->io->disconnect(p->io->ctx);
    }
}

void td_send(tandem_t *p, td_msg_t msg, uint8_t tx_id, const uint8_t *cargo, size_t n)
{
    const td_msg_info_t *info = &td_msg_table[msg];
    td_chr_t chr = (td_chr_t)info->chr;
    if (!p->connected || !p->subscribed[chr]) {
        td_log(p, "%s not sent: the phone is not subscribed", info->name);
        return;
    }
    bool is_signed = info->flags & TD_MSG_SIGNED;
    if (is_signed && !p->auth_key_len) {
        td_log(p, "%s not sent: it is signed and there is no session key", info->name);
        return;
    }
    uint8_t body[TD_BODY_MAX];
    size_t len = td_body_build(info->opcode, tx_id, cargo, n, is_signed ? p->auth_key : NULL, p->auth_key_len,
                               tandem_time_since_reset(p), body);
    if (!len) {
        td_log(p, "%s not sent: %u bytes of cargo is too much", info->name, (unsigned)n);
        return;
    }
    size_t chunk = td_chunk_for_mtu(p->att_mtu);
    int total = td_fragment_count(len, chunk);
    if (total > TD_FRAGMENTS_MAX) {
        td_log(p, "%s not sent: %d fragments", info->name, total);
        return;
    }
    for (int i = 0; i < total; i++) {
        uint8_t frag[TD_FRAGMENT_MAX];
        size_t flen = td_fragment(body, len, tx_id, chunk, i, frag);
        p->io->notify(p->io->ctx, chr, frag, flen);
    }
}

static const td_handler_t *const handler_tables[] = {
    td_handlers_core,
    td_handlers_pairing,
};

static const td_handler_t *find_handler(td_msg_t id)
{
    for (size_t t = 0; t < sizeof handler_tables / sizeof handler_tables[0]; t++) {
        for (const td_handler_t *h = handler_tables[t]; h->fn; h++) {
            if (h->request == id) {
                return h;
            }
        }
    }
    return NULL;
}

static void dispatch(tandem_t *p, td_chr_t chr, const td_message_t *msg)
{
    td_msg_t id = td_msg_find(chr, msg->opcode, true);
    if (id == TD_MSG_COUNT) {
        td_log(p, "no request has opcode %u on characteristic %d", msg->opcode, (int)chr);
        return;
    }
    const td_msg_info_t *info = &td_msg_table[id];
    td_request_t rq = {.chr = chr, .id = id, .tx_id = msg->tx_id, .cargo = msg->payload, .len = msg->payload_len};
    /* A signed request ends in its time since reset and HMAC, when it is
     * exactly that much longer than the message: pumpX2 drops them so, and
     * like faketandem the pump does not check the signature. */
    if ((info->flags & TD_MSG_SIGNED) && rq.len == (size_t)info->size + TD_TRAILER) {
        rq.len -= TD_TRAILER;
    }
    const td_handler_t *h = find_handler(id);
    if (!h) {
        td_log(p, "%s: not answered", info->name);
        return;
    }
    if (h->needs_session && !p->authenticated) {
        td_log(p, "%s: not answered before pairing", info->name);
        return;
    }
    h->fn(p, &rq);
}

void tandem_on_write(tandem_t *p, td_chr_t chr, const uint8_t *data, size_t n)
{
    if (!p->connected || !td_chr_writable(chr)) {
        return;
    }
    if (chr == TD_CHR_QUALIFYING_EVENTS) {
        return; /* the phone's four zero bytes for each event it was told of */
    }
    td_message_t msg;
    if (td_reassembly_add(&p->rx[chr], data, n, &msg) == 1) {
        dispatch(p, chr, &msg);
    }
}

/* ---- the first requests of a connection -------------------------------------------- */

static void api_version(tandem_t *p, const td_request_t *rq)
{
    TD_REPLY(p, rq, api_version_response, API_VERSION_RESPONSE, .major_version = p->st.api_major,
             .minor_version = p->st.api_minor);
}

static void time_since_reset(tandem_t *p, const td_request_t *rq)
{
    TD_REPLY(p, rq, time_since_reset_response, TIME_SINCE_RESET_RESPONSE, .current_time = tandem_pump_time(p),
             .pump_time_since_reset = tandem_time_since_reset(p));
}

const td_handler_t td_handlers_core[] = {
    {TD_API_VERSION_REQUEST, false, api_version},
    {TD_TIME_SINCE_RESET_REQUEST, false, time_since_reset},
    {TD_MSG_COUNT, false, NULL},
};
