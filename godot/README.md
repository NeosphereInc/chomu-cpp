# Chomu for Godot

An add-on for Godot 4.3 and later, built on the C++ SDK in `../src`. A `Chomu` node holds your project key, lists rooms, and creates and joins them. Each room is a `ChomuRoom` with signals. The add-on gets the player token, the tickets and the connections by itself. It runs on Macs and on 64-bit Windows.

## Install

Unzip the [download](https://github.com/NeosphereInc/chomu-cpp/releases/latest/download/chomu-godot.zip) into your game's folder and open the game in Godot. To build the add-on yourself, see the next section.

## Build

You need Godot, clang, and static libraries of ngtcp2 (with its OpenSSL part) and OpenSSL. `build.sh` looks for them where Homebrew puts `libngtcp2` and `openssl@4`. libcurl comes with macOS.

```sh
GODOT=/path/to/Godot godot/build.sh path/to/game/addons/chomu
/path/to/Godot --headless --path path/to/game --import
```

The first `--import` after you add the add-on can print errors about `Chomu`. A second one is clean.

The library needs nothing else at run time. It runs on Macs with the processor and the macOS version of the Mac that built it, and on later versions.

`release-mac.sh` makes the ready-made download instead: a zip with `addons/chomu` for Apple silicon and Intel, macOS 11 and later. It builds ngtcp2 and OpenSSL from their source archives, so it needs nothing from Homebrew.

On Windows, `release-windows.ps1` does the same with Visual Studio 2022, for 64-bit Windows 10 and 11. The top of the script says what it needs. Unzip its zip into the game's folder.

```bat
powershell -File godot\release-windows.ps1 ngtcp2-1.27.0.tar.xz openssl-4.1.1.tar.gz -Godot C:\path\to\Godot.exe -Zip chomu-godot-windows.zip
```

The built library contains ngtcp2 (MIT license) and OpenSSL (Apache 2.0 license). A game that ships it must include their notices.

## Use

Add a `Chomu` node to a scene and set its **Project Key** in the inspector. The key comes from the [home page](https://chomu.ai/home/). This script, on the node's parent, joins the first public room, or creates one:

```gdscript
extends Node

@onready var chomu: Chomu = $Chomu
var room: ChomuRoom

func _ready() -> void:
	var page: Dictionary = await chomu.list_rooms()
	if page.error != "":
		print(page.error)
		return
	if page.rooms.is_empty():
		room = chomu.create_room(2, "Alpha")
	else:
		room = chomu.join_room(page.rooms[0].id)
	room.joined.connect(_on_joined)
	room.player_joined.connect(_on_player_joined)
	room.event_received.connect(_on_event_received)
	room.closed.connect(_on_closed)

func _on_joined() -> void:
	print("Joined room ", room.get_id())
	room.send(1, "Hello!".to_utf8_buffer())

func _on_player_joined(player: int, player_name: String) -> void:
	print("Player ", String.num_uint64(player), " joined ", player_name)

func _on_event_received(player: int, channel: int, payload: PackedByteArray) -> void:
	print("Player ", String.num_uint64(player), " says ", payload.get_string_from_utf8(), " on channel ", channel)

func _on_closed(failure: String) -> void:
	print(room.get_message())  # For the player.
	print("Closed: state ", room.get_state(), ", code ", room.get_close_code(), " ", failure)  # For a log.
```

The node polls its rooms on every frame, also while the game is paused. A game never polls. Every signal is emitted from the node's `_process`. In the editor the node does nothing.

A handler that is a lambda and uses `room` keeps the room alive. Use methods, as above, if dropping the last reference should leave the room.

## The Chomu node

Set the properties in the inspector or from code, before the first call.

| Property | |
| --- | --- |
| `project_key` | The game's public project key. |
| `remember_player` | Turn it on for a release. The node then saves the player token as plain text in `user://chomu_players.cfg`, and the player is the same one in the next run. It is off by default, because two copies of a game on one computer would otherwise be the same player, and the second would replace the first. That gets in the way while you test. |
| `player_token` | Leave it alone if `remember_player` is on. Otherwise it is empty for a new player: read it after a room has joined, save it yourself, and set it in the next run to be the same player again. A token that you set wins over the saved one. |
| `api_url` | Leave it empty. |

| Method | |
| --- | --- |
| `create_room(max_players := 0, room_name := "", player_name := "") -> ChomuRoom` | Creates a room and joins it. With `max_players` above 0 the room is public: it is in the room list, and `match_room` finds it. Only a public room may have a `room_name`. |
| `join_room(room_id, player_name := "") -> ChomuRoom` | Joins the room with this ID or code, as the player typed it: in a code, capitals, spaces and dashes don't matter. A code that leads to no open room closes with code 6. An address that tries many wrong codes has to wait a minute: a join by code then fails with HTTP 429. |
| `match_room(player_name := "") -> ChomuRoom` | Joins a public room that has space. Without one, the room closes with state 5. |
| `list_rooms(cursor := "")` | Use it with `await`. It gives a Dictionary: `rooms` is an Array of Dictionaries with `id`, `name`, `players` and `max_players`, fullest room first. `cursor` is what the next call takes for the next page, and is empty on the last page. `error` is empty, or a sentence for the player. |

A player or room name is up to 24 letters, digits, spaces and `!?:;',.-`. Chomu refuses any other name with HTTP 422.

Each of the first three returns its room at once, in state 0. Connect the signals then: nothing is emitted before the next frame.

`list_rooms` returns the node's `rooms_listed(page)` signal. A second call while one is running gets the same page, whatever its cursor. If the node is freed first, the `await` never returns. If only the object that awaits is freed, nothing happens to the others.

Freeing the node leaves its rooms. Never call `free()` on the node from a handler. Use `queue_free()`.

## ChomuRoom

A game gets a `ChomuRoom` from the node and cannot create one. Dropping the last reference leaves the room.

| Method | |
| --- | --- |
| `send(channel, payload) -> bool` | An event for the other players: reliable, in order. Channels are 0 to 254, and the payload is up to 16,352 bytes. |
| `send_input(sequence, payload) -> bool` | An input for the other players. It may arrive late, twice or not at all. The payload is up to 1,100 bytes. |
| `leave()` | Leaves at once. Events not sent yet are lost. `closed` is emitted on the next frame. |
| `reconnect() -> bool` | Joins the same room again as the same player, on this object, so its signal connections stay. `joined` and `player_joined` are emitted again, and nothing more comes from the old connection. A connection that is still open stays until the new one has taken its place. The `closed` handler is the usual place to call it. False if the room has no ID yet or the node is freed. |
| `list_players()` | Use it with `await`. It gives an Array with a Dictionary for each player in the room: `id`, `name` and `ping`, the asking player last. `ping` is that player's round trip to the Chomu server in milliseconds, not the delay between two players. The Array is empty if the room is over or no answer came within 5 seconds. |
| `get_id() -> String` | The room's ID, to share with other players, when `joined` is emitted. Before that it is what `join_room` was given, or empty. |
| `get_code() -> String` | The room's code for friends, such as `K7R 4MX`: six characters that are easy to read out and work while the room is open. Show it in two groups of three. Empty before `joined`, and in the rare case that the room has no code. `get_id()` always works. |
| `get_player() -> int` | This player's ID, as in the signals. |
| `get_state() -> int` | 0 joining, 1 joined, 2 closed, 3 the Chomu server has the wrong certificate, 4 failed, 5 `match_room` found no room. |
| `get_close_code() -> int` | Why the state is 2: 0 the player left, 5 the room is full, 6 the room has ended, 7 removed from the room, 9 the same player joined again from another connection, 10 the game is full. `Close` in `../src/messages.hpp` has them all. |
| `get_message() -> String` | A sentence for the player about an end the player did not choose. Empty after `leave()` and for state 5. |

| Signal | |
| --- | --- |
| `joined()` | |
| `closed(failure)` | The room is over, for the reason in `get_state`, `get_close_code` and `get_message`. `failure` is a text for a log. |
| `player_joined(player, name)` | Also for each player who was there before you, in the order they joined. |
| `player_left(player, code)` | |
| `event_received(player, channel, payload)` | |
| `input_received(player, sequence, payload)` | Keep the highest sequence of each player to skip late ones. Forget it when that player joins. |

`list_players` returns the room's `players_listed(players)` signal. Two awaits at the same time get the same answer. An await also ends, with an empty Array, when the player leaves and on `reconnect`.

After the node is freed, a room emits nothing more, and calls on it are safe: `send` and `reconnect` return false. An `await room.list_players()` that is still open when the node is freed, or starts later, never returns.

A player's id is an unsigned 64-bit number, and Godot's integers are signed. The id keeps its 64 bits, so ids are exact, distinct and safe as dictionary keys. An id from 2^63 up prints as a negative number. `String.num_uint64(player)` gives the usual form.

A script that names `Chomu` or `ChomuRoom` does not load where the add-on is missing, such as in a web export. If the game has to run there, hold the node in an untyped variable and create it with `ClassDB.instantiate(&"Chomu")`, after `ClassDB.class_exists(&"Chomu")`.
