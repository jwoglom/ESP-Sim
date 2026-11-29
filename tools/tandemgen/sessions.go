package main

import "time"

// sessions are the scripted exchanges both pumps must answer alike. The
// generator records faketandem's answers into test/host/golden_tandem.h, for
// the C pump's own tests to replay, and -check runs them on both, live.
var sessions = []session{
	{"hello", func(s *script) {
		s.at(sessionStart)
		s.connect(23)
		s.request(chrCurrentStatus, "ApiVersionRequest", nil)
		s.request(chrCurrentStatus, "TimeSinceResetRequest", nil)
		s.advance(90 * time.Second)
		s.request(chrCurrentStatus, "TimeSinceResetRequest", nil)
		// Before pairing, nothing else is answered.
		s.request(chrCurrentStatus, "CurrentBasalStatusRequest", nil)
		s.disconnect()
	}},
	{"larger_mtu", func(s *script) {
		s.at(sessionStart)
		s.connect(185)
		s.request(chrCurrentStatus, "ApiVersionRequest", nil)
		s.request(chrCurrentStatus, "TimeSinceResetRequest", nil)
		s.disconnect()
	}},
	{"damaged_and_unknown", func(s *script) {
		s.at(sessionStart)
		s.connect(23)
		// A CRC that does not hold, a fragment too short to be one, an opcode no request has.
		s.raw(chrCurrentStatus, "bad CRC", []byte{0x00, 0x05, 0x20, 0x05, 0x00, 0x00, 0x00})
		s.raw(chrCurrentStatus, "one byte", []byte{0x00})
		s.raw(chrCurrentStatus, "no such opcode", []byte{0x00, 0x06, 0xf1, 0x06, 0x00, 0x8f, 0x5d})
		s.request(chrCurrentStatus, "ApiVersionRequest", nil)
		s.disconnect()
	}},
}
