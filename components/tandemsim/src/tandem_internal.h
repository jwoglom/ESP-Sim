/* Shared by the simulated Tandem pump's sources.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "tandem.h"

/* A request, once its fragments are together and its trailer dropped. */
typedef struct {
    td_chr_t chr;
    td_msg_t id;
    uint8_t tx_id;
    const uint8_t *cargo;
    size_t len;
} td_request_t;

typedef void (*td_handler_fn)(tandem_t *p, const td_request_t *rq);

typedef struct {
    td_msg_t request;
    bool needs_session; /* answered only once the phone has paired on this connection */
    td_handler_fn fn;
} td_handler_t;

/* Each source's handlers, ended by one with no fn. */
extern const td_handler_t td_handlers_core[];
extern const td_handler_t td_handlers_pairing[];

/* A message to the phone, on its own characteristic, signed if it is one of
 * the signed ones. */
void td_send(tandem_t *p, td_msg_t msg, uint8_t tx_id, const uint8_t *cargo, size_t n);
/* The answer to a request, under its transaction id. */
static inline void td_reply(tandem_t *p, const td_request_t *rq, td_msg_t response, const uint8_t *cargo, size_t n)
{
    td_send(p, response, rq->tx_id, cargo, n);
}

/* Builds a response from its fields and sends it:
 *   TD_REPLY(p, rq, api_version_response, API_VERSION_RESPONSE, .major_version = 3); */
#define TD_REPLY(p, rq, snake, UPPER, ...)                             \
    do {                                                               \
        td_##snake##_t td_m_ = {__VA_ARGS__};                          \
        uint8_t td_c_[TD_SIZE_##UPPER];                                \
        td_reply(p, rq, TD_##UPPER, td_c_, td_##snake##_encode(&td_m_, td_c_)); \
    } while (0)

void td_log(tandem_t *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void td_drop_link(tandem_t *p, const char *why);
void td_pairing_reset(tandem_t *p);
