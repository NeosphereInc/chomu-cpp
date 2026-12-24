# Chomu C++ SDK

[Chomu](https://chomu.ai/home/) is low-latency multiplayer infrastructure for games and AI agents. Create rooms, connect players and exchange real-time game data at scale.

Use the C++ SDK to list, create and join rooms from a native game. Chomu relays each message to the other players in the room, whether they use this SDK or the [JavaScript SDK](https://github.com/NeosphereInc/chomu-js). Your game decides what the message means.

For Godot, use the [Chomu add-on](godot/README.md), which is built on this SDK. The [download](https://github.com/NeosphereInc/chomu-cpp/releases/latest/download/chomu-godot.zip) is ready to use on Macs and Windows.

## Links

- [Home page](https://chomu.ai/home/): sign in, create a project and copy its key.
- [Demo](https://chomu.ai/home/demo/): Tugshot, an online arena game made with Godot. It runs in the browser.
- [Quickstart](https://chomu.ai/home/quickstart/): your first room, in JavaScript.
- [llms.txt](https://chomu.ai/llms.txt): a guide to every Chomu page, for AI agents.
- [skill.md](https://chomu.ai/skill.md): teaches a coding agent to add Chomu to a game, in JavaScript.

## Start

It is written in C++17 for Macs and 64-bit Windows, and tested on Apple silicon and Windows Server 2025. Other systems are not supported yet.

### 1. Get a project key

Sign in at the [home page](https://chomu.ai/home/), create a project and copy its key. The key is public: it goes into the game.

### 2. Install

The SDK needs [ngtcp2](https://github.com/ngtcp2/ngtcp2) with its OpenSSL part, OpenSSL, and libcurl. macOS has libcurl. With Homebrew:

```sh
brew install libngtcp2 openssl@4
```

On Windows, the SDK uses WinHTTP, which is part of Windows, in place of libcurl. [`godot/release-windows.ps1`](godot/release-windows.ps1) builds ngtcp2 and OpenSSL as static libraries from their source archives, into a folder of your choice. The top of the script says what it needs.

```bat
powershell -File godot\release-windows.ps1 ngtcp2-1.27.0.tar.xz openssl-4.1.1.tar.gz -Libraries libraries
```

### 3. Create or join a room, send and receive

Save this as `game.cpp` in this folder, with your project key.

```cpp
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <thread>

#include "src/client.hpp"

int main(int count, char** arguments) {
  chomu::Settings settings;
  settings.project_key = "pk_your_project_key";
  chomu::Client client(settings);

  // With a room ID or a room code, join that room. Without one, create a room.
  chomu::Room room = count > 1 ? client.join_room(arguments[1]) : client.create_room();

  bool greeted = false;
  while (room.poll() <= chomu::State::Joined) {  // Once every frame.
    if (room.state() == chomu::State::Joined && !greeted) {
      greeted = true;
      std::printf("Room ID: %s\n", room.id().c_str());
      const uint8_t hello[] = {'H', 'i'};
      room.send(1, {hello, sizeof hello});
    }
    chomu::Message message;
    while (room.next(message)) {
      if (message.channel == chomu::kPresence) {
        for (const chomu::Presence& record : chomu::decode_presence(message.payload)) {
          bool joined = record.kind == chomu::PresenceKind::Join;
          std::printf("Player %" PRIu64 " %s\n", record.player, joined ? "joined" : "left");
        }
      } else if (auto event = chomu::decode_relayed(message.payload)) {
        std::printf("Player %" PRIu64 " sent %zu bytes on channel %d\n", event->player, event->payload.size,
                    message.channel);
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  std::printf("%s\n", room.message());
}
```

Build and run it. The first player prints a room ID. Give that ID to the second player.

Every room also has a code for friends, such as `K7R 4MX`. `room.code()` is its six characters. A code works while its room is open, and is easy to read out. Show it in two groups of three. In the rare case that a room has no code, `code()` is empty and `id()` still works. `join_room` takes a room ID or a code, as the player typed it: capitals, spaces and dashes don't matter. A code belongs to one game. An address that tries many wrong codes has to wait a minute: a join by code then fails with HTTP 429.

```sh
NGTCP2=/opt/homebrew/opt/libngtcp2 OPENSSL=/opt/homebrew/opt/openssl@4
clang++ -std=c++17 -O2 -I "$NGTCP2/include" -I "$OPENSSL/include" game.cpp src/*.cpp \
  -L "$NGTCP2/lib" -L "$OPENSSL/lib" -lngtcp2_crypto_ossl -lngtcp2 -lssl -lcrypto -lcurl -o game
./game
./game ROOM_ID
```

On Windows, in the x64 Native Tools Command Prompt of Visual Studio 2022. [`msvc.rsp`](msvc.rsp) has the compiler options that the SDK is built and tested with:

```bat
cl @msvc.rsp /O2 /Ilibraries\include game.cpp src\*.cpp /link /LIBPATH:libraries\lib ngtcp2.lib libssl.lib libcrypto.lib ^
  ws2_32.lib winhttp.lib bcrypt.lib crypt32.lib advapi32.lib user32.lib gdi32.lib
game
game ROOM_ID
```

- A room starts as `State::Joining` and gets its ticket and connection by itself. Call `poll` every frame: the room drops a player it has not heard from for 10 seconds.
- `send` is reliable and in order. Use it for chat, hits and scores. A payload can be up to 16,352 bytes.
- `send_input` may arrive late, out of order or not at all. Use it for movement and other fast updates. A payload can be up to 1,100 bytes. Read inputs with `next_input`.
- Nothing waits on the network, except one address lookup when the ticket arrives.

To see who is in the room, ask and then read the answer in the frame loop, after the `next` loop:

```cpp
room.list_players();  // Once, for example when the player opens the scoreboard.

std::vector<chomu::PlayerInfo> players;
if (room.next_players(players)) {  // True once. Empty if no answer came.
  for (const chomu::PlayerInfo& info : players) {
    std::printf("%" PRIu64 " %s %u ms\n", info.id, info.name.c_str(), info.ping);
  }
}
```

The asking player is last in the list. `ping` is that player's round trip to the Chomu server, not the delay between two players.

[`src/client.hpp`](src/client.hpp) describes each call, and [`src/messages.hpp`](src/messages.hpp) has the messages and the limits.

### 4. List public rooms

A room is unlisted unless it has `max_players`. A public room is in the room list, and `match_room` finds it.

A player or room name is up to 24 letters, digits, spaces and `!?:;',.-`. Chomu refuses any other name with HTTP 422.

```cpp
chomu::RoomOptions options;
options.max_players = 4;
options.room_name = "Alpha";
options.player_name = "Ann";
chomu::Room room = client.create_room(options);

chomu::RoomList list = client.list_rooms();
// Once every frame, until it returns true:
if (list.poll()) {
  for (const chomu::RoomInfo& info : list.rooms()) {
    std::printf("%s %s %u/%u\n", info.id.c_str(), info.name.c_str(), info.players, info.max_players);
  }
  // For the next page: client.list_rooms(list.cursor()). The cursor is empty on the last page.
}

chomu::Room quick = client.match_room("Bo");  // Joins a public room that has space.
```

### 5. Save the player token

The first call gets the player a token from the Chomu API. Save it, and the player is the same player in the next run. The SDK writes no file itself, because each platform has its own way to save.

```cpp
settings.player_token = saved_token;  // Empty the first time.
chomu::Client client(settings);
// After a room has joined:
saved_token = client.player_token();
```

### 6. Handle the outcomes

When `poll` returns more than `State::Joined`, the room is over. `message()` is a sentence to show to the player, and `failure()` is a text for a log.

| `state()` | `close_code()` | What happened |
| --- | --- | --- |
| `Closed` | `Left` | The player left with `close()`. |
| `Closed` | `Full` | The room is full. Offer another room. |
| `Closed` | `RoomUnavailable` | The room has ended, or the code leads to no open room. Go back to the room list. |
| `Closed` | `NoSeat` | The game has as many players online as its plan allows. Try again later. |
| `Closed` | `Replaced` | The same player joined this room from another connection. |
| `Closed` | `Kicked` | The player was removed from the room. |
| `NoRoom` | | `match_room` found no public room with space. Create one. |
| `Failed`, `WrongCertificate` | | Anything else, such as no network. `room = room.reconnect();` joins the same room again as the same player. |

## Try the example

[`example/echo.cpp`](example/echo.cpp) sends back what other players send. Build it like `game.cpp` above, with `example/echo.cpp` in place of `game.cpp` and `-o echo`. Then:

```sh
./echo pk_your_project_key
./echo pk_your_project_key ROOM_ID
```

The first one creates a room and prints its ID. The second one joins it.

## Test

```sh
for test in json messages webtransport; do
  clang++ -std=c++17 -I "$NGTCP2/include" "test/${test}_test.cpp" "src/$test.cpp" -o "/tmp/chomu_$test" && "/tmp/chomu_$test"
done
clang++ -std=c++17 -I "$NGTCP2/include" test/client_test.cpp src/client.cpp src/api.cpp src/json.cpp src/messages.cpp \
  -o /tmp/chomu_client && /tmp/chomu_client
```

[`.github/workflows/test.yml`](.github/workflows/test.yml) runs these tests on macOS and on Windows. [`test/live.cpp`](test/live.cpp) is a live test with three players in one room.

## License

[Apache 2.0](LICENSE)
