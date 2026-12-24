#include "webtransport.hpp"

namespace chomu {
namespace {

constexpr uint64_t kControlStream = 0x00;
constexpr uint64_t kWebTransportStream = 0x41;

constexpr uint64_t kHeadersFrame = 0x01;
constexpr uint64_t kSettingsFrame = 0x04;
/// Longest handshake frame to accept. Real ones are far shorter.
constexpr uint64_t kMaxHandshakeFrame = 16 * 1024;

constexpr uint64_t kQpackMaxTableCapacity = 0x01;
constexpr uint64_t kEnableConnectProtocol = 0x08;
constexpr uint64_t kH3Datagram = 0x33;
constexpr uint64_t kEnableWebTransport = 0x2b603742;
constexpr uint64_t kWebTransportMaxSessions = 0xc671706a;

/// Appends a QUIC variable-length integer. `value` is below 2^62.
void put_varint(Bytes& out, uint64_t value) {
  int prefix = value < 1u << 6 ? 0 : value < 1u << 14 ? 1 : value < 1u << 30 ? 2 : 3;
  int last = (8 << prefix) - 8;
  out.push_back(static_cast<uint8_t>(prefix << 6 | static_cast<int>(value >> last)));
  for (int shift = last - 8; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

bool take_varint(ByteView& in, uint64_t& value) {
  ByteView bytes;
  if (in.size == 0 || !in.take(uint64_t{1} << (in.data[0] >> 6), bytes)) return false;
  value = bytes.data[0] & 0x3f;
  for (size_t i = 1; i < bytes.size; i++) value = value << 8 | bytes.data[i];
  return true;
}

Bytes frame(uint64_t type, const Bytes& payload) {
  Bytes out;
  put_varint(out, type);
  put_varint(out, payload.size());
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

/// Takes one whole HTTP/3 frame, or leaves `in` as it is.
Read take_frame(ByteView& in, uint64_t& type, ByteView& payload) {
  ByteView rest = in;
  uint64_t length = 0;
  if (!take_varint(rest, type) || !take_varint(rest, length)) return Read::More;
  if (length > kMaxHandshakeFrame) return Read::Bad;
  if (!rest.take(length, payload)) return Read::More;
  in = rest;
  return Read::Done;
}

/// Whether a SETTINGS payload is valid and allows WebTransport.
bool allows_webtransport(ByteView settings) {
  bool connect = false, datagrams = false, webtransport = false;
  while (settings.size > 0) {
    uint64_t id = 0, value = 0;
    if (!take_varint(settings, id) || !take_varint(settings, value)) return false;
    // HTTP/3 forbids these HTTP/2 settings.
    if (id == 0 || (id >= 2 && id <= 5)) return false;
    if (id == kEnableConnectProtocol) connect = value == 1;
    if (id == kH3Datagram) datagrams = value == 1;
    // Drafts of WebTransport differ in which of the two they use.
    if (id == kEnableWebTransport || id == kWebTransportMaxSessions) webtransport |= value > 0;
  }
  return connect && datagrams && webtransport;
}

// QPACK (RFC 9204), without its dynamic table.

/// Appends an integer whose first byte has `flags` above a `bits`-bit prefix.
void put_prefixed(Bytes& out, uint8_t flags, int bits, uint64_t value) {
  uint64_t max = (1u << bits) - 1;
  if (value < max) {
    out.push_back(static_cast<uint8_t>(flags | value));
    return;
  }
  out.push_back(static_cast<uint8_t>(flags | max));
  for (value -= max; value >= 0x80; value >>= 7) out.push_back(static_cast<uint8_t>(value | 0x80));
  out.push_back(static_cast<uint8_t>(value));
}

bool take_prefixed(ByteView& in, int bits, uint64_t& value) {
  ByteView byte;
  if (!in.take(1, byte)) return false;
  uint64_t max = (1u << bits) - 1;
  value = byte.data[0] & max;
  if (value < max) return true;
  // Lengths and indexes that matter end long before 56 bits.
  for (int shift = 0; shift < 56; shift += 7) {
    if (!in.take(1, byte)) return false;
    value += static_cast<uint64_t>(byte.data[0] & 0x7f) << shift;
    if (byte.data[0] < 0x80) return true;
  }
  return false;
}

/// Appends a string without Huffman coding.
void put_string(Bytes& out, uint8_t flags, int bits, std::string_view text) {
  put_prefixed(out, flags, bits, text.size());
  out.insert(out.end(), text.begin(), text.end());
}

/// Takes a string whose Huffman flag is the bit above its length prefix.
bool take_string(ByteView& in, int bits, bool& huffman, ByteView& text) {
  huffman = in.size > 0 && (in.data[0] >> bits & 1);
  uint64_t length = 0;
  return take_prefixed(in, bits, length) && in.take(length, text);
}

bool equals(ByteView bytes, std::string_view text) {
  return std::string_view(reinterpret_cast<const char*>(bytes.data), bytes.size) == text;
}

/// The status in entry `index` of the static table, or 0 if the entry is not
/// a `:status`.
int static_status(uint64_t index) {
  constexpr int from24[] = {103, 200, 304, 404, 503};
  constexpr int from63[] = {100, 204, 206, 302, 400, 403, 421, 425, 500};
  if (index >= 24 && index < 29) return from24[index - 24];
  if (index >= 63 && index < 72) return from63[index - 63];
  return 0;
}

/// Reads a status of three digits, or returns 0.
int parse_status(ByteView text, bool huffman) {
  int status = 0;
  if (!huffman) {
    if (text.size != 3) return 0;
    for (size_t i = 0; i < 3; i++) {
      if (text.data[i] < '0' || text.data[i] > '9') return 0;
      status = status * 10 + (text.data[i] - '0');
    }
    return status;
  }
  // The Huffman codes of 0 to 2 are the 5-bit 0x00 to 0x02, and those of 3 to
  // 9 are the 6-bit 0x19 to 0x1f. So a status takes 2 or 3 bytes.
  if (text.size < 2 || text.size > 3) return 0;
  uint32_t bits = 0;
  for (size_t i = 0; i < text.size; i++) bits = bits << 8 | text.data[i];
  int left = static_cast<int>(text.size) * 8;
  for (int i = 0; i < 3; i++) {
    uint32_t five = left < 5 ? 0x1f : bits >> (left - 5) & 0x1f;
    uint32_t six = left < 6 ? 0x3f : bits >> (left - 6) & 0x3f;
    if (five <= 0x02) {
      status = status * 10 + static_cast<int>(five);
      left -= 5;
    } else if (six >= 0x19 && six <= 0x1f) {
      status = status * 10 + static_cast<int>(six - 0x16);
      left -= 6;
    } else {
      return 0;
    }
  }
  // The rest of the last byte is ones.
  uint32_t padding = (1u << left) - 1;
  return left < 8 && (bits & padding) == padding ? status : 0;
}

/// The status in a HEADERS payload, or 0. HTTP/3 puts `:status` before every
/// other field, so only the first field matters.
int read_status(ByteView in) {
  uint64_t required_inserts = 0, base = 0, index = 0;
  if (!take_prefixed(in, 8, required_inserts) || required_inserts != 0 || !take_prefixed(in, 7, base)) return 0;
  if (in.size == 0) return 0;
  uint8_t first = in.data[0];
  bool huffman = false;
  ByteView name, value;
  if (first >> 6 == 0b11) {  // A static entry.
    return take_prefixed(in, 6, index) ? static_status(index) : 0;
  }
  if (first >> 6 == 0b01 && (first & 0x10)) {  // A static name with its own value.
    if (!take_prefixed(in, 4, index) || static_status(index) == 0) return 0;
  } else if (first >> 5 == 0b001) {  // Its own name and value.
    if (!take_string(in, 3, huffman, name)) return 0;
    if (!equals(name, huffman ? "\xb8\x84\x8d\x36\xa3" : ":status")) return 0;
  } else {  // An entry of the dynamic table, which stays empty.
    return 0;
  }
  return take_string(in, 7, huffman, value) ? parse_status(value, huffman) : 0;
}

}  // namespace

Bytes control_stream() {
  // Each setting is followed by its value.
  constexpr uint64_t settings[] = {kQpackMaxTableCapacity, 0, kH3Datagram, 1,
                                   kEnableWebTransport, 1, kWebTransportMaxSessions, 1};
  Bytes payload;
  for (uint64_t value : settings) put_varint(payload, value);
  Bytes out = frame(kSettingsFrame, payload);
  out.insert(out.begin(), kControlStream);
  return out;
}

Bytes connect_request(std::string_view authority, std::string_view path) {
  Bytes fields = {0x00, 0x00};  // No use of the dynamic table.
  put_prefixed(fields, 0xc0, 6, 15);  // :method CONNECT
  put_prefixed(fields, 0xc0, 6, 23);  // :scheme https
  put_string(fields, 0x20, 3, ":protocol");
  put_string(fields, 0x00, 7, "webtransport");
  put_prefixed(fields, 0x50, 4, 0);  // :authority
  put_string(fields, 0x00, 7, authority);
  put_prefixed(fields, 0x50, 4, 1);  // :path
  put_string(fields, 0x00, 7, path);
  return frame(kHeadersFrame, fields);
}

Bytes stream_header(uint64_t session) {
  Bytes out;
  put_varint(out, kWebTransportStream);
  put_varint(out, session);
  return out;
}

Bytes encode_session_datagram(uint64_t session, ByteView payload) {
  Bytes out;
  out.reserve(8 + payload.size);
  put_varint(out, session / 4);
  out.insert(out.end(), payload.data, payload.data + payload.size);
  return out;
}

std::optional<ByteView> decode_session_datagram(uint64_t session, ByteView datagram) {
  uint64_t quarter = 0;
  if (!take_varint(datagram, quarter) || quarter != session / 4) return std::nullopt;
  return datagram;
}

Handshake ServerStreamReader::add(ByteView bytes) {
  if (state_ != Handshake::More) return state_;
  buffer_.add(bytes);
  return state_ = parse();
}

Handshake ServerStreamReader::parse() const {
  ByteView in = buffer_.unread(), payload;
  uint64_t type = 0;
  if (!take_varint(in, type)) return Handshake::More;
  if (type != kControlStream) return Handshake::Ignored;
  Read read = take_frame(in, type, payload);
  if (read == Read::More) return Handshake::More;
  // The settings are always the first frame.
  if (read == Read::Bad || type != kSettingsFrame) return Handshake::Failed;
  return allows_webtransport(payload) ? Handshake::Ready : Handshake::Failed;
}

Handshake ResponseReader::add(ByteView bytes) {
  if (state_ != Handshake::More) return state_;
  buffer_.add(bytes);
  return state_ = parse();
}

Handshake ResponseReader::parse() {
  ByteView in = buffer_.unread(), payload;
  uint64_t type = 0;
  for (;;) {
    Read read = take_frame(in, type, payload);
    if (read == Read::More) return Handshake::More;
    if (read == Read::Bad) return Handshake::Failed;
    buffer_.keep(in);
    if (type == kHeadersFrame) {
      status_ = read_status(payload);
      if (status_ >= 200 && status_ < 300) return Handshake::Ready;
      // After an interim answer comes another one.
      if (status_ < 100 || status_ >= 200) return Handshake::Failed;
    } else if (type < 0x0a || type == 0x0d) {
      // HTTP/3 defines or forbids these types, and none may come before the
      // answer. It says to skip the types it does not know.
      return Handshake::Failed;
    }
  }
}

}  // namespace chomu
