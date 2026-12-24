// One player's connection to a room: WebTransport over QUIC, with ngtcp2.
// A game uses `Room` in client.hpp, which gets the ticket and owns this.
#pragma once

#include <deque>
#include <optional>
#include <string>

#include "messages.hpp"
#include "platform.hpp"
#include "webtransport.hpp"

namespace chomu {

/// Where to connect and what to show there. `Room` fills it in from the Chomu
/// API's answer to a ticket request. A ticket works once, within 30 seconds.
struct Grant {
  /// Such as "https://example.com:4433".
  std::string url;
  Bytes ticket;
  /// The SHA-256 of the only server certificate to accept: the answer's
  /// `leaf_sha256`, decoded from hex.
  Sha256 certificate{};
};

/// Runs on one thread, and only inside these calls. Use a new one for each
/// join. It stays at its address, because ngtcp2 keeps pointers to it.
class Connection {
 public:
  /// Starts to connect. Looking up the server's name can wait on the network.
  explicit Connection(const Grant& grant);
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  /// Leaves the room, like `close`.
  ~Connection();

  /// Receives and sends what is due, without waiting. Call it every frame: the
  /// room drops a player it has not heard from for 10 seconds.
  State poll();

  /// Reads one message that `poll` received. Call it until it returns false.
  /// The payload is valid until the next `poll`.
  bool next(Message& message);

  /// Queues an event, reliable and in order, for the next `poll`. False if the
  /// player is not in the room, or `encode_event` refuses the event.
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

  State state() const { return state_; }
  /// Why the connection is `State::Closed`.
  Close close_code() const { return close_code_; }
  /// What went wrong, for a log.
  const char* failure() const { return failure_; }

 private:
  /// A stream this side writes on. ngtcp2 reads the bytes in place until the
  /// server has them, so a chunk is neither moved nor freed before that.
  struct Stream {
    int64_t id = -1;
    std::deque<Bytes> chunks;
    /// Positions in the stream: of the first chunk, and of the next byte to send.
    uint64_t start = 0, unsent = 0;
  };

  bool start(const Grant& grant);
  bool open_session();
  bool open_game();
  bool receive(int64_t stream, ByteView bytes);
  void receive_datagram(ByteView datagram);
  int write_inputs();
  int write();
  void fail(int error);
  void end(State state, const ngtcp2_ccerr& reason);

  State state_ = State::Joining;
  Close close_code_ = Close::Left;
  const char* failure_ = "";

  std::string authority_, path_;
  Bytes ticket_;

  UdpSocket socket_;
  Tls tls_;
  ngtcp2_conn* quic_ = nullptr;
  ngtcp2_crypto_conn_ref quic_ref_{};

  Stream control_, session_, game_;
  std::array<ServerStreamReader, 3> server_streams_;
  ResponseReader response_;
  StreamReader messages_;

  std::deque<Bytes> unsent_inputs_;
  /// The first `read_inputs_` of these are read, and go at the next `poll`.
  std::deque<Bytes> inputs_;
  size_t read_inputs_ = 0;
};

}  // namespace chomu
