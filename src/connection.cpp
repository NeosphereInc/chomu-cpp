#include "connection.hpp"

#include <iterator>
#include <utility>

namespace chomu {
namespace {

/// Fits every packet: Ethernet carries no longer ones.
constexpr size_t kPacket = 1500;
/// HTTP/3's own close codes start here. The smaller ones are `Close` codes.
constexpr uint64_t kHttpNoError = 0x100;

/// How much the server may send before the game reads it with `next`: on each
/// stream, and in all.
constexpr uint64_t kStreamWindow = 256 * 1024;
constexpr uint64_t kWindow = 1024 * 1024;

constexpr size_t kMaxUnsentInputs = 8;
constexpr size_t kMaxInputs = 256;

/// Splits "https://host:port/path". The port and path are optional.
bool split_url(std::string_view url, std::string& authority, std::string& host, std::string& port, std::string& path) {
  constexpr std::string_view scheme = "https://";
  if (url.substr(0, scheme.size()) != scheme) return false;
  url.remove_prefix(scheme.size());
  size_t slash = url.find('/');
  authority = url.substr(0, slash);
  path = slash == url.npos ? "/" : url.substr(slash);

  // An IPv6 address is in brackets and has colons of its own.
  size_t bracket = authority.find(']');
  size_t colon = authority.find(':', bracket == authority.npos ? 0 : bracket);
  host = authority.substr(0, colon);
  port = colon == authority.npos ? "443" : authority.substr(colon + 1);
  if (bracket != authority.npos) host = host.substr(1, bracket - 1);
  return !host.empty();
}

}  // namespace

Connection::Connection(const Grant& grant) {
  if (!start(grant)) state_ = State::Failed;
}

Connection::~Connection() {
  close();
  ngtcp2_conn_del(quic_);
}

bool Connection::start(const Grant& grant) {
  ticket_ = grant.ticket;
  std::string host, port;
  failure_ = "the URL is not valid";
  if (!split_url(grant.url, authority_, host, port, path_)) return false;
  failure_ = "the URL's address was not found";
  if (!socket_.connect(host, port)) return false;

  ngtcp2_callbacks callbacks{};
  callbacks.client_initial = ngtcp2_crypto_client_initial_cb;
  callbacks.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
  callbacks.encrypt = ngtcp2_crypto_encrypt_cb;
  callbacks.decrypt = ngtcp2_crypto_decrypt_cb;
  callbacks.hp_mask = ngtcp2_crypto_hp_mask_cb;
  callbacks.recv_retry = ngtcp2_crypto_recv_retry_cb;
  callbacks.update_key = ngtcp2_crypto_update_key_cb;
  callbacks.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
  callbacks.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
  callbacks.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
  callbacks.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
  callbacks.rand = [](uint8_t* out, size_t size, const ngtcp2_rand_ctx*) { fill_random(out, size); };
  callbacks.get_new_connection_id2 = [](ngtcp2_conn*, ngtcp2_cid* id, ngtcp2_stateless_reset_token* token,
                                        size_t size, void*) {
    id->datalen = size;
    fill_random(id->data, size);
    fill_random(token->data, sizeof(token->data));
    return 0;
  };
  callbacks.handshake_completed = [](ngtcp2_conn* quic, void* self) {
    Stream& control = static_cast<Connection*>(self)->control_;
    control.chunks.push_back(control_stream());
    return ngtcp2_conn_open_uni_stream(quic, &control.id, &control) == 0 ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
  };
  callbacks.recv_stream_data = [](ngtcp2_conn*, uint32_t, int64_t stream, uint64_t, const uint8_t* data, size_t size,
                                  void* self, void*) {
    return static_cast<Connection*>(self)->receive(stream, {data, size}) ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
  };
  callbacks.recv_datagram = [](ngtcp2_conn*, uint32_t, const uint8_t* data, size_t size, void* self) {
    static_cast<Connection*>(self)->receive_datagram({data, size});
    return 0;
  };
  callbacks.acked_stream_data_offset = [](ngtcp2_conn*, int64_t, uint64_t offset, uint64_t size, void*,
                                          void* user_data) {
    Stream& stream = *static_cast<Stream*>(user_data);
    while (!stream.chunks.empty() && stream.start + stream.chunks.front().size() <= offset + size) {
      stream.start += stream.chunks.front().size();
      stream.chunks.pop_front();
    }
    return 0;
  };

  ngtcp2_settings settings;
  ngtcp2_settings_default(&settings);
  settings.initial_ts = now();
  // The server gives up after 5 seconds too. Without this, ngtcp2 never does.
  settings.handshake_timeout = 5 * NGTCP2_SECONDS;
  // Packets of 1200 bytes pass every network, so there is no search for more.
  settings.no_pmtud = 1;

  ngtcp2_transport_params params;
  ngtcp2_transport_params_default(&params);
  params.initial_max_stream_data_bidi_local = kStreamWindow;
  params.initial_max_stream_data_uni = kStreamWindow;
  params.initial_max_data = kWindow;
  params.initial_max_streams_uni = server_streams_.size();
  params.max_udp_payload_size = kPacket;
  params.max_datagram_frame_size = kPacket;

  ngtcp2_cid server_id, client_id;
  server_id.datalen = client_id.datalen = NGTCP2_MIN_INITIAL_DCIDLEN;
  fill_random(server_id.data, server_id.datalen);
  fill_random(client_id.data, client_id.datalen);

  failure_ = "QUIC could not start";
  if (ngtcp2_conn_client_new(&quic_, &server_id, &client_id, &socket_.path(), NGTCP2_PROTO_VER_V1, &callbacks,
                             &settings, &params, nullptr, this) != 0) {
    return false;
  }
  failure_ = "TLS could not start";
  quic_ref_ = {[](ngtcp2_crypto_conn_ref* ref) { return static_cast<Connection*>(ref->user_data)->quic_; }, this};
  if (!tls_.start(quic_ref_, host, grant.certificate)) return false;
  ngtcp2_conn_set_tls_native_handle(quic_, tls_.native_handle());
  failure_ = "";
  return true;
}

State Connection::poll() {
  if (state_ > State::Joined) return state_;
  inputs_.erase(inputs_.begin(), inputs_.begin() + static_cast<std::ptrdiff_t>(read_inputs_));
  read_inputs_ = 0;
  uint8_t packet[kPacket];
  int error = 0;
  while (size_t size = error == 0 ? socket_.receive(packet, sizeof(packet)) : 0) {
    error = ngtcp2_conn_read_pkt(quic_, &socket_.path(), nullptr, packet, size, now());
  }
  if (std::optional<uint8_t> answer = messages_.answer()) {
    state_ = State::Joined;
    if (*answer != 0) {
      close_code_ = static_cast<Close>(*answer);
      close();
      return state_;
    }
  }
  if (error == 0 && ngtcp2_conn_get_expiry2(quic_) <= now()) error = ngtcp2_conn_handle_expiry(quic_, now());
  if (error == 0) error = write_inputs();
  if (error == 0) error = write();
  if (error != 0) fail(error);
  return state_;
}

bool Connection::next(Message& message) {
  Read read = messages_.next(message);
  if (read == Read::Bad && state_ == State::Joined) fail(NGTCP2_ERR_PROTO);
  if (read != Read::Done) return false;
  // The server may now send as much again as this message took.
  uint64_t size = sizeof(uint32_t) + 1 + message.payload.size;
  ngtcp2_conn_extend_max_stream_offset(quic_, game_.id, size);
  ngtcp2_conn_extend_max_offset(quic_, size);
  return true;
}

bool Connection::send(uint8_t channel, ByteView payload) {
  if (state_ != State::Joined) return false;
  std::optional<Bytes> event = encode_event(channel, payload);
  if (event) game_.chunks.push_back(std::move(*event));
  return event.has_value();
}

bool Connection::next_input(Input& input) {
  if (read_inputs_ == inputs_.size()) return false;
  input = *decode_input(inputs_[read_inputs_++]);
  return true;
}

bool Connection::send_input(uint32_t sequence, ByteView payload) {
  if (state_ != State::Joined || payload.size > kMaxInput) return false;
  if (unsent_inputs_.size() == kMaxUnsentInputs) unsent_inputs_.pop_front();
  unsent_inputs_.push_back(encode_session_datagram(static_cast<uint64_t>(session_.id), encode_input(sequence, payload)));
  return true;
}

void Connection::close() {
  if (state_ > State::Joined) return;
  ngtcp2_ccerr reason;
  ngtcp2_ccerr_set_application_error(&reason, kHttpNoError, nullptr, 0);
  end(State::Closed, reason);
}

/// Handles bytes from the server. False if they break the protocol.
bool Connection::receive(int64_t stream, ByteView bytes) {
  if (stream == game_.id) {
    // `next` makes room for more, as the game reads.
    messages_.add(bytes);
    return true;
  }
  ngtcp2_conn_extend_max_stream_offset(quic_, stream, bytes.size);
  ngtcp2_conn_extend_max_offset(quic_, bytes.size);
  // The readers stay ready, so each stream opens only the first time.
  if (stream == session_.id) {
    Handshake answer = response_.add(bytes);
    return answer == Handshake::Ready && game_.id < 0 ? open_game() : answer != Handshake::Failed;
  }
  // The ids of the server's unidirectional streams are 3, 7 and 11.
  Handshake settings = server_streams_[static_cast<size_t>(stream / 4)].add(bytes);
  return settings == Handshake::Ready && session_.id < 0 ? open_session() : settings != Handshake::Failed;
}

/// Keeps an input from another player, and ignores any other datagram.
void Connection::receive_datagram(ByteView datagram) {
  if (session_.id < 0) return;
  std::optional<ByteView> payload = decode_session_datagram(static_cast<uint64_t>(session_.id), datagram);
  if (!payload || !decode_input(*payload)) return;
  if (inputs_.size() == kMaxInputs) inputs_.pop_front();
  inputs_.emplace_back(payload->data, payload->data + payload->size);
}

bool Connection::open_session() {
  session_.chunks.push_back(connect_request(authority_, path_));
  return ngtcp2_conn_open_bidi_stream(quic_, &session_.id, &session_) == 0;
}

bool Connection::open_game() {
  game_.chunks.push_back(stream_header(static_cast<uint64_t>(session_.id)));
  game_.chunks.push_back(encode_ticket(ticket_));
  return ngtcp2_conn_open_bidi_stream(quic_, &game_.id, &game_) == 0;
}

/// Sends the queued inputs, each in its own packet. If QUIC cannot take one
/// now, the oldest is dropped. Returns an ngtcp2 error, or 0.
int Connection::write_inputs() {
  while (!unsent_inputs_.empty()) {
    const Bytes& input = unsent_inputs_.front();
    uint8_t packet[kPacket];
    int taken = 0;
    ngtcp2_ssize size =
        ngtcp2_conn_write_datagram(quic_, nullptr, nullptr, packet, sizeof(packet), &taken,
                                   NGTCP2_WRITE_DATAGRAM_FLAG_NONE, 0, input.data(), input.size(), now());
    if (size < 0) return static_cast<int>(size);
    // A packet without the input carries something more urgent.
    if (size == 0 || taken) unsent_inputs_.pop_front();
    if (size == 0) break;
    socket_.send({packet, static_cast<size_t>(size)});
  }
  return 0;
}

/// Sends every other packet that may go now. Returns an ngtcp2 error, or 0.
int Connection::write() {
  Stream* const streams[] = {&control_, &session_, &game_, nullptr};
  Stream* const* next = streams;
  for (;;) {
    // The last round has no stream. It sends what else is due, such as
    // handshake messages and acknowledgements.
    Stream* stream = *next;
    ngtcp2_vec parts[8];
    size_t count = 0;
    if (stream) {
      uint64_t at = stream->start;
      for (Bytes& chunk : stream->chunks) {
        if (count == std::size(parts)) break;
        size_t sent = stream->unsent > at ? static_cast<size_t>(stream->unsent - at) : 0;
        if (sent < chunk.size()) parts[count++] = {chunk.data() + sent, chunk.size() - sent};
        at += chunk.size();
      }
      if (count == 0) {
        next++;
        continue;
      }
    }
    uint8_t packet[kPacket];
    ngtcp2_ssize taken = -1;
    ngtcp2_ssize size =
        ngtcp2_conn_writev_stream(quic_, nullptr, nullptr, packet, sizeof(packet), &taken, NGTCP2_WRITE_STREAM_FLAG_NONE,
                                  stream ? stream->id : -1, parts, count, now());
    if (size == NGTCP2_ERR_STREAM_DATA_BLOCKED || size == NGTCP2_ERR_STREAM_SHUT_WR ||
        size == NGTCP2_ERR_STREAM_NOT_FOUND) {
      next++;
      continue;
    }
    if (size < 0) return static_cast<int>(size);
    if (taken > 0) stream->unsent += static_cast<uint64_t>(taken);
    if (size == 0) break;
    socket_.send({packet, static_cast<size_t>(size)});
  }
  ngtcp2_conn_update_pkt_tx_time(quic_, now());
  return 0;
}

/// Ends the connection after an ngtcp2 error.
void Connection::fail(int error) {
  failure_ = error == NGTCP2_ERR_DRAINING ? "the connection was closed" : ngtcp2_strerror(error);
  if (error == NGTCP2_ERR_DRAINING || error == NGTCP2_ERR_IDLE_CLOSE) {
    // The server closed the connection or is gone. It gets no answer.
    const ngtcp2_ccerr& reason = *ngtcp2_conn_get_ccerr2(quic_);
    // Before the join, code 0 only means that the server stopped waiting.
    bool closed = reason.type == NGTCP2_CCERR_TYPE_APPLICATION && reason.error_code < kHttpNoError &&
                  (state_ == State::Joined || reason.error_code != 0);
    if (closed) close_code_ = static_cast<Close>(reason.error_code);
    state_ = closed ? State::Closed : State::Failed;
    return;
  }
  ngtcp2_ccerr reason;
  if (error == NGTCP2_ERR_CRYPTO) {
    ngtcp2_ccerr_set_tls_alert(&reason, ngtcp2_conn_get_tls_alert2(quic_), nullptr, 0);
  } else {
    ngtcp2_ccerr_set_liberr(&reason, error, nullptr, 0);
  }
  end(tls_.rejected_certificate() ? State::WrongCertificate : State::Failed, reason);
}

/// Ends the connection and tells the server once. If that packet is lost, the
/// server notices after 10 seconds.
void Connection::end(State state, const ngtcp2_ccerr& reason) {
  state_ = state;
  uint8_t packet[kPacket];
  ngtcp2_ssize size =
      ngtcp2_conn_write_connection_close(quic_, nullptr, nullptr, packet, sizeof(packet), &reason, now());
  if (size > 0) socket_.send({packet, static_cast<size_t>(size)});
}

}  // namespace chomu
