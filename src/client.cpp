#include "client.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "api.hpp"
#include "connection.hpp"

namespace chomu {
namespace {

constexpr std::string_view kInvalid = "Invalid response from Chomu.";
constexpr std::string_view kNoConnection = "Could not connect to the room.";

/// Adds a member to the inside of a JSON object. `value` is JSON too.
void add(std::string& fields, std::string_view name, const std::string& value) {
  if (!fields.empty()) fields += ',';
  fields += json_string(name) + ':' + value;
}

void add_name(std::string& fields, std::string_view name, const std::string& value) {
  if (!value.empty()) add(fields, name, json_string(value));
}

/// A whole number that fits 32 bits. False for any other JSON.
bool read_count(const Json* value, uint32_t& count) {
  if (!value || value->kind != Json::Kind::Number || !(value->number >= 0 && value->number <= UINT32_MAX) ||
      value->number != std::floor(value->number)) {
    return false;
  }
  count = static_cast<uint32_t>(value->number);
  return true;
}

/// A player ID: the API writes these 64 bits as text, because a JSON number
/// cannot hold them all.
bool read_player(const std::string* text, uint64_t& player) {
  if (!text || text->empty() || text->size() > 20) return false;
  player = 0;
  for (char digit : *text) {
    uint64_t value = static_cast<uint64_t>(digit - '0');
    if (digit < '0' || digit > '9' || player > (UINT64_MAX - value) / 10) return false;
    player = player * 10 + value;
  }
  return true;
}

/// Reads the answer to a ticket request. If a part is missing or wrong, it
/// returns false and changes nothing.
bool read_ticket(const Json& answer, Grant& grant, std::string& id, std::string& code, uint64_t& player) {
  const std::string *url = answer.find_string("url"), *ticket = answer.find_string("ticket"),
                    *certificate = answer.find_string("leaf_sha256"), *session = answer.find_string("session");
  uint64_t number = 0;
  if (!url || !ticket || !certificate || !session || session->empty() ||
      !read_player(answer.find_string("player"), number)) {
    return false;
  }
  std::optional<Bytes> ticket_bytes = decode_base64(*ticket), hash = decode_hex(*certificate);
  if (!ticket_bytes || ticket_bytes->empty() || !hash || hash->size() != grant.certificate.size()) return false;
  grant.url = *url;
  grant.ticket = std::move(*ticket_bytes);
  std::copy(hash->begin(), hash->end(), grant.certificate.begin());
  id = *session;
  // A room can be without a code, and so is every room of an older API.
  const std::string* friends = answer.find_string("code");
  code = friends ? *friends : std::string();
  player = number;
  return true;
}

/// What to tell a player whose room ended without the player leaving.
std::string_view end_message(bool joined, State state, Close code) {
  if (state == State::Closed) {
    switch (code) {
      case Close::Full:
        return "This room is full. Create or join another room.";
      case Close::RoomUnavailable:
        return "This room is unavailable. Create or join another room.";
      case Close::NoSeat:
        return "This game is full. Try again later.";
      case Close::Kicked:
        return "You were removed from the room.";
      case Close::Replaced:
        return "You joined this room again from another window or device.";
      default:
        break;
    }
  }
  if (joined) return "The connection to the room was lost. Try joining again.";
  return state == State::Closed ? "Could not join the room." : kNoConnection;
}

/// The ticket request of `match_room`. `excluded` is a room not to match again.
std::string match_fields(const std::string& player_name, const std::string& excluded) {
  std::string fields;
  add(fields, "match", "true");
  add_name(fields, "player_name", player_name);
  add_name(fields, "exclude_session", excluded);
  return fields;
}

}  // namespace

Room::Room() = default;
Room::Room(Room&&) noexcept = default;
Room& Room::operator=(Room&&) noexcept = default;
Room::~Room() = default;

void Room::request_ticket(const std::string& fields, std::vector<std::string> headers) {
  ticket_ = std::make_unique<Call>(api_, "ticket", '{' + fields + '}', std::move(headers));
}

State Room::poll() {
  if (state_ > State::Joined) return state_;
  for (auto& old : old_) old->poll();
  if (connection_) {
    connection_->poll();
    follow();
  } else if (ticket_ && ticket_->poll()) {
    connect();
  }
  return state_;
}

/// Starts to connect with the ticket, or ends if the API gave none.
void Room::connect() {
  Answer answer = ticket_->answer();
  ticket_.reset();
  if (answer.room_unavailable) close_code_ = Close::RoomUnavailable;
  if (!answer.failure.empty()) {
    return end(answer.room_unavailable ? State::Closed : State::Failed, answer.failure, answer.message);
  }
  if (answer.status == 204 && match_) return end(State::NoRoom, "no public room has space", {});
  Grant grant;
  if (!read_ticket(answer.body, grant, id_, code_, player_)) return end(State::Failed, kInvalid, kInvalid);
  connection_ = std::make_unique<Connection>(grant);
}

/// Takes over where the connection is.
void Room::follow() {
  State now = connection_->state();
  if (now <= State::Joined) {
    state_ = now;
    if (now == State::Joined) old_.clear();
    return;
  }
  bool joined = state_ == State::Joined;
  Close code = connection_->close_code();
  bool refused = !joined && now == State::Closed && (code == Close::Full || code == Close::RoomUnavailable);
  if (refused && match_) {
    // The matched room filled up or ended first. One other room gets a try.
    connection_.reset();
    if (matched_twice_) return end(State::NoRoom, "no public room has space", {});
    matched_twice_ = true;
    return request_ticket(match_fields(player_name_, id_));
  }
  close_code_ = code;
  std::string failure = connection_->failure();
  if (failure.empty() && now == State::Closed) {
    failure = "the join was refused with close code " + std::to_string(static_cast<uint32_t>(code));
  }
  end(now, failure, end_message(joined, now, code));
}

void Room::end(State state, std::string_view failure, std::string_view message) {
  state_ = state;
  failure_ = failure;
  message_ = message;
  old_.clear();
}

bool Room::next(Message& message) {
  if (!connection_) return false;
  bool read = connection_->next(message);
  // A player list is not for the game. Its kind is the ninth byte.
  while (read && message.channel == kPresence && message.payload.size > 8 &&
         message.payload.data[8] == static_cast<uint8_t>(PresenceKind::Listed)) {
    for (Presence& record : decode_presence(message.payload)) {
      if (owed_) listed_.push_back({record.player, std::move(record.name), record.ping});
    }
    // The server lists this player last, which ends an answer.
    if (!listed_.empty() && listed_.back().id == player_) {
      if (--owed_ == 0 && listing_) players_ = std::move(listed_);
      listed_.clear();
    }
    read = connection_->next(message);
  }
  // A message that breaks the protocol ends the connection.
  if (!read && state_ == State::Joined) follow();
  return read;
}

bool Room::send(uint8_t channel, ByteView payload) {
  return connection_ && channel != kPresence && connection_->send(channel, payload);
}

bool Room::list_players() {
  if (state_ != State::Joined || !connection_) return false;
  if (!listing_ && connection_->send(kPresence, {})) {
    listing_ = true;
    listing_ends_ = now() + 5'000'000'000;
    owed_++;
  }
  return listing_;
}

bool Room::next_players(std::vector<PlayerInfo>& players) {
  if (!listing_) return false;
  if (!players_ && state_ == State::Joined && now() < listing_ends_) return false;
  players.clear();
  if (players_) players = std::move(*players_);
  players_.reset();
  listing_ = false;
  return true;
}

bool Room::next_input(Input& input) { return connection_ && connection_->next_input(input); }

bool Room::send_input(uint32_t sequence, ByteView payload) {
  return connection_ && connection_->send_input(sequence, payload);
}

void Room::close() {
  if (state_ > State::Joined) return;
  ticket_.reset();
  if (connection_) connection_->close();
  end(State::Closed, {}, {});
}

Room Room::join(std::shared_ptr<Api> api, const std::string& id, const std::string& player_name) {
  Room room;
  if (id.empty() || !api) {
    room.end(State::Failed, "a room ID is required", kNoConnection);
    return room;
  }
  std::string fields;
  add_name(fields, "session", id);
  add_name(fields, "player_name", player_name);
  room.api_ = std::move(api);
  room.id_ = id;
  room.player_name_ = player_name;
  room.request_ticket(fields);
  return room;
}

Room Room::reconnect() {
  Room room = join(api_, id_, player_name_);
  if (room.state_ == State::Joining && state_ <= State::Joined) {
    // The new connection takes this one's place in the room. Until then this
    // one stays, so that a player who is alone does not end the room. If this
    // one is itself on its way, those it would have replaced stay too.
    ticket_.reset();
    room.old_ = std::move(old_);
    if (connection_) room.old_.push_back(std::move(connection_));
    end(State::Closed, {}, {});
  }
  return room;
}

RoomList::RoomList() = default;
RoomList::RoomList(RoomList&&) noexcept = default;
RoomList& RoomList::operator=(RoomList&&) noexcept = default;
RoomList::~RoomList() = default;

bool RoomList::poll() {
  if (!call_) return true;
  if (!call_->poll()) return false;
  Answer answer = call_->answer();
  call_.reset();
  failure_ = answer.failure;
  message_ = answer.message;
  if (!failure_.empty()) return true;

  const Json* rooms = answer.body.find("rooms");
  bool valid = rooms && rooms->kind == Json::Kind::Array;
  for (size_t i = 0; valid && i < rooms->items.size(); i++) {
    const Json& room = rooms->items[i];
    const std::string *id = room.find_string("id"), *name = room.find_string("name");
    RoomInfo info;
    valid = id && read_count(room.find("players"), info.players) && read_count(room.find("max_players"), info.max_players);
    if (!valid) break;
    info.id = *id;
    if (name) info.name = *name;
    rooms_.push_back(std::move(info));
  }
  if (!valid) {
    rooms_.clear();
    failure_ = message_ = kInvalid;
  } else if (const std::string* cursor = answer.body.find_string("cursor")) {
    cursor_ = *cursor;
  }
  return true;
}

Client::Client(const Settings& settings)
    : api_(std::make_shared<Api>(settings.api_url, settings.project_key, settings.player_token)) {}

const std::string& Client::player_token() const { return api_->player_token(); }

Room Client::create_room(const RoomOptions& options) {
  Room room;
  if (options.max_players == 0 && !options.room_name.empty()) {
    room.end(State::Failed, "only a public room, created with max_players, may have a room name", kNoConnection);
    return room;
  }
  std::string fields;
  if (options.max_players > 0) add(fields, "max_players", std::to_string(options.max_players));
  add_name(fields, "room_name", options.room_name);
  add_name(fields, "player_name", options.player_name);
  // The Chomu API uses the zone to create the room near the player.
  std::vector<std::string> headers;
  if (std::string zone = time_zone(); !zone.empty()) headers.push_back("X-Chomu-Time-Zone: " + zone);
  room.api_ = api_;
  room.player_name_ = options.player_name;
  room.request_ticket(fields, std::move(headers));
  return room;
}

Room Client::join_room(const std::string& id, const std::string& player_name) {
  return Room::join(api_, id, player_name);
}

Room Client::match_room(const std::string& player_name) {
  Room room;
  room.api_ = api_;
  room.player_name_ = player_name;
  room.match_ = true;
  room.request_ticket(match_fields(player_name, {}));
  return room;
}

RoomList Client::list_rooms(const std::string& cursor) {
  RoomList list;
  std::string fields;
  add_name(fields, "cursor", cursor);
  list.call_ = std::make_unique<Call>(api_, "rooms", '{' + fields + '}');
  return list;
}

}  // namespace chomu
