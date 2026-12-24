// A live test of the SDK: two players in one room on Chomu, and a third from
// the Godot add-on, which runs live.gd.
//   CHOMU_PROJECT_KEY=pk_your_project_key live room-code.txt
// It writes the room's code into that file, for the third player to join.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../src/client.hpp"

using namespace chomu;

namespace {

struct Player {
  Room room;
  /// The events that arrived, who joined under which name, and whose inputs
  /// arrived.
  std::vector<std::string> events;
  std::map<uint64_t, std::string> joined;
  std::set<uint64_t> inputs;
  uint32_t sequence = 0;

  explicit Player(Room joining) : room(std::move(joining)) {}

  void poll() {
    room.poll();
    Message message;
    while (room.next(message)) {
      if (message.channel == kPresence) {
        for (const Presence& record : decode_presence(message.payload)) {
          if (record.kind == PresenceKind::Join) joined[record.player] = record.name;
        }
      } else if (auto event = decode_relayed(message.payload)) {
        events.emplace_back(reinterpret_cast<const char*>(event->payload.data), event->payload.size);
      }
    }
    Input input;
    while (room.next_input(input)) inputs.insert(input.player);
    // An input every frame, like a game's movement.
    const uint8_t step[] = {'s'};
    room.send_input(sequence++, {step, sizeof(step)});
  }

  void say(const std::string& text) { room.send(1, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}); }
  bool heard(const std::string& text) const { return std::find(events.begin(), events.end(), text) != events.end(); }
  bool is_in() const { return room.state() == State::Joined; }
};

std::vector<Player*> players;
int failures = 0;

void check(bool passed, const char* what) {
  std::printf("C++   %s  %s\n", passed ? "pass" : "FAIL", what);
  if (!passed) failures++;
}

/// Polls every player each frame until `done`. If that takes too long, the
/// test ends here.
template <typename Done>
void until(const char* what, Done done, int seconds = 20) {
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) {
      check(false, what);
      for (Player* player : players) {
        std::printf("C++   a room: state %d, close code %u, %s\n", static_cast<int>(player->room.state()),
                    static_cast<unsigned>(player->room.close_code()), player->room.failure());
      }
      std::exit(1);
    }
    for (Player* player : players) player->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  check(true, what);
}

}  // namespace

int main(int count, char** arguments) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const char* key = std::getenv("CHOMU_PROJECT_KEY");
  if (count < 2 || !key || !*key) {
    std::puts("Usage: CHOMU_PROJECT_KEY=pk_your_project_key live room-code.txt");
    return 2;
  }
  Settings settings;
  settings.project_key = key;
  if (const char* api = std::getenv("CHOMU_API_URL")) settings.api_url = api;
  Client first(settings), second(settings);

  RoomOptions options;
  options.player_name = "Ann";
  Player ann(first.create_room(options));
  players.push_back(&ann);
  until("Ann creates a room", [&] { return ann.is_in(); });
  const std::string code = ann.room.code();
  check(code.size() == 6, "the room has a code of six characters");
  // Without a code, the test goes on with the room's ID.
  std::string typed = code.empty() ? ann.room.id() : code;
  std::ofstream(arguments[1]) << typed;

  // Ben types the code the way a player might.
  if (!code.empty()) {
    for (char& letter : typed) letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    typed.insert(3, " ");
  }
  Player ben(second.join_room(typed, "Ben"));
  players.push_back(&ben);
  until("Ben joins by the code, in small letters with a space", [&] { return ben.is_in(); });
  check(ben.room.id() == ann.room.id(), "both are in the same room");
  const uint64_t ann_id = ann.room.player(), ben_id = ben.room.player();
  until("each sees the other join", [&] { return ann.joined.count(ben_id) && ben.joined.count(ann_id); });
  check(ann.joined[ben_id] == "Ben" && ben.joined[ann_id] == "Ann", "with the other's name");

  uint64_t cy_id = 0;
  until(
      "the Godot player joins",
      [&] {
        for (const auto& player : ann.joined) {
          if (player.first != ben_id) cy_id = player.first;
        }
        return cy_id != 0 && ben.joined.count(cy_id);
      },
      90);
  check(ann.joined[cy_id] == "Cy" && ben.joined[cy_id] == "Cy", "with its name");

  std::vector<PlayerInfo> list;
  ann.room.list_players();
  until("Ann gets the player list", [&] { return ann.room.next_players(list); });
  std::set<std::string> names;
  for (const PlayerInfo& info : list) names.insert(info.name);
  check(list.size() == 3 && list.back().id == ann_id, "the list has three players, Ann last");
  check(names == std::set<std::string>{"Ann", "Ben", "Cy"}, "and their names");

  ann.say("hello from Ann");
  ben.say("hello from Ben");
  until("events reach every player", [&] {
    return ann.heard("hello from Ben") && ben.heard("hello from Ann") && ann.heard("hello from Cy") &&
           ben.heard("hello from Cy");
  });
  until("inputs reach every player", [&] {
    return ann.inputs.count(ben_id) && ann.inputs.count(cy_id) && ben.inputs.count(ann_id) && ben.inputs.count(cy_id);
  });

  ben.room = ben.room.reconnect();
  until("Ben reconnects", [&] { return ben.is_in(); });
  check(ben.room.player() == ben_id, "as the same player");
  ann.say("after Ben is back");
  until("and gets events again", [&] { return ben.heard("after Ben is back"); });
  ann.say("reconnect, Cy");
  until("the Godot player reconnects", [&] { return ann.heard("back from Cy"); }, 30);

  ann.say("done");
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  until("the last event leaves", [&] { return std::chrono::steady_clock::now() > end; });
  std::printf("C++   %d failed\n", failures);
  return failures ? 1 : 0;
}
