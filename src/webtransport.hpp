// The client side of a WebTransport session over HTTP/3, as bytes. The caller
// owns the QUIC connection. To open a session:
//   1. Connect with the ALPN `kAlpn`, with QUIC datagrams on, and let the
//      server open at least 3 unidirectional streams.
//   2. Send `control_stream` on a new unidirectional stream. Never close it.
//   3. Give each unidirectional stream the server opens its own
//      `ServerStreamReader`, until one of them returns `Handshake::Ready`.
//   4. Send `connect_request` on a new bidirectional stream and give the answer
//      to a `ResponseReader`, until it returns `Handshake::Ready`. The id of
//      this stream is the session id, and closing it ends the session.
//   5. Start each stream of the session with `stream_header`. The server's
//      side of that stream has no header.
#pragma once

#include <optional>
#include <string_view>

#include "bytes.hpp"

namespace chomu {

constexpr std::string_view kAlpn = "h3";

/// The start of the client's control stream: its type and the settings.
Bytes control_stream();

/// The request for a session. `authority` is the URL's host and port, and
/// `path` begins with a slash.
Bytes connect_request(std::string_view authority, std::string_view path);

/// The first bytes of a bidirectional stream in the session.
Bytes stream_header(uint64_t session);

/// The QUIC datagram that carries `payload` in the session.
Bytes encode_session_datagram(uint64_t session, ByteView payload);

/// The payload of a QUIC datagram. Empty if it is not for this session.
std::optional<ByteView> decode_session_datagram(uint64_t session, ByteView datagram);

/// How far a step of the handshake is. All but `More` are final.
enum class Handshake {
  More,
  Ready,
  /// The stream has nothing for this client. Stop reading it.
  Ignored,
  /// The server refused, lacks WebTransport or broke the protocol. Close the
  /// connection.
  Failed,
};

/// Reads the start of one unidirectional stream that the server opened. It is
/// ready when the stream brought settings that allow WebTransport.
class ServerStreamReader {
 public:
  /// Adds bytes as they arrive, in pieces of any size.
  Handshake add(ByteView bytes);

 private:
  Handshake parse() const;

  Handshake state_ = Handshake::More;
  ReadBuffer buffer_;
};

/// Reads the server's answer to `connect_request`.
class ResponseReader {
 public:
  /// Adds bytes as they arrive, in pieces of any size.
  Handshake add(ByteView bytes);

  /// The HTTP status of the latest answer, or 0 without a valid one.
  int status() const { return status_; }

 private:
  Handshake parse();

  Handshake state_ = Handshake::More;
  int status_ = 0;
  ReadBuffer buffer_;
};

}  // namespace chomu
