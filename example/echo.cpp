// A player that sends every event and input it receives back to the room, and
// leaves when it receives the event "bye". It prints a checksum of each event,
// not the event.
//   echo PROJECT_KEY             creates a room and prints its ID
//   echo PROJECT_KEY ROOM_ID     joins that room
// A third argument is the address of another Chomu API than the default.
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <optional>
#include <string_view>
#include <thread>

#include "../src/client.hpp"

using namespace chomu;

namespace {

/// FNV-1a.
uint32_t checksum(ByteView bytes) {
  uint32_t hash = 2166136261;
  for (size_t i = 0; i < bytes.size; i++) hash = (hash ^ bytes.data[i]) * 16777619;
  return hash;
}

/// Prints the message and answers it. False if it asks to leave.
bool handle(Room& room, const Message& message) {
  if (message.channel == kPresence) {
    for (const Presence& record : decode_presence(message.payload)) {
      std::printf("player %" PRIu64 " %s\n", record.player, record.kind == PresenceKind::Join ? "joined" : "left");
    }
    return true;
  }
  std::optional<Relayed> event = decode_relayed(message.payload);
  if (!event) return true;
  std::string_view text(reinterpret_cast<const char*>(event->payload.data), event->payload.size);
  if (text == "bye") return false;
  bool sent = room.send(message.channel, event->payload);
  std::printf("event from %" PRIu64 " on channel %d: %zu bytes, checksum %08x%s\n", event->player, message.channel,
              event->payload.size, checksum(event->payload), sent ? "" : ", not sent back");
  return true;
}

}  // namespace

int main(int count, char** arguments) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  if (count < 2) {
    std::puts("usage: echo PROJECT_KEY [ROOM_ID] [API_URL]");
    return 2;
  }
  Settings settings;
  settings.project_key = arguments[1];
  if (count > 3) settings.api_url = arguments[3];
  Client client(settings);
  Room room = count > 2 && arguments[2][0] ? client.join_room(arguments[2]) : client.create_room();

  State before = State::Joining;
  while (room.poll() <= State::Joined) {
    if (room.state() != before) std::printf("joined room %s as player %" PRIu64 "\n", room.id().c_str(), room.player());
    before = room.state();
    Message message;
    while (room.next(message)) {
      if (!handle(room, message)) room.close();
    }
    Input input;
    while (room.next_input(input)) room.send_input(input.sequence, input.payload);
    std::this_thread::sleep_for(std::chrono::milliseconds(16));  // One frame.
  }

  if (room.state() == State::Closed && room.close_code() == Close::Left) {
    std::puts("left the room");
    return 0;
  }
  // `message` is for the player, and `failure` for a log.
  std::printf("%s (state %d, close code %u, %s)\n", room.message(), static_cast<int>(room.state()),
              static_cast<unsigned>(room.close_code()), room.failure());
  return 1;
}
