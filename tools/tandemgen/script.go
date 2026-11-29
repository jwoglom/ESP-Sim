package main

import (
	"bytes"
	"encoding/hex"
	"fmt"
	"strconv"
	"time"

	"github.com/jwoglom/faketandem/pkg/pumpx2/messages"
)

// A step is one thing a script did to a pump, and what the pump did back.
type step struct {
	kind   byte // T clock, K tick, C connect, S subscribe, W write, D disconnect, A session key
	chr    int
	number int // the MTU of a connect, 1 or 0 of a subscribe
	at     time.Time
	data   []byte
	note   string
	events []event
}

// script drives one pump and keeps what happened.
type script struct {
	p     pump
	now   time.Time
	tx    int
	mtu   int
	steps []step
}

// The moment every session starts at.
var sessionStart = time.Date(2026, 3, 14, 9, 26, 53, 0, time.UTC)

// sessionKey is the session key the scripted sessions run under, in place of
// a pairing, whose random numbers no two runs share.
var sessionKey = seq(32, 0xa0)

func (s *script) record(st step) { s.steps = append(s.steps, st) }

func (s *script) at(t time.Time) {
	s.now = t
	s.record(step{kind: 'T', at: t, events: s.p.clock(t)})
}

// advance moves the clock on a second at a time, ticking the pump at each.
func (s *script) advance(d time.Duration) {
	for ; d >= time.Second; d -= time.Second {
		s.at(s.now.Add(time.Second))
		s.record(step{kind: 'K', events: s.p.tick()})
	}
}

func (s *script) connect(mtu int) {
	s.mtu = mtu
	ok, ev := s.p.connect(mtu)
	if !ok {
		fail(fmt.Errorf("the pump refused the connection"))
	}
	s.record(step{kind: 'C', number: mtu, events: ev})
	for chr := 0; chr < chrCount; chr++ {
		s.record(step{kind: 'S', chr: chr, number: 1, events: s.p.subscribe(chr, true)})
	}
}

func (s *script) disconnect() { s.record(step{kind: 'D', events: s.p.disconnect()}) }

func (s *script) key(k []byte) { s.record(step{kind: 'A', data: k, events: s.p.key(k)}) }

// raw writes bytes as they are.
func (s *script) raw(chr int, note string, data []byte) {
	s.record(step{kind: 'W', chr: chr, data: data, note: note, events: s.p.write(chr, data)})
}

// request writes a request as a phone would: built by faketandem's own
// message types, under the next transaction id, in fragments of the link's size.
func (s *script) request(chr int, name string, params map[string]interface{}) {
	s.tx = (s.tx + 1) % 256
	for _, fragment := range encodeRequest(s.tx, name, params, s.mtu) {
		s.raw(chr, name, fragment)
	}
}

func encodeRequest(tx int, name string, params map[string]interface{}, mtu int) [][]byte {
	env := messages.Env{}
	if mtu > 23 {
		env.MaxChunkSize = strconv.Itoa(mtu - 5)
	}
	encoded, err := messages.Encode(tx, name, params, env)
	if err != nil {
		fail(fmt.Errorf("encoding %s: %w", name, err))
	}
	var out [][]byte
	for _, p := range encoded.Packets {
		b, err := hex.DecodeString(p)
		if err != nil {
			fail(err)
		}
		out = append(out, b)
	}
	return out
}

// A session is a named script.
type session struct {
	name string
	run  func(s *script)
}

func runSession(se session, p pump) []step {
	s := &script{p: p}
	se.run(s)
	return s.steps
}

// differences lists where two runs of one session parted.
func differences(name string, want, got []step) []string {
	var out []string
	if len(want) != len(got) {
		return []string{fmt.Sprintf("%s: %d steps against %d", name, len(want), len(got))}
	}
	for i := range want {
		w, g := want[i], got[i]
		same := len(w.events) == len(g.events)
		for j := 0; same && j < len(w.events); j++ {
			same = w.events[j].dropped == g.events[j].dropped && w.events[j].chr == g.events[j].chr &&
				bytes.Equal(w.events[j].data, g.events[j].data)
		}
		if !same {
			out = append(out, fmt.Sprintf("%s, step %d (%s):\n    faketandem: %v\n    the C pump: %v", name, i, describeStep(w), w.events, g.events))
		}
	}
	return out
}

func describeStep(st step) string {
	switch st.kind {
	case 'T':
		return "clock " + st.at.Format(time.RFC3339)
	case 'K':
		return "tick"
	case 'C':
		return fmt.Sprintf("connect, MTU %d", st.number)
	case 'S':
		return "subscribe " + chrNames[st.chr]
	case 'W':
		return fmt.Sprintf("write %s on %s: %x", st.note, chrNames[st.chr], st.data)
	case 'D':
		return "disconnect"
	case 'A':
		return "session key"
	}
	return string(st.kind)
}
