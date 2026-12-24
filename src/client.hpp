// The Chomu C++ SDK. A game includes this file, creates one `Client` with its
// project key, and gets rooms from it.
//
// Everything runs on one thread, and only inside these calls. Nothing waits on
// the network, except one address lookup that `Room::poll` describes.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "messages.hpp"

namespace chomu {

class Api;
class Call;
class Connection;

struct Settings {
  /// The game's public project key, from https://chomu.ai/home/.
  std::string project_key;
  /// A token that `Client::player_token` gave in an earlier run, to be the
  /// same player again. Empty for a new player.
  std::string player_token;
  std::string api_url = "https://api.chomu.ai";
};

struct RoomOptions {
  /// Above 0, the room is public: it is in the room list, and `match_room`
  /// finds it. At 0 the room is unlisted, and players join by its ID.
  uint32_t max_players = 0;
  /// Shown in the room list. Only a public room may have one.
  std::string room_name;
  /// Shown to the other players when this one joins.
  std::string player_name;
};

/// A player in the answer to `Room::list_players`.
struct PlayerInfo {
  uint64_t id = 0;
  /// Empty if the player has no name.
  std::string name;
  /// The player's round trip to the Chomu server in milliseconds. It is not
  /// the delay between two players.
  uint32_t ping = 0;
};

/// One player's place in a room. It gets a ticket and connects by itself, so
/// it starts in `State::Joining`. Call `poll` every frame. Destroying it
/// leaves the room.
class Room {
 public:
  Room(Room&&) noexcept;
  Room& operator=(Room&&) noexcept;
  ~Room();

  /// Receives and sends what is due. Call it every frame: the room drops a
  /// player it has not heard from for 10 seconds. It does not wait, except
  /// once: the poll that receives the ticket looks up the address of the Chomu
  /// server, which can wait on the network.
  State poll();

  /// Reads one message that `poll` received. Call it until it returns false.
  /// The payload is valid until the next `poll`. On channel `kPresence` it is
  /// for `decode_presence`, and on any other for `decode_relayed`.
  bool next(Message& message);

  /// Queues an event, reliable and in order, for the next `poll`. False if the
  /// player is not in the room, the channel is `kPresence`, or the payload is
  /// longer than `kMaxEvent`.
  bool send(uint8_t channel, ByteView payload);

  /// Reads one input that `poll` received, late and repeated ones too. Call it
  /// until it returns false. The payload is valid until the next `poll`, which
  /// keeps at most 256 inputs and drops the oldest.
  bool next_input(Input& input);

  /// Queues an input for the next `poll`. It may arrive late, out of order or
  /// not at all. At most 8 wait, and the oldest is dropped. False if the player
  /// is not in the room, or the payload is longer than `kMaxInput`.
  bool send_input(uint32_t sequence, ByteView payload);

  /// Leaves the room at once, without waiting for queued events to arrive.
  void close();

  /// Asks the Chomu server who is in the room. False if the player is not in
  /// the room. A call while one is running asks nothing more and returns true.
  bool list_players();

  /// True once for each `list_players`, when its answer is here: everyone in
  /// the room, this player last. `next` receives the answer, so call both
  /// every frame. The list is empty if no answer came within 5 seconds or the
  /// room ended first.
  bool next_players(std::vector<PlayerInfo>& players);

  /// A new room that joins this room again, as the same player with the same
  /// name: `room = room.reconnect();`. This room is then over. If its
  /// connection is still open, the new room keeps it until its own has taken
  /// its place, so a player who is alone does not end the room. If the room
  /// has ended meanwhile, the new room ends as `State::Closed` with
  /// `Close::RoomUnavailable`. Without an ID yet, it ends as `State::Failed`
  /// and this room goes on.
  Room reconnect();

  State state() const { return state_; }
  /// Why the room is `State::Closed`. `Close::Full` and
  /// `Close::RoomUnavailable` are the usual refusals of a join.
  Close close_code() const { return close_code_; }
  /// What went wrong, for a log.
  const char* failure() const { return failure_.c_str(); }
  /// A sentence that a game can show to its player, for every end that the
  /// player did not choose. Empty while all is well, after the player left,
  /// and for `State::NoRoom`.
  const char* message() const { return message_.c_str(); }

  /// The room's ID, to share with other players, once the ticket is here,
  /// which is before `State::Joined`. Until then, and if no ticket comes, it
  /// is what `join_room` or `reconnect` started with, or empty.
  const std::string& id() const { return id_; }
  /// The room's code for friends: six characters that are easy to read out,
  /// and that work while the room is open. Empty until the ticket is here,
  /// and in the rare case that the room has no code. `id` always works.
  const std::string& code() const { return code_; }
  /// This player's ID in the room. 0 until the ticket is here.
  uint64_t player() const { return player_; }

 private:
  friend class Client;

  Room();
  static Room join(std::shared_ptr<Api> api, const std::string& id, const std::string& player_name);
  void request_ticket(const std::string& fields, std::vector<std::string> headers = {});
  void connect();
  void follow();
  void end(State state, std::string_view failure, std::string_view message);

  State state_ = State::Joining;
  Close close_code_ = Close::Left;
  std::string failure_, message_;
  std::string id_, code_;
  uint64_t player_ = 0;

  std::shared_ptr<Api> api_;
  /// The ticket request, until its answer is here. Then the connection.
  std::unique_ptr<Call> ticket_;
  std::unique_ptr<Connection> connection_;
  /// After `reconnect`: the connections this one replaces, until it has.
  std::vector<std::unique_ptr<Connection>> old_;
  std::string player_name_;
  /// For `match_room`: whether it is one, and whether it has tried a second
  /// room.
  bool match_ = false, matched_twice_ = false;

  /// Whether a `list_players` call is running, and when it gives up.
  bool listing_ = false;
  uint64_t listing_ends_ = 0;
  /// The requests not yet answered. A late answer to a call that gave up is
  /// then never taken for the next call's.
  uint32_t owed_ = 0;
  /// The records of the answer so far, and the whole answer once it is here.
  std::vector<PlayerInfo> listed_;
  std::optional<std::vector<PlayerInfo>> players_;
};

struct RoomInfo {
  std::string id;
  /// Empty if the room has no name.
  std::string name;
  uint32_t players = 0;
  uint32_t max_players = 0;
};

/// One page of the game's public rooms that have space, fullest first.
class RoomList {
 public:
  RoomList(RoomList&&) noexcept;
  RoomList& operator=(RoomList&&) noexcept;
  ~RoomList();

  /// Sends and receives what is due, without waiting. Call it every frame
  /// until it returns true. Then the page or a failure is here.
  bool poll();

  const std::vector<RoomInfo>& rooms() const { return rooms_; }
  /// What `Client::list_rooms` takes for the next page. Empty on the last page.
  const std::string& cursor() const { return cursor_; }
  /// Both are empty if the page arrived. See `Room::failure` and
  /// `Room::message`.
  const char* failure() const { return failure_.c_str(); }
  const char* message() const { return message_.c_str(); }

 private:
  friend class Client;

  RoomList();

  std::unique_ptr<Call> call_;
  std::vector<RoomInfo> rooms_;
  std::string cursor_, failure_, message_;
};

/// One game's player. The first call that needs it gets a new player token
/// from the Chomu API, unless the settings have a saved one.
class Client {
 public:
  explicit Client(const Settings& settings);

  /// Save this, and pass it in the settings of the next run to be the same
  /// player again. It is empty until the first room or list has an answer, and
  /// it changes if the Chomu API replaces a token that expired. The SDK writes
  /// no file itself.
  const std::string& player_token() const;

  /// Creates a room and joins it. Share the room's `id` with other players.
  Room create_room(const RoomOptions& options = {});

  /// Joins the room with this ID or code, as the player typed it: in a code,
  /// capitals, spaces and dashes don't matter. A full room ends as
  /// `State::Closed` with `Close::Full`. A room that has ended, or a code that
  /// leads to no open room, ends with `Close::RoomUnavailable`.
  Room join_room(const std::string& id, const std::string& player_name = {});

  /// Joins a public room that has space. If that room fills up or ends first,
  /// it tries one other room. With no such room it ends as `State::NoRoom`.
  Room match_room(const std::string& player_name = {});

  /// Asks for a page of the room list: the first one, or the one after the
  /// page that gave `cursor`.
  RoomList list_rooms(const std::string& cursor = {});

 private:
  std::shared_ptr<Api> api_;
};

}  // namespace chomu
