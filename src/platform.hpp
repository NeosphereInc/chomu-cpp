// What the SDK needs from the operating system, the TLS library and the HTTP
// library. To port the SDK, replace `platform_posix.cpp`, `tls_openssl.cpp`
// and `http_curl.cpp`, as `platform_windows.cpp` and `http_windows.cpp` do
// for Windows.
#pragma once

// On Windows, ngtcp2 includes the system's headers. This keeps their `min` and
// `max` macros out of the SDK.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "bytes.hpp"

struct ngtcp2_crypto_ossl_ctx;

namespace chomu {

using Sha256 = std::array<uint8_t, 32>;

/// Nanoseconds on a clock that never goes back.
ngtcp2_tstamp now();

/// Fills `out` with random bytes that nobody can predict.
void fill_random(uint8_t* out, size_t size);

/// The IANA name of the system's time zone, such as "Europe/Paris". Empty if
/// the system does not say.
std::string time_zone();

/// One HTTP POST. It follows no redirect and gives up after 15 seconds.
/// Nothing here waits.
class HttpRequest {
 public:
  /// Starts the request. Each header is a line such as "name: value".
  HttpRequest(const std::string& url, const std::vector<std::string>& headers, const std::string& body);
  HttpRequest(const HttpRequest&) = delete;
  HttpRequest& operator=(const HttpRequest&) = delete;
  /// Drops the request if it is not done.
  ~HttpRequest();

  /// Sends and receives what is due. True once the request is done.
  bool poll();

  /// The answer's status, or 0 if no whole answer arrived. `failure` then says
  /// why, for a log.
  int status() const;
  const std::string& body() const;
  const char* failure() const;

 private:
  struct Transfer;
  std::unique_ptr<Transfer> transfer_;
};

/// A UDP socket to one server. Only `connect` can wait.
class UdpSocket {
 public:
  UdpSocket() = default;
  UdpSocket(const UdpSocket&) = delete;
  UdpSocket& operator=(const UdpSocket&) = delete;
  ~UdpSocket();

  /// Looks up the host, which can wait on the network.
  bool connect(const std::string& host, const std::string& port);

  /// Drops the packet if the system cannot take it now. QUIC sends it again.
  void send(ByteView packet);

  /// The size of the packet it put in `buffer`, or 0 if there is none.
  size_t receive(uint8_t* buffer, size_t size);

  /// The two addresses.
  const ngtcp2_path& path() const { return path_.path; }

 private:
  /// The system's handle for the socket.
  intptr_t socket_ = -1;
  ngtcp2_path_storage path_{};
};

/// The client side of one TLS 1.3 handshake.
class Tls {
 public:
  Tls() = default;
  Tls(const Tls&) = delete;
  Tls& operator=(const Tls&) = delete;
  ~Tls();

  /// Accepts only the server certificate with this SHA-256. `connection` stays
  /// valid as long as this object.
  bool start(ngtcp2_crypto_conn_ref& connection, const std::string& host, const Sha256& certificate);

  /// What `ngtcp2_conn_set_tls_native_handle` takes.
  void* native_handle() const { return context_; }

  bool rejected_certificate() const;

 private:
  Sha256 certificate_{};
  ngtcp2_crypto_ossl_ctx* context_ = nullptr;
};

}  // namespace chomu
