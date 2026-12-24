#include "test.hpp"

#include <utility>

#include "../src/messages.hpp"

using namespace chomu;

namespace {

struct Received {
  std::optional<uint8_t> answer;
  std::vector<std::pair<uint8_t, Bytes>> messages;
  Read end = Read::More;

  bool operator==(const Received& other) const {
    return answer == other.answer && messages == other.messages && end == other.end;
  }
};

/// Gives a reader the stream in pieces that end at `cuts` and at its end.
Received receive(const Bytes& stream, const std::vector<size_t>& cuts) {
  StreamReader reader;
  Received received;
  size_t from = 0;
  auto read_to = [&](size_t to) {
    reader.add(slice(stream, from, to));
    from = to;
    Message message;
    while ((received.end = reader.next(message)) == Read::Done) {
      received.messages.emplace_back(message.channel, copy(message.payload));
    }
  };
  for (size_t cut : cuts) read_to(cut);
  read_to(stream.size());
  received.answer = reader.answer();
  return received;
}

std::vector<size_t> every_byte(const Bytes& stream) {
  std::vector<size_t> cuts;
  for (size_t cut = 0; cut < stream.size(); cut++) cuts.push_back(cut);
  return cuts;
}

Bytes presence_record(uint8_t player, uint8_t kind, uint8_t arg, std::string_view name) {
  return join({{player, 0, 0, 0, 0, 0, 0, 0x80, kind, arg, 0, 0, 0, static_cast<uint8_t>(name.size())}, text(name)});
}

void client_messages_have_the_documented_bytes() {
  assert(encode_ticket(Bytes{9, 8, 7}) == (Bytes{3, 0, 0, 0, 9, 8, 7}));
  assert(encode_event(0, Bytes{7}) == (Bytes{2, 0, 0, 0, 0, 7}));
  assert(encode_event(254, Bytes{}) == (Bytes{1, 0, 0, 0, 254}));
  assert(encode_input(0x01020304, Bytes{8}) == (Bytes{4, 3, 2, 1, 8}));
}

void an_event_the_server_would_refuse_is_not_encoded() {
  assert(!encode_event(kPresence, Bytes{1}));
  assert(encode_event(1, Bytes(kMaxEvent))->size() == 5 + kMaxEvent);
  assert(!encode_event(1, Bytes(kMaxEvent + 1)));
}

void messages_survive_every_split() {
  Bytes stream = join({{0}, {3, 0, 0, 0, 5, 1, 2}, {1, 0, 0, 0, 6}, {2, 0, 0, 0, 255, 9}});
  Received whole = receive(stream, {});
  assert(whole.answer == 0 && whole.end == Read::More);
  assert((whole.messages == std::vector<std::pair<uint8_t, Bytes>>{{5, {1, 2}}, {6, {}}, {255, {9}}}));
  for (size_t cut = 0; cut <= stream.size(); cut++) assert(receive(stream, {cut}) == whole);
  assert(receive(stream, every_byte(stream)) == whole);
}

void a_cut_off_stream_gives_only_its_whole_messages() {
  Bytes stream = {0, 3, 0, 0, 0, 5, 1, 2};
  assert(!receive({}, {}).answer);
  for (size_t length = 1; length < stream.size(); length++) {
    Received received = receive(slice(stream, 0, length), {});
    assert(received.answer == 0 && received.messages.empty() && received.end == Read::More);
  }
}

void frames_of_an_impossible_length_are_bad() {
  Bytes largest = join({{0, 0x00, 0x40, 0, 0, 5}, Bytes(kMaxFrame - 1)});
  assert(receive(largest, {}).messages.at(0).second.size() == kMaxFrame - 1);
  // The length alone is enough to refuse it.
  assert(receive({0, 0x01, 0x40, 0, 0}, {}).end == Read::Bad);
  assert(receive({0, 0xff, 0xff, 0xff, 0xff}, {}).end == Read::Bad);
  assert(receive({0, 0, 0, 0, 0}, {}).end == Read::Bad);
}

void every_close_code_arrives_as_an_answer_and_in_presence() {
  const Close codes[] = {Close::Left, Close::BadTicket, Close::Expired, Close::WrongAddress, Close::Replayed,
                         Close::Full, Close::RoomUnavailable, Close::Kicked, Close::Slow, Close::Replaced,
                         Close::NoSeat};
  uint8_t number = 0;
  for (Close code : codes) {
    assert(static_cast<uint32_t>(code) == number);
    assert(receive({number}, {}).answer == number);
    assert(decode_presence(presence_record(1, 2, number, "")).at(0).code == code);
    number++;
  }
}

void datagrams_and_relayed_events_need_their_headers() {
  Bytes datagram = {3, 4, 5};
  std::optional<Message> message = decode_datagram(datagram);
  assert(message->channel == 3 && copy(message->payload) == (Bytes{4, 5}));
  assert(decode_datagram(Bytes{3})->payload.size == 0);
  assert(!decode_datagram(Bytes{}));

  Bytes payload = {8, 7, 6, 5, 4, 3, 2, 0xf1, 9};
  std::optional<Relayed> event = decode_relayed(payload);
  assert(event->player == 0xf102030405060708 && copy(event->payload) == (Bytes{9}));
  assert(decode_relayed(slice(payload, 0, 8))->payload.size == 0);
  assert(!decode_relayed(slice(payload, 0, 7)));
}

void an_input_needs_channel_0_and_its_whole_header() {
  Bytes datagram = {0, 8, 7, 6, 5, 4, 3, 2, 0xf1, 4, 3, 2, 0xf1, 9, 10};
  std::optional<Input> input = decode_input(datagram);
  assert(input->player == 0xf102030405060708 && input->sequence == 0xf1020304);
  assert(copy(input->payload) == (Bytes{9, 10}));
  assert(decode_input(slice(datagram, 0, 13))->payload.size == 0);
  for (size_t length = 0; length < 13; length++) assert(!decode_input(slice(datagram, 0, length)));
  for (uint8_t channel : {uint8_t{1}, kPresence}) {
    datagram[0] = channel;
    assert(!decode_input(datagram));
  }
}

void presence_reads_each_whole_record() {
  Bytes payload = join({presence_record(1, 1, 3, "Ann, the 1st!"), presence_record(2, 1, 0, ""),
                        presence_record(3, 2, 9, "")});
  std::vector<Presence> records = decode_presence(payload);
  assert(records.size() == 3);
  assert(records[0].player == 0x8000000000000001 && records[0].name == "Ann, the 1st!");
  // A join has no code, whatever its reserved field holds.
  assert(records[0].kind == PresenceKind::Join && records[0].code == Close::Left);
  assert(records[1].kind == PresenceKind::Join && records[1].name.empty());
  assert(records[2].kind == PresenceKind::Leave && records[2].code == Close::Replaced);

  for (size_t length = 0; length < payload.size(); length++) {
    size_t whole = length < 27 ? 0 : length < 41 ? 1 : 2;
    assert(decode_presence(slice(payload, 0, length)).size() == whole);
  }
}

void no_changed_byte_breaks_a_reader() {
  Bytes records = join({presence_record(1, 1, 0, "Ann"), presence_record(2, 2, 7, "")});
  Bytes stream = join({{0, static_cast<uint8_t>(1 + records.size()), 0, 0, 0, 255}, records, {1, 0, 0, 0, 6}});
  for (size_t at = 0; at < stream.size(); at++) {
    for (int value = 0; value < 256; value++) {
      Bytes changed = stream;
      changed[at] = static_cast<uint8_t>(value);
      Received whole = receive(changed, {});
      assert(receive(changed, every_byte(changed)) == whole);
      for (const auto& [channel, payload] : whole.messages) decode_presence(slice(payload, 0, payload.size()));
    }
  }
}

}  // namespace

int main() {
  client_messages_have_the_documented_bytes();
  an_event_the_server_would_refuse_is_not_encoded();
  messages_survive_every_split();
  a_cut_off_stream_gives_only_its_whole_messages();
  frames_of_an_impossible_length_are_bad();
  every_close_code_arrives_as_an_answer_and_in_presence();
  datagrams_and_relayed_events_need_their_headers();
  an_input_needs_channel_0_and_its_whole_header();
  presence_reads_each_whole_record();
  no_changed_byte_breaks_a_reader();
}
