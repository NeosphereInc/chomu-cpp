#include "messages.hpp"

#include <utility>

namespace chomu {
namespace {

void put_u32(Bytes& out, uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

void put(Bytes& out, ByteView bytes) { out.insert(out.end(), bytes.data, bytes.data + bytes.size); }

/// Takes a little-endian integer of `sizeof(Integer)` bytes.
template <typename Integer>
bool take_integer(ByteView& in, Integer& value) {
  ByteView bytes;
  if (!in.take(sizeof(Integer), bytes)) return false;
  uint64_t wide = 0;
  for (size_t i = bytes.size; i-- > 0;) wide = wide << 8 | bytes.data[i];
  value = static_cast<Integer>(wide);
  return true;
}

}  // namespace

Bytes encode_ticket(ByteView ticket) {
  Bytes out;
  put_u32(out, static_cast<uint32_t>(ticket.size));
  put(out, ticket);
  return out;
}

std::optional<Bytes> encode_event(uint8_t channel, ByteView payload) {
  if (payload.size > (channel == kPresence ? 0 : kMaxEvent)) return std::nullopt;
  Bytes out;
  out.reserve(5 + payload.size);
  put_u32(out, static_cast<uint32_t>(1 + payload.size));
  out.push_back(channel);
  put(out, payload);
  return out;
}

Bytes encode_input(uint32_t sequence, ByteView payload) {
  Bytes out;
  out.reserve(4 + payload.size);
  put_u32(out, sequence);
  put(out, payload);
  return out;
}

std::optional<Message> decode_datagram(ByteView datagram) {
  Message message;
  if (!take_integer(datagram, message.channel)) return std::nullopt;
  message.payload = datagram;
  return message;
}

std::optional<Input> decode_input(ByteView datagram) {
  uint8_t channel = 0;
  Input input;
  if (!take_integer(datagram, channel) || channel != 0 || !take_integer(datagram, input.player) ||
      !take_integer(datagram, input.sequence)) {
    return std::nullopt;
  }
  input.payload = datagram;
  return input;
}

std::optional<Relayed> decode_relayed(ByteView payload) {
  Relayed event;
  if (!take_integer(payload, event.player)) return std::nullopt;
  event.payload = payload;
  return event;
}

std::vector<Presence> decode_presence(ByteView payload) {
  std::vector<Presence> records;
  for (;;) {
    Presence record;
    uint8_t kind = 0, length = 0;
    uint32_t arg = 0;
    ByteView name;
    if (!take_integer(payload, record.player) || !take_integer(payload, kind) || !take_integer(payload, arg) ||
        !take_integer(payload, length) || !payload.take(length, name)) {
      return records;
    }
    record.kind = static_cast<PresenceKind>(kind);
    if (record.kind == PresenceKind::Leave) record.code = static_cast<Close>(arg);
    if (record.kind == PresenceKind::Listed) record.ping = arg;
    record.name.assign(name.data, name.data + name.size);
    records.push_back(std::move(record));
  }
}

void StreamReader::add(ByteView bytes) {
  if (!answer_) {
    uint8_t answer = 0;
    if (!take_integer(bytes, answer)) return;
    answer_ = answer;
  }
  buffer_.add(bytes);
}

Read StreamReader::next(Message& message) {
  ByteView rest = buffer_.unread();
  uint32_t length = 0;
  if (!take_integer(rest, length)) return Read::More;
  // A frame has at least its channel.
  if (length == 0 || length > kMaxFrame) return Read::Bad;
  ByteView body;
  if (!rest.take(length, body)) return Read::More;
  take_integer(body, message.channel);
  message.payload = body;
  buffer_.keep(rest);
  return Read::Done;
}

}  // namespace chomu
