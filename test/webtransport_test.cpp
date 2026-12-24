#include "test.hpp"

#include <algorithm>
#include <string>

#include "../src/webtransport.hpp"

using namespace chomu;

namespace {

/// Gives a reader the bytes in pieces of `size` bytes.
template <typename Reader>
Handshake feed(Reader& reader, const Bytes& bytes, size_t size) {
  Handshake state = Handshake::More;
  for (size_t at = 0; at < bytes.size(); at += size) {
    state = reader.add(slice(bytes, at, std::min(at + size, bytes.size())));
  }
  return state;
}

/// Reads the bytes whole, split in two at each position, and one at a time.
template <typename Reader>
Handshake read(const Bytes& bytes) {
  Reader whole;
  Handshake state = feed(whole, bytes, bytes.size());
  for (size_t cut = 1; cut < bytes.size(); cut++) {
    Reader split;
    split.add(slice(bytes, 0, cut));
    assert(split.add(slice(bytes, cut, bytes.size())) == state);
  }
  Reader slow;
  assert(feed(slow, bytes, 1) == state);
  return state;
}

Handshake read_stream(const Bytes& bytes) { return read<ServerStreamReader>(bytes); }

/// The whole answer's status if the session is ready, or its negative if not.
int read_response(const Bytes& bytes) {
  Handshake state = read<ResponseReader>(bytes);
  ResponseReader reader;
  reader.add(bytes);
  return state == Handshake::Ready ? reader.status() : -reader.status();
}

Bytes short_frame(uint8_t type, const Bytes& payload) {
  return join({{type, static_cast<uint8_t>(payload.size())}, payload});
}

/// A HEADERS frame with no dynamic entries.
Bytes headers(const Bytes& fields) { return short_frame(0x01, join({{0x00, 0x00}, fields})); }

// ENABLE_CONNECT_PROTOCOL, H3_DATAGRAM, ENABLE_WEBTRANSPORT and WEBTRANSPORT_MAX_SESSIONS.
const Bytes kConnect = {0x08, 1};
const Bytes kDatagrams = {0x33, 1};
const Bytes kDraft02 = {0xab, 0x60, 0x37, 0x42, 1};
const Bytes kDraft07 = {0xc0, 0, 0, 0, 0xc6, 0x71, 0x70, 0x6a, 1};
// Types and ids of the form 0x21 + 0x1f * n are reserved, to be skipped.
const Bytes kGreaseSetting = {0x40, 0x5f, 0x7f, 0xff};
const Bytes kGreaseFrame = {0x40, 0x5f, 3, 1, 2, 3};

Bytes control(const Bytes& settings) { return join({{0x00}, short_frame(0x04, settings)}); }

void the_client_opens_with_the_expected_bytes() {
  assert(control_stream() == control(join({{0x01, 0}, kDatagrams, kDraft02, kDraft07})));
  assert(connect_request("example.com:4", "/a?b") ==
         headers(join({{0xcf, 0xd7, 0x27, 0x02}, text(":protocol"), {12}, text("webtransport"),
                       {0x50, 13}, text("example.com:4"), {0x51, 4}, text("/a?b")})));
}

void a_long_path_gets_longer_length_fields() {
  Bytes request = connect_request("a", "/" + std::string(299, 'p'));
  // The payload has 31 bytes before the path. The path's length, 300, is
  // 127 + 0x2d + 1 * 128.
  assert(request.size() == 3 + 335 && slice(request, 0, 3) == (Bytes{0x01, 0x41, 0x4f}));
  assert(slice(request, 34, 38) == (Bytes{0x51, 0x7f, 0xad, 0x01}));
}

void streams_and_datagrams_name_their_session() {
  assert(stream_header(0) == (Bytes{0x40, 0x41, 0}));
  assert(stream_header(64) == (Bytes{0x40, 0x41, 0x40, 64}));
  assert(stream_header(16384) == (Bytes{0x40, 0x41, 0x80, 0, 0x40, 0}));
  assert(stream_header(uint64_t{1} << 30) == (Bytes{0x40, 0x41, 0xc0, 0, 0, 0, 0x40, 0, 0, 0}));

  for (uint64_t session : {uint64_t{0}, uint64_t{4}, uint64_t{256}, (uint64_t{1} << 62) - 4}) {
    Bytes datagram = encode_session_datagram(session, Bytes{7, 8});
    assert(copy(*decode_session_datagram(session, datagram)) == (Bytes{7, 8}));
    assert(!decode_session_datagram(session + 4, datagram));
  }
  assert(encode_session_datagram(8, Bytes{7}) == (Bytes{2, 7}));
  assert(decode_session_datagram(0, Bytes{0})->size == 0);
  assert(!decode_session_datagram(0, Bytes{}));
  assert(!decode_session_datagram(0, Bytes{0x40}));
}

void settings_that_allow_webtransport_are_ready() {
  assert(read_stream(control(join({kConnect, kDatagrams, kDraft02, kDraft07}))) == Handshake::Ready);
  assert(read_stream(control(join({kDraft07, kDatagrams, kConnect}))) == Handshake::Ready);
  assert(read_stream(control(join({kGreaseSetting, kDraft02, kConnect, kDatagrams}))) == Handshake::Ready);
  // Later frames change nothing.
  assert(read_stream(join({control(join({kConnect, kDatagrams, kDraft02})), kGreaseFrame})) == Handshake::Ready);
}

void settings_without_webtransport_fail() {
  assert(read_stream(control({})) == Handshake::Failed);
  assert(read_stream(control(join({kDatagrams, kDraft02}))) == Handshake::Failed);
  assert(read_stream(control(join({kConnect, kDraft02}))) == Handshake::Failed);
  assert(read_stream(control(join({kConnect, kDatagrams}))) == Handshake::Failed);
  assert(read_stream(control(join({{0x08, 0}, kDatagrams, kDraft02}))) == Handshake::Failed);
}

void a_malformed_control_stream_fails() {
  Bytes good = join({kConnect, kDatagrams, kDraft02});
  assert(read_stream(control(join({good, {0x40}}))) == Handshake::Failed);     // Half an id.
  assert(read_stream(control(join({good, {0x06}}))) == Handshake::Failed);     // No value.
  assert(read_stream(control(join({good, {0x02, 0}}))) == Handshake::Failed);  // An HTTP/2 setting.
  assert(read_stream(join({{0x00}, kGreaseFrame, short_frame(0x04, good)})) == Handshake::Failed);
  assert(read_stream({0x00, 0x04, 0x80, 0, 0x40, 1}) == Handshake::Failed);  // 16 KiB and 1.
  assert(read_stream({0x00, 0x04, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}) == Handshake::Failed);
}

void other_server_streams_are_ignored() {
  assert(read_stream({0x02, 1, 2}) == Handshake::Ignored);        // QPACK encoder.
  assert(read_stream({0x03}) == Handshake::Ignored);              // QPACK decoder.
  assert(read_stream({0x40, 0x54, 0}) == Handshake::Ignored);     // A WebTransport stream.
  assert(read_stream({0x40, 0x5f, 9, 9}) == Handshake::Ignored);  // A reserved type.
}

void each_form_of_a_status_is_read() {
  assert(read_response(headers({0xd9})) == 200);
  assert(read_response(headers({0xff, 0x00})) == -100);
  assert(read_response(headers({0xff, 0x01})) == 204);
  assert(read_response(headers({0xff, 0x08})) == -500);
  assert(read_response(headers(join({{0x5f, 0x09, 3}, text("200")}))) == 200);
  assert(read_response(headers({0x5f, 0x09, 0x82, 0x10, 0x01})) == 200);  // Huffman, 15 bits.
  assert(read_response(headers({0x5f, 0x09, 0x82, 0x68, 0x00})) == -400);  // 16 bits, so no padding.
  assert(read_response(headers({0x5f, 0x09, 0x83, 0x68, 0x0c, 0xff})) == -403);
  assert(read_response(headers(join({{0x27, 0x00}, text(":status"), {3}, text("200")}))) == 200);
  assert(read_response(headers({0x2d, 0xb8, 0x84, 0x8d, 0x36, 0xa3, 0x82, 0x10, 0x01})) == 200);
}

void an_answer_other_than_success_fails() {
  assert(read_response(headers({0xdb})) == -404);
  assert(read_response(headers({0x5f, 0x09, 0x83, 0x68, 0x4f, 0xff})) == -429);
}

void what_comes_before_the_answer_is_skipped() {
  Bytes early_hints = headers({0xd8});
  assert(read_response(join({kGreaseFrame, early_hints, kGreaseFrame, headers({0xd9})})) == 200);
  assert(read_response(join({kGreaseFrame, early_hints})) == -103);  // Still waiting.
  assert(read<ResponseReader>(join({kGreaseFrame, early_hints})) == Handshake::More);
  // Fields after the status, and frames after the answer, are not read.
  assert(read_response(join({headers({0xd9, 0x80}), {0x00, 1, 9}})) == 200);
}

void a_malformed_answer_fails() {
  const Bytes answers[] = {
      headers({}),
      short_frame(0x01, {}),
      short_frame(0x01, {0x01, 0x00, 0xd9}),            // Needs the dynamic table.
      short_frame(0x01, {0x00}),                        // Half a prefix.
      headers({0x99}),                                  // A dynamic entry.
      headers({0x4f, 0x0a, 3, '2', '0', '0'}),          // A dynamic name.
      headers({0x10}),                                  // A dynamic entry after the base.
      headers({0x00, 3, '2', '0', '0'}),                // A dynamic name after the base.
      headers({0xc1}),                                  // Not a status.
      headers({0xff, 0x24}),                            // Past the static table.
      headers({0xff}),                                  // Half an index.
      headers(join({{0x51, 3}, text("200")})),          // A path of 200.
      headers(join({{0x21}, text("a"), {3}, text("200")})),
      headers(join({{0x5f, 0x09, 4}, text("200")})),    // Longer than the frame.
      headers(join({{0x5f, 0x09, 2}, text("20")})),
      headers(join({{0x5f, 0x09, 4}, text("2000")})),
      headers(join({{0x5f, 0x09, 3}, text("2x0")})),
      headers(join({{0x5f, 0x09, 3}, text("099")})),
      headers({0x5f, 0x09, 0x82, 0x10, 0x00}),          // Huffman padding of 0.
      headers({0x5f, 0x09, 0x83, 0x10, 0x01, 0xff}),    // A whole byte of padding.
      headers({0x5f, 0x09, 0x82, 0x69, 0xa6}),          // "444" cut to 16 bits.
      headers({0x5f, 0x09, 0x82, 0x1f, 0xff}),          // Not digits.
      headers({0x5f, 0x09, 0x81, 0x10}),
      headers({0x5f, 0x09, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}),
      {0x00, 1, 9},                                     // DATA first.
      short_frame(0x04, {}),
      short_frame(0x0d, {0}),
      {0x01, 0x80, 0, 0x40, 1},                         // 16 KiB and 1.
      {0x40, 0x5f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
  };
  for (const Bytes& answer : answers) assert(read<ResponseReader>(answer) == Handshake::Failed);
}

void a_cut_off_handshake_waits_for_more() {
  Bytes stream = control(join({kConnect, kDatagrams, kDraft07}));
  for (size_t length = 0; length < stream.size(); length++) {
    assert(ServerStreamReader().add(slice(stream, 0, length)) == Handshake::More);
  }
  Bytes answer = join({kGreaseFrame, headers({0x5f, 0x09, 0x82, 0x10, 0x01})});
  for (size_t length = 0; length < answer.size(); length++) {
    assert(ResponseReader().add(slice(answer, 0, length)) == Handshake::More);
  }
}

void no_changed_byte_breaks_a_reader() {
  Bytes stream = control(join({kConnect, kDatagrams, kDraft02, kDraft07}));
  Bytes answer = join({kGreaseFrame, headers({0x2d, 0xb8, 0x84, 0x8d, 0x36, 0xa3, 0x82, 0x10, 0x01})});
  for (int value = 0; value < 256; value++) {
    for (size_t at = 0; at < stream.size(); at++) {
      Bytes changed = stream;
      changed[at] = static_cast<uint8_t>(value);
      read_stream(changed);
    }
    for (size_t at = 0; at < answer.size(); at++) {
      Bytes changed = answer;
      changed[at] = static_cast<uint8_t>(value);
      read<ResponseReader>(changed);
    }
  }
}

}  // namespace

int main() {
  the_client_opens_with_the_expected_bytes();
  a_long_path_gets_longer_length_fields();
  streams_and_datagrams_name_their_session();
  settings_that_allow_webtransport_are_ready();
  settings_without_webtransport_fail();
  a_malformed_control_stream_fails();
  other_server_streams_are_ignored();
  each_form_of_a_status_is_read();
  an_answer_other_than_success_fails();
  what_comes_before_the_answer_is_skipped();
  a_malformed_answer_fails();
  a_cut_off_handshake_waits_for_more();
  no_changed_byte_breaks_a_reader();
}
