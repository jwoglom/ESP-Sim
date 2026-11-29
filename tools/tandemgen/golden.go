package main

import (
	"bytes"
	"fmt"

	"github.com/jwoglom/faketandem/pkg/protocol"
)

type frameCase struct {
	name   string
	opcode uint8
	txID   uint8
	cargo  []byte
	signed bool
	key    []byte
	since  uint32
	chunk  int
}

func seq(n int, start byte) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = start + byte(i)
	}
	return b
}

// frameCases are messages for faketandem's own framing to cut: one fragment
// and several, at the 20-byte notification and at a larger MTU's, unsigned
// and signed.
var frameCases = []frameCase{
	{name: "empty", opcode: 32, txID: 0, cargo: nil, chunk: 18},
	{name: "api_version", opcode: 33, txID: 3, cargo: []byte{3, 0, 5, 0}, chunk: 18},
	{name: "fills_one", opcode: 41, txID: 9, cargo: seq(13, 1), chunk: 18},
	{name: "two_fragments", opcode: 41, txID: 10, cargo: seq(14, 1), chunk: 18},
	{name: "jpake_sized", opcode: 33, txID: 200, cargo: seq(167, 7), chunk: 18},
	{name: "jpake_big_mtu", opcode: 33, txID: 201, cargo: seq(167, 7), chunk: 242},
	{name: "signed", opcode: 0x9f, txID: 17, cargo: []byte{0, 1, 2}, signed: true, key: seq(32, 0x40), since: 0x01020304, chunk: 18},
	{name: "signed_big_mtu", opcode: 0xa5, txID: 255, cargo: seq(30, 0x80), signed: true, key: seq(64, 0x10), since: 86400, chunk: 182},
}

func goldenHeader() []byte {
	var b bytes.Buffer
	b.WriteString(generatedNote)
	b.WriteString("/* What faketandem's own framing (pkg/protocol) makes of fixed messages. */\n")
	b.WriteString("#pragma once\n#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\n\n")
	b.WriteString("typedef struct {\n    const char *name;\n    uint8_t opcode, tx_id;\n    const uint8_t *cargo;\n    size_t cargo_len;\n" +
		"    bool is_signed;\n    const uint8_t *key;\n    size_t key_len;\n    uint32_t since_reset;\n    size_t chunk;\n" +
		"    const uint8_t *frames; /* each fragment after its length byte */\n    size_t frames_len;\n    int n_frames;\n} golden_td_frame_t;\n\n")
	var rows bytes.Buffer
	for _, c := range frameCases {
		fragments, err := protocol.EncodeMessage(protocol.MessageSpec{
			Opcode: c.opcode, TxID: c.txID, Cargo: c.cargo, Signed: c.signed, AuthKey: c.key,
			TimeSinceReset: c.since, MaxChunkPayload: c.chunk,
		})
		if err != nil {
			fail(fmt.Errorf("frame %s: %w", c.name, err))
		}
		var flat []byte
		for _, f := range fragments {
			flat = append(flat, byte(len(f)))
			flat = append(flat, f...)
		}
		array(&b, "golden_td_cargo_"+c.name, c.cargo)
		array(&b, "golden_td_key_"+c.name, c.key)
		array(&b, "golden_td_frames_"+c.name, flat)
		fmt.Fprintf(&rows, "    {\"%s\", %d, %d, golden_td_cargo_%s, %d, %v, golden_td_key_%s, %d, %dU, %d, golden_td_frames_%s, %d, %d},\n",
			c.name, c.opcode, c.txID, c.name, len(c.cargo), c.signed, c.name, len(c.key), c.since, c.chunk, c.name, len(flat), len(fragments))
	}
	b.WriteString("static const golden_td_frame_t golden_td_frames[] = {\n")
	b.Write(rows.Bytes())
	b.WriteString("};\n")
	return b.Bytes()
}

// array writes a byte array, with one zero element when empty, since C has no
// empty arrays.
func array(b *bytes.Buffer, name string, p []byte) {
	if len(p) == 0 {
		fmt.Fprintf(b, "static const uint8_t %s[1] = {0};\n", name)
		return
	}
	fmt.Fprintf(b, "static const uint8_t %s[%d] = {", name, len(p))
	for i, v := range p {
		if i%16 == 0 {
			b.WriteString("\n    ")
		}
		fmt.Fprintf(b, "0x%02x,", v)
	}
	b.WriteString("\n};\n")
}
