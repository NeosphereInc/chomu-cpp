// The Chomu message format. Integers are little-endian.
//
// One stream carries the join and every reliable message:
//   client: [u32 length][ticket], then [u32 length][u8 channel][payload]...
//   server: [u8 answer], then [u32 length][u8 channel][payload]...
// Datagrams carry the unreliable messages:
//   client: [u32 sequence][payload]
//   server: [u8 channel][payload]
//   an input from another player: [u8 0][u64 player][u32 sequence][payload]
#pragma once

#include <optional>
#include <string>

#include "bytes.hpp"

namespace chomu {

/// Longest frame, without its length field.
constexpr size_t kMaxFrame = 16 * 1024;
/// Longest event payload a client may send.
constexpr size_t kMaxEvent = kMaxFrame - 32;
/// Longest input payload that reaches every player.
constexpr size_t kMaxInput = 1100;
/// The channel for player joins and leaves. Games use channels 0 to 254.
constexpr uint8_t kPresence = 255;

/// Why a connection ended or a join was refused.
enum class Close : uint32_t {
  Left = 0,
  BadTicket = 1,
  Expired = 2,
  /// The ticket is for another address.
  WrongAddress = 3,
  /// The ticket was used before.
  Replayed = 4,
  /// The room is full.
  Full = 5,
  /// The room has ended.
  RoomUnavailable = 6,
  Kicked = 7,
  /// The player fell too far behind on reliable messages.
  Slow = 8,
  /// A newer connection of the same player took this one's place.
  Replaced = 9,
  /// The game is full.
  NoSeat = 10,
};

/// Where a room is, from the player's side.
enum class State {
  Joining,
  Joined,
  /// The room refused the player or closed the connection, or this side left.
  /// `close_code` says why.
  Closed,
  /// The Chomu server showed another certificate than the ticket's.
  WrongCertificate,
  /// Anything else, such as no answer. `failure` names it.
  Failed,
  /// `match_room` found no public room with space. Create one.
  NoRoom,
};

/// A message from the server. The payload points into the bytes it was read from.
struct Message {
  uint8_t channel = 0;
  ByteView payload;
};

/// An event that the server passed on from another player.
struct Relayed {
  uint64_t player = 0;
  ByteView payload;
};

/// An input that the server passed on from another player.
struct Input {
  uint64_t player = 0;
  /// As the sender numbered it.
  uint32_t sequence = 0;
  ByteView payload;
};

/// `Listed` is a player in the answer to `Room::list_players`.
enum class PresenceKind : uint8_t { Join = 1, Leave = 2, Listed = 3 };

struct Presence {
  uint64_t player = 0;
  PresenceKind kind = PresenceKind::Join;
  /// Close::Left on a join, which has no code.
  Close code = Close::Left;
  /// On a listed player: its round trip to the Chomu server in milliseconds.
  uint32_t ping = 0;
  /// Empty when the player has no name, and on a leave.
  std::string name;
};

/// The first bytes on the stream.
Bytes encode_ticket(ByteView ticket);

/// An event: reliable and in order. Nothing if the payload is longer than
/// `kMaxEvent`. `kPresence` takes only an empty event, which asks for the
/// player list.
std::optional<Bytes> encode_event(uint8_t channel, ByteView payload);

/// An input: a datagram that may arrive late, out of order or not at all.
Bytes encode_input(uint32_t sequence, ByteView payload);

/// Reads a datagram from the server. Empty if it has no channel.
std::optional<Message> decode_datagram(ByteView datagram);

/// Reads a datagram that passes on an input. Empty if it is anything else.
std::optional<Input> decode_input(ByteView datagram);

/// Reads the payload of a relayed event. Empty if it has no player id.
std::optional<Relayed> decode_relayed(ByteView payload);

/// Reads the payload of a `kPresence` message. It stops at a cut-off record.
std::vector<Presence> decode_presence(ByteView payload);

/// Reads the server's side of the stream.
class StreamReader {
 public:
  /// Adds bytes as they arrive, in pieces of any size. Then call `next` until
  /// it returns something other than `Read::Done`.
  void add(ByteView bytes);

  /// The join answer, once it has arrived: 0 when the player has joined, or
  /// the `Close` code of the refusal.
  std::optional<uint8_t> answer() const { return answer_; }

  /// Reads one message. Its payload is valid until the next `add`.
  Read next(Message& message);

 private:
  std::optional<uint8_t> answer_;
  ReadBuffer buffer_;
};

}  // namespace chomu
