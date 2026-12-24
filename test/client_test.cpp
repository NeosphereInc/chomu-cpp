// The client's rules, with the network replaced by fake_network.hpp.
#include "test.hpp"

#include "../src/client.hpp"
#include "../src/json.hpp"
#include "fake_network.hpp"

using namespace chomu;

namespace {

const std::string kApi = "https://api.example";
const std::string kHash = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

std::string ticket(const std::string& session, const std::string& certificate = '"' + kHash + '"') {
  return R"({"ticket":"AQID","url":"https://room.example:4433","cert_sha256":null,"leaf_sha256":)" + certificate +
         R"(,"session":")" + session + R"(","player":"18446744073709551615","expires":1})";
}

std::string detail(const std::string& text) { return "{\"detail\":" + json_string(text) + "}"; }

/// A client whose requests and connections are the only ones in the lists.
Client client(const std::string& saved_token = {}, const std::string& key = "pk_test") {
  fake::requests.clear();
  fake::links.clear();
  return Client({key, saved_token, kApi});
}

fake::Request& request(size_t index) {
  assert(index < fake::requests.size());
  return *fake::requests[index];
}

/// Answers the request for a new player token, which must be request `index`.
void give_token(size_t index, const std::string& token) {
  assert(request(index).url == kApi + "/chomu/player" && request(index).body == R"({"project_key":"pk_test"})");
  request(index).respond(201, "{\"token\":\"" + token + "\"}");
}

/// A room whose ticket request, with a saved token, ended this way.
Room refused(Client& game, int status, const std::string& answer) {
  Room room = game.join_room("room-a");
  fake::requests.back()->respond(status, answer);
  room.poll();
  return room;
}

void calls_at_the_same_time_share_one_new_player() {
  Client game = client();
  Room one = game.create_room(), two = game.join_room("room-a");
  RoomList list = game.list_rooms();
  assert(fake::requests.size() == 1 && game.player_token().empty());
  assert(one.poll() == State::Joining && two.poll() == State::Joining && !list.poll() && fake::requests.size() == 1);
  give_token(0, "token-1");
  assert(one.poll() == State::Joining && two.poll() == State::Joining && !list.poll());
  assert(fake::requests.size() == 4 && game.player_token() == "token-1" && request(0).dropped);
  for (size_t i = 1; i < 4; i++) {
    assert(request(i).has("authorization: Bearer token-1") && request(i).has("product: chomu") &&
           request(i).has("content-type: application/json"));
  }
  assert(request(1).url == kApi + "/chomu/ticket" && request(1).body == "{}");
  assert(request(2).body == R"({"session":"room-a"})" && request(3).url == kApi + "/chomu/rooms" && request(3).body == "{}");
  // The token goes in a header only.
  for (const auto& sent : fake::requests) assert(sent->url.find("token-1") == sent->url.npos);
}

void a_saved_token_is_reused() {
  Client game = client("saved");
  assert(game.player_token() == "saved");
  Room room = game.create_room({4, "Alpha \"1\"", "Ann"});
  assert(fake::requests.size() == 1 && request(0).has("authorization: Bearer saved"));
  assert(request(0).body == R"({"max_players":4,"room_name":"Alpha \"1\"","player_name":"Ann"})");
  // Only a create says where the player is.
  assert(request(0).has("X-Chomu-Time-Zone: Test/Zone"));
  Room joined = game.join_room("room-a", "Bo"), matched = game.match_room("Cy");
  assert(request(1).body == R"({"session":"room-a","player_name":"Bo"})" && request(1).headers.size() == 3);
  assert(request(2).body == R"({"match":true,"player_name":"Cy"})" && request(2).headers.size() == 3);
  // A saved token that could not be a header line is not used.
  Client other = client("two\r\nlines");
  assert(other.player_token().empty());
  assert(client(std::string(4097, 't')).player_token().empty() && client(std::string(4096, 't')).player_token().size() == 4096);
}

void a_refused_token_is_replaced_once() {
  Client game = client("old");
  Room one = game.create_room(), two = game.create_room();
  request(0).respond(401, detail("unauthorized"));
  request(1).respond(401, detail("unauthorized"));
  assert(one.poll() == State::Joining && two.poll() == State::Joining);
  // Both calls wait for the same new player token.
  assert(fake::requests.size() == 3 && request(2).url == kApi + "/chomu/player" && game.player_token().empty());
  give_token(2, "new");
  assert(one.poll() == State::Joining && two.poll() == State::Joining && fake::requests.size() == 5);
  assert(request(3).has("authorization: Bearer new") && request(4).has("authorization: Bearer new"));
  assert(game.player_token() == "new");
  // A second refusal ends the call.
  request(3).respond(401, detail("unauthorized"));
  request(4).respond(200, ticket("room-a"));
  assert(one.poll() == State::Failed && one.failure() == std::string("Chomu request failed (HTTP 401)."));
  assert(one.message() == std::string(one.failure()) && fake::requests.size() == 5);
  assert(two.poll() == State::Joining && fake::links.size() == 1);

  // A call that still holds the old token after another call replaced it.
  Room late = game.create_room();
  assert(request(5).has("authorization: Bearer new"));
}

void a_call_with_the_old_token_takes_the_new_one() {
  Client game = client("old");
  Room one = game.create_room(), two = game.create_room();
  request(0).respond(401);
  one.poll();
  give_token(2, "new");
  one.poll();
  request(1).respond(401);
  two.poll();
  two.poll();
  // No second new player: the token had been replaced already.
  assert(fake::requests.size() == 5 && request(4).has("authorization: Bearer new") && game.player_token() == "new");
}

void a_failed_new_player_ends_every_waiting_call() {
  Client game = client();
  Room one = game.create_room();
  RoomList list = game.list_rooms();
  request(0).respond(429, detail("Too many new players. Try again later."));
  assert(one.poll() == State::Failed && one.message() == std::string("Too many new players. Try again later."));
  assert(one.failure() == std::string("Chomu request failed (HTTP 429)."));
  assert(list.poll() && list.message() == std::string("Too many new players. Try again later.") && list.rooms().empty());
  // The next call tries again.
  Room next = game.create_room();
  assert(fake::requests.size() == 2 && request(1).url == kApi + "/chomu/player");
  request(1).respond(201, R"({"token":""})");
  assert(next.poll() == State::Failed && next.message() == std::string("Invalid response from Chomu."));
  Room wrong_key = game.create_room();
  request(2).respond(404, detail("This game is unavailable. Check the game link or try again later."));
  assert(wrong_key.poll() == State::Failed &&
         wrong_key.message() == std::string("This game is unavailable. Check the game link or try again later."));

  Client no_key = client({}, "");
  Room room = no_key.create_room();
  assert(fake::requests.empty() && room.poll() == State::Failed && room.failure() == std::string("A project key is required."));
}

void a_refusal_becomes_an_outcome() {
  Client game = client("saved");
  Room ended = refused(game, 404, detail("This room is unavailable. Create or join another room."));
  assert(ended.state() == State::Closed && ended.close_code() == Close::RoomUnavailable);
  assert(ended.message() == std::string("This room is unavailable. Create or join another room."));
  assert(ended.failure() == std::string("Chomu request failed (HTTP 404)."));

  Room no_game = refused(game, 404, detail("This game is unavailable. Check the game link or try again later."));
  assert(no_game.state() == State::Failed &&
         no_game.message() == std::string("This game is unavailable. Check the game link or try again later."));
  assert(refused(game, 403, detail("This game is unavailable. Check the game link or try again later.")).message() ==
         std::string("This game is unavailable. Check the game link or try again later."));

  Room large = refused(game, 422, detail("A room in this game can have at most 12 players."));
  assert(large.state() == State::Failed && large.message() == std::string("A room in this game can have at most 12 players."));
  Room busy = refused(game, 503, detail("Unable to connect to this game. Try again later."));
  assert(busy.state() == State::Failed && busy.message() == std::string("Unable to connect to this game. Try again later."));
  assert(refused(game, 429, detail("Too many new players. Try again later.")).message() ==
         std::string("Too many new players. Try again later."));

  Room lost = refused(game, 0, "");
  assert(lost.state() == State::Failed && lost.message() == std::string("Could not reach Chomu.") &&
         lost.failure() == std::string("Could not reach Chomu: no route"));
  assert(refused(game, 200, "<html>").message() == std::string("Invalid response from Chomu."));
  assert(fake::links.empty());
}

void other_text_from_the_api_is_not_shown() {
  Client game = client("saved");
  const char* secret = "Traceback: db-7.internal refused";
  const std::pair<int, std::string> answers[] = {
      {500, detail(secret)},
      {503, detail(secret)},
      {403, detail("Only a Chomu account may own projects")},
      {422, detail("A room in this game can have at most 12 players. " + std::string(secret))},
      {422, detail("A room in this game can have at most  players.")},
      {422, R"({"detail":[{"msg":"Traceback"}]})"},
      {404, detail("This room is unavailable. Create or join another room. ")},
      {400, detail("This game is unavailable. Check the game link or try again later.")},
      {302, "Traceback"},
      {404, "Traceback"},
  };
  for (const auto& [status, answer] : answers) {
    Room room = refused(game, status, answer);
    std::string generic = "Chomu request failed (HTTP " + std::to_string(status) + ").";
    assert(room.state() == State::Failed && room.message() == generic && room.failure() == generic);
  }
  RoomList list = game.list_rooms();
  fake::requests.back()->respond(500, detail(secret));
  assert(list.poll() && list.message() == std::string("Chomu request failed (HTTP 500).") && list.rooms().empty());
}

void a_ticket_starts_one_connection() {
  Client game = client("saved");
  Room room = game.create_room();
  assert(room.id().empty() && room.player() == 0 && !room.send(1, {}));
  request(0).respond(200, ticket("room-a"));
  assert(room.poll() == State::Joining && fake::links.size() == 1 && request(0).dropped);
  const Grant& grant = fake::links[0]->grant;
  assert(grant.url == "https://room.example:4433" && grant.ticket == (Bytes{1, 2, 3}));
  for (size_t i = 0; i < grant.certificate.size(); i++) assert(grant.certificate[i] == i);
  assert(room.id() == "room-a" && room.player() == UINT64_MAX);
  fake::links[0]->state = State::Joined;
  assert(room.poll() == State::Joined && room.send(1, {}) && room.message() == std::string());

  // A moved room is the same room.
  Room moved = std::move(room);
  assert(moved.poll() == State::Joined && fake::links.size() == 1 && !fake::links[0]->dropped);
  fake::links[0]->state = State::Failed;
  assert(moved.poll() == State::Failed &&
         moved.message() == std::string("The connection to the room was lost. Try joining again."));

  Room left = game.create_room();
  left.close();
  assert(left.state() == State::Closed && left.close_code() == Close::Left && left.message() == std::string());
  assert(fake::requests.back()->dropped && left.poll() == State::Closed);
}

void an_answer_without_its_parts_is_invalid() {
  Client game = client("saved");
  const std::string answers[] = {
      ticket("room-a", "null"),
      ticket("room-a", "\"00\""),
      ticket("room-a", '"' + kHash + "00\""),
      ticket("room-a", '"' + std::string(64, 'g') + '"'),
      R"({"ticket":"AQID","url":"https://room.example","cert_sha256":")" + kHash + R"(","session":"room-a","player":"1"})",
      R"({"ticket":"AQI","url":"u","leaf_sha256":")" + kHash + R"(","session":"room-a","player":"1"})",
      R"({"ticket":"","url":"u","leaf_sha256":")" + kHash + R"(","session":"room-a","player":"1"})",
      R"({"ticket":"AQID","leaf_sha256":")" + kHash + R"(","session":"room-a","player":"1"})",
      R"({"ticket":"AQID","url":"u","leaf_sha256":")" + kHash + R"(","session":7,"player":"1"})",
      R"({"ticket":"AQID","url":"u","leaf_sha256":")" + kHash + R"(","session":"room-a","player":1})",
      R"({"ticket":"AQID","url":"u","leaf_sha256":")" + kHash + R"(","session":"room-a","player":"18446744073709551616"})",
      R"({"ticket":"AQID","url":"u","leaf_sha256":")" + kHash + R"(","session":"room-a","player":"-1"})",
      "[]",
      "null",
  };
  for (const std::string& answer : answers) {
    Room room = refused(game, 200, answer);
    assert(room.state() == State::Failed && room.message() == std::string("Invalid response from Chomu."));
  }
  assert(fake::links.empty());
}

void a_join_refusal_becomes_an_outcome() {
  struct Case {
    State state;
    Close code;
    State expected;
    const char* message;
  };
  const Case cases[] = {
      {State::Closed, Close::Full, State::Closed, "This room is full. Create or join another room."},
      {State::Closed, Close::RoomUnavailable, State::Closed, "This room is unavailable. Create or join another room."},
      {State::Closed, Close::NoSeat, State::Closed, "This game is full. Try again later."},
      {State::Closed, Close::Replayed, State::Closed, "Could not join the room."},
      {State::WrongCertificate, Close::Left, State::WrongCertificate, "Could not connect to the room."},
      {State::Failed, Close::Left, State::Failed, "Could not connect to the room."},
  };
  Client game = client("saved");
  for (const Case& expected : cases) {
    Room room = refused(game, 200, ticket("room-a"));
    fake::links.back()->state = expected.state;
    fake::links.back()->code = expected.code;
    assert(room.poll() == expected.expected && room.close_code() == expected.code);
    assert(room.message() == std::string(expected.message) && fake::requests.size() == fake::links.size());
    // A refusal says so in the log text.
    assert(expected.state != State::Closed || std::string(room.failure()).find("the join was refused") == 0);
  }
}

void an_end_after_the_join_has_a_sentence() {
  const char* lost = "The connection to the room was lost. Try joining again.";
  struct Case {
    State state;
    Close code;
    const char* message;
  };
  const Case cases[] = {
      {State::Closed, Close::Kicked, "You were removed from the room."},
      {State::Closed, Close::Replaced, "You joined this room again from another window or device."},
      {State::Closed, Close::RoomUnavailable, "This room is unavailable. Create or join another room."},
      {State::Closed, Close::Full, "This room is full. Create or join another room."},
      {State::Closed, Close::NoSeat, "This game is full. Try again later."},
      {State::Closed, Close::Slow, lost},
      {State::Closed, Close::Left, lost},
      {State::Failed, Close::Left, lost},
      {State::WrongCertificate, Close::Left, lost},
  };
  Client game = client("saved");
  for (const Case& expected : cases) {
    Room room = refused(game, 200, ticket("room-a"));
    fake::links.back()->state = State::Joined;
    assert(room.poll() == State::Joined && room.message() == std::string());
    fake::links.back()->state = expected.state;
    fake::links.back()->code = expected.code;
    assert(room.poll() == expected.state && room.close_code() == expected.code);
    assert(room.message() == std::string(expected.message));
  }
  // The player's own leave has none.
  Room room = refused(game, 200, ticket("room-a"));
  fake::links.back()->state = State::Joined;
  room.poll();
  room.close();
  assert(room.poll() == State::Closed && room.close_code() == Close::Left && room.message() == std::string());
}

void a_reconnect_joins_the_same_room_again() {
  Client game = client("saved");
  Room room = game.create_room({0, "", "Ann"});
  Room early = room.reconnect();
  assert(early.poll() == State::Failed && early.failure() == std::string("a room ID is required") &&
         fake::requests.size() == 1);
  request(0).respond(200, ticket("room-a"));
  room.poll();
  fake::links[0]->state = State::Failed;
  assert(room.poll() == State::Failed);

  room = room.reconnect();
  assert(fake::links[0]->dropped && room.state() == State::Joining && fake::requests.size() == 2);
  assert(request(1).body == R"({"session":"room-a","player_name":"Ann"})" && request(1).has("authorization: Bearer saved"));
  request(1).respond(200, ticket("room-a"));
  room.poll();
  fake::links[1]->state = State::Joined;
  assert(room.poll() == State::Joined && room.id() == "room-a" && room.message() == std::string());

  // The connection is still open: it stays until the new one has joined, so
  // a player who is alone does not end the room.
  Room down = room.reconnect();
  assert(room.state() == State::Closed && room.close_code() == Close::Left && !room.send(1, {}));
  assert(down.id() == "room-a" && down.poll() == State::Joining && !fake::links[1]->dropped);
  // The network is down: the room keeps its ID, so the next try works.
  request(2).respond(0);
  assert(down.poll() == State::Failed && down.message() == std::string("Could not reach Chomu.") && down.id() == "room-a");
  assert(fake::links[1]->dropped);
  Room unreadable = down.reconnect();
  request(3).respond(200, R"({"session":"room-x","player":"5"})");
  assert(unreadable.poll() == State::Failed && unreadable.id() == "room-a" && unreadable.player() == 0);
  Room up = unreadable.reconnect();
  assert(request(4).body == R"({"session":"room-a","player_name":"Ann"})");
  request(4).respond(200, ticket("room-a"));
  up.poll();
  fake::links.back()->state = State::Joined;
  assert(up.poll() == State::Joined && up.id() == "room-a" && fake::links.size() == 3);

  Room next = up.reconnect();
  request(5).respond(200, ticket("room-a"));
  assert(next.poll() == State::Joining && fake::links.size() == 4 && !fake::links[2]->dropped);
  fake::links[3]->state = State::Joined;
  assert(next.poll() == State::Joined && fake::links[2]->dropped && next.player() == up.player());
  // Another reconnect before the first has joined still keeps the open one.
  // The server may have admitted the first one already, so that stays too.
  Room hurried = next.reconnect();
  request(6).respond(200, ticket("room-a"));
  hurried.poll();
  hurried = hurried.reconnect();
  request(7).respond(200, ticket("room-a"));
  hurried.poll();
  assert(fake::links.size() == 6 && !fake::links[3]->dropped && !fake::links[4]->dropped);
  fake::links[5]->state = State::Joined;
  assert(hurried.poll() == State::Joined && fake::links[3]->dropped && fake::links[4]->dropped);
  // Leaving while the new connection is on its way drops both.
  Room left = hurried.reconnect();
  left.close();
  assert(fake::links[5]->dropped && left.state() == State::Closed && request(8).dropped);

  // The room has ended meanwhile.
  Room late = left.reconnect();
  request(9).respond(404, detail("This room is unavailable. Create or join another room."));
  assert(late.poll() == State::Closed && late.close_code() == Close::RoomUnavailable && late.id() == "room-a");
  // A matched room joins again by its ID, not by another match.
  Room matched = game.match_room("Cy");
  request(10).respond(200, ticket("room-b"));
  matched.poll();
  Room again = matched.reconnect();
  assert(request(11).body == R"({"session":"room-b","player_name":"Cy"})");
  assert(game.join_room("room-c").id() == "room-c");
  // Only a match may be answered with "no room".
  Room empty = game.join_room("room-c");
  request(13).respond(204);
  assert(empty.poll() == State::Failed && empty.message() == std::string("Invalid response from Chomu."));
}

/// A presence message with one record for each `(player, kind, arg, name)`.
struct Record {
  uint64_t player;
  uint8_t kind;
  uint32_t arg;
  std::string name;
};
std::pair<uint8_t, Bytes> presence(const std::vector<Record>& records) {
  Bytes bytes;
  for (const Record& record : records) {
    for (int shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<uint8_t>(record.player >> shift));
    bytes.push_back(record.kind);
    for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<uint8_t>(record.arg >> shift));
    bytes.push_back(static_cast<uint8_t>(record.name.size()));
    bytes.insert(bytes.end(), record.name.begin(), record.name.end());
  }
  return {kPresence, bytes};
}

/// A room that has joined as player `kMe`, on the newest connection.
const uint64_t kMe = UINT64_MAX;
Room joined(Client& game) {
  Room room = refused(game, 200, ticket("room-a"));
  fake::links.back()->state = State::Joined;
  assert(room.poll() == State::Joined && room.player() == kMe);
  return room;
}

void a_player_list_is_asked_once_and_answered_once() {
  Client game = client("saved");
  Room early = game.join_room("room-a");
  std::vector<PlayerInfo> players{{1, "old", 1}};
  assert(!early.list_players() && !early.next_players(players) && players.size() == 1);

  Room room = joined(game);
  fake::Link& link = *fake::links.back();
  Message message;
  assert(!room.send(kPresence, {}) && link.sent.empty());
  assert(room.list_players() && room.list_players() && link.sent.size() == 1);
  assert(link.sent[0].first == kPresence && link.sent[0].second.empty());
  // The answer comes in two messages, with a join between them. This player is last.
  link.incoming = {presence({{7, 3, 20, "Ann"}, {8, 3, 0, ""}}), presence({{9, 1, 0, "Cy"}}), presence({{kMe, 3, 35, "Me"}})};
  assert(!room.next_players(players));
  assert(room.next(message) && decode_presence(message.payload)[0].player == 9 && !room.next(message));
  assert(room.next_players(players) && players.size() == 3 && !room.next_players(players));
  assert(players[0].id == 7 && players[0].name == "Ann" && players[0].ping == 20 && players[1].name.empty());
  assert(players[2].id == kMe && players[2].ping == 35);

  // No answer within 5 seconds: an empty list, once.
  assert(room.list_players() && link.sent.size() == 2);
  fake::time += 4'999'999'999;
  assert(!room.next_players(players));
  fake::time += 1;
  assert(room.next_players(players) && players.empty() && !room.next_players(players));
  // The late answer is not taken for the next call's.
  assert(room.list_players() && link.sent.size() == 3);
  link.incoming = {presence({{kMe, 3, 1, "late"}})};
  assert(!room.next(message) && !room.next_players(players));
  link.incoming = {presence({{kMe, 3, 2, "now"}})};
  assert(!room.next(message) && room.next_players(players) && players.size() == 1 && players[0].name == "now");
  // A list that nobody asked for never reaches the game.
  link.incoming = {presence({{kMe, 3, 2, "stray"}})};
  assert(!room.next(message) && !room.next_players(players));

  // The room ends first: an empty list, once.
  assert(room.list_players());
  link.state = State::Failed;
  room.poll();
  assert(room.next_players(players) && players.empty() && !room.next_players(players) && !room.list_players());

  // Leaving ends a call too. So does a reconnect, and the new room starts with none.
  Room left = joined(game);
  assert(left.list_players());
  left.close();
  assert(left.next_players(players) && players.empty());
  Room old = joined(game);
  assert(old.list_players());
  Room next = old.reconnect();
  assert(old.next_players(players) && players.empty() && !next.next_players(players));
  // A room that was moved from has no connection to ask.
  Room moved = joined(game), taken = std::move(moved);
  assert(!moved.list_players() && taken.list_players());
}

void a_room_has_a_code_and_joins_by_one() {
  Client game = client("saved");
  std::string with_code = ticket("room-a");
  with_code.insert(1, R"("code":"K7R4MX",)");
  std::string without = ticket("room-a");
  without.insert(1, R"("code":null,)");

  Room created = game.create_room();
  assert(created.code().empty());
  request(0).respond(200, with_code);
  created.poll();
  assert(created.code() == "K7R4MX" && created.id() == "room-a");
  // No code, and an API from before codes: the join goes on.
  Room rare = refused(game, 200, without);
  assert(rare.state() == State::Joining && rare.code().empty() && rare.id() == "room-a" && fake::links.size() == 2);
  assert(refused(game, 200, ticket("room-a")).code().empty() && fake::links.size() == 3);

  // The code goes to the API as the player typed it. The answer has the room's ID.
  Room friends = game.join_room(" k7r-4mx", "Bo");
  assert(friends.id() == " k7r-4mx" && request(3).body == R"({"session":" k7r-4mx","player_name":"Bo"})");
  // Before the ticket, a reconnect asks with the same text.
  Room again = friends.reconnect();
  assert(request(3).dropped && request(4).body == R"({"session":" k7r-4mx","player_name":"Bo"})");
  request(4).respond(200, with_code);
  again.poll();
  assert(again.id() == "room-a" && again.code() == "K7R4MX");
  // After it, a reconnect asks with the room's ID.
  Room later = again.reconnect();
  assert(request(5).body == R"({"session":"room-a","player_name":"Bo"})" && later.id() == "room-a" && later.code().empty());

  // A code that leads to nothing, and too many wrong codes.
  Room wrong = game.join_room("ZZZ ZZZ");
  request(6).respond(404, detail("This room is unavailable. Create or join another room."));
  assert(wrong.poll() == State::Closed && wrong.close_code() == Close::RoomUnavailable && wrong.id() == "ZZZ ZZZ");
  Room many = game.join_room("ZZZ ZZZ");
  request(7).respond(429, detail("Too many wrong codes. Try again in a minute."));
  assert(many.poll() == State::Failed && many.message() == std::string("Too many wrong codes. Try again in a minute.") &&
         many.id() == "ZZZ ZZZ" && many.code().empty());
}

void a_match_tries_one_other_room() {
  Client game = client("saved");
  Room none = game.match_room();
  request(0).respond(204);
  assert(none.poll() == State::NoRoom && none.message() == std::string() && fake::links.empty());

  for (Close refusal : {Close::Full, Close::RoomUnavailable}) {
    Client again = client("saved");
    Room room = again.match_room("Cy");
    std::string first = ticket("room-a");
    request(0).respond(200, first.insert(1, R"("code":"K7R4MX",)"));
    room.poll();
    fake::links[0]->state = State::Closed;
    fake::links[0]->code = refusal;
    assert(room.poll() == State::Joining && fake::links[0]->dropped && fake::requests.size() == 2);
    assert(request(1).body == R"({"match":true,"player_name":"Cy","exclude_session":"room-a"})");
    request(1).respond(200, ticket("room-b"));
    room.poll();
    assert(fake::links.size() == 2 && room.id() == "room-b" && room.code().empty());
    // The second room refuses too: no third try.
    fake::links[1]->state = State::Closed;
    fake::links[1]->code = refusal;
    assert(room.poll() == State::NoRoom && fake::requests.size() == 2 && room.poll() == State::NoRoom);
  }

  Client game3 = client("saved");
  Room joins = game3.match_room();
  request(0).respond(200, ticket("room-a"));
  joins.poll();
  fake::links[0]->state = State::Closed;
  fake::links[0]->code = Close::Full;
  joins.poll();
  request(1).respond(200, ticket("room-b"));
  joins.poll();
  fake::links[1]->state = State::Joined;
  assert(joins.poll() == State::Joined && joins.id() == "room-b");
  Room empty_second = game3.match_room();
  request(2).respond(200, ticket("room-a"));
  empty_second.poll();
  fake::links[2]->state = State::Closed;
  fake::links[2]->code = Close::Full;
  empty_second.poll();
  request(3).respond(204);
  assert(empty_second.poll() == State::NoRoom);

  // Any other refusal ends a match, and a join by ID never tries another room.
  Room no_seat = game3.match_room();
  fake::requests.back()->respond(200, ticket("room-a"));
  no_seat.poll();
  fake::links.back()->state = State::Closed;
  fake::links.back()->code = Close::NoSeat;
  size_t requests = fake::requests.size();
  assert(no_seat.poll() == State::Closed && fake::requests.size() == requests);
}

void a_room_list_reads_its_page() {
  Client game = client("saved");
  RoomList list = game.list_rooms("next-page");
  assert(request(0).body == R"({"cursor":"next-page"})" && !list.poll());
  request(0).respond(200, R"({"rooms":[{"id":"room-a","name":"Alpha","players":3,"max_players":4},
                                       {"id":"room-b","name":null,"players":0,"max_players":2}],"cursor":"next"})");
  assert(list.poll() && list.poll() && list.rooms().size() == 2 && list.cursor() == "next");
  assert(list.failure() == std::string() && list.message() == std::string());
  const RoomInfo &named = list.rooms()[0], &plain = list.rooms()[1];
  assert(named.id == "room-a" && named.name == "Alpha" && named.players == 3 && named.max_players == 4);
  assert(plain.id == "room-b" && plain.name.empty() && plain.players == 0 && plain.max_players == 2);

  RoomList last = game.list_rooms();
  request(1).respond(200, R"({"rooms":[],"cursor":null})");
  assert(last.poll() && last.rooms().empty() && last.cursor().empty() && last.failure() == std::string());

  for (const char* bad : {R"({"cursor":null})", R"({"rooms":{}})", R"({"rooms":[{"id":7,"players":1,"max_players":2}]})",
                          R"({"rooms":[{"id":"room-a","players":-1,"max_players":2}]})",
                          R"({"rooms":[{"id":"room-a","players":1.5,"max_players":2}]})",
                          R"({"rooms":[{"id":"room-a","players":1,"max_players":4294967296}]})",
                          R"({"rooms":[{"id":"room-a","players":1e999,"max_players":2}]})",
                          R"({"rooms":[{"id":"room-d","players":1,"max_players":2},{"id":"room-a"}]})", "[]"}) {
    RoomList invalid = game.list_rooms();
    fake::requests.back()->respond(200, bad);
    assert(invalid.poll() && invalid.rooms().empty() && invalid.message() == std::string("Invalid response from Chomu."));
  }
}

void a_wrong_call_fails_at_once() {
  Client game = client("saved");
  Room named = game.create_room({0, "Alpha", ""});
  Room nowhere = game.join_room("");
  assert(fake::requests.empty() && named.poll() == State::Failed && nowhere.poll() == State::Failed);
  assert(named.message() == std::string("Could not connect to the room.") && named.failure()[0] && nowhere.failure()[0]);
}

}  // namespace

int main() {
  calls_at_the_same_time_share_one_new_player();
  a_saved_token_is_reused();
  a_refused_token_is_replaced_once();
  a_call_with_the_old_token_takes_the_new_one();
  a_failed_new_player_ends_every_waiting_call();
  a_refusal_becomes_an_outcome();
  other_text_from_the_api_is_not_shown();
  a_ticket_starts_one_connection();
  an_answer_without_its_parts_is_invalid();
  a_join_refusal_becomes_an_outcome();
  an_end_after_the_join_has_a_sentence();
  a_reconnect_joins_the_same_room_again();
  a_match_tries_one_other_room();
  a_room_has_a_code_and_joins_by_one();
  a_player_list_is_asked_once_and_answered_once();
  a_room_list_reads_its_page();
  a_wrong_call_fails_at_once();
}
