// The clock, random bytes, time zone and UDP socket on macOS, iOS, Linux and
// Android.
#ifndef _WIN32
#include <fcntl.h>
#include <netdb.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <string_view>

#include "platform.hpp"

namespace chomu {

ngtcp2_tstamp now() {
  auto time = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<ngtcp2_tstamp>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count());
}

void fill_random(uint8_t* out, size_t size) {
  while (size > 0) {
    // One call gives at most 256 bytes. It fails only on a broken system,
    // where no connection could be safe.
    size_t count = std::min(size, size_t{256});
    if (getentropy(out, count) != 0) std::abort();
    out += count;
    size -= count;
  }
}

std::string time_zone() {
  // The system's zone is a link into a folder of zone files. Android has no
  // such link, so its zone stays unknown.
  char target[PATH_MAX];
  ssize_t size = readlink("/etc/localtime", target, sizeof(target));
  constexpr std::string_view folder = "/zoneinfo/";
  std::string_view path(target, size > 0 ? static_cast<size_t>(size) : 0);
  size_t at = path.find(folder);
  if (at == path.npos) return {};
  std::string_view name = path.substr(at + folder.size());
  constexpr std::string_view allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-_/";
  return name.find_first_not_of(allowed) == name.npos ? std::string(name) : std::string();
}

UdpSocket::~UdpSocket() {
  if (socket_ >= 0) ::close(static_cast<int>(socket_));
}

bool UdpSocket::connect(const std::string& host, const std::string& port) {
  addrinfo hints{}, *addresses = nullptr;
  hints.ai_socktype = SOCK_DGRAM;
  // The local Chomu server listens on ::1, but macOS finds 127.0.0.1 first.
  const char* name = host == "localhost" ? "::1" : host.c_str();
  if (getaddrinfo(name, port.c_str(), &hints, &addresses) != 0) return false;
  bool connected = false;
  // This takes the first address that has a route. It cannot tell whether a
  // server is there.
  for (addrinfo* address = addresses; address && !connected; address = address->ai_next) {
    int candidate = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    if (candidate < 0) continue;
    ngtcp2_path_storage_zero(&path_);
    ngtcp2_addr& local = path_.path.local;
    local.addrlen = sizeof(path_.local_addrbuf);
    connected = ::connect(candidate, address->ai_addr, address->ai_addrlen) == 0 &&
                fcntl(candidate, F_SETFL, O_NONBLOCK) == 0 &&
                getsockname(candidate, local.addr, &local.addrlen) == 0;
    if (!connected) {
      ::close(candidate);
      continue;
    }
    ngtcp2_addr_copy_byte(&path_.path.remote, address->ai_addr, address->ai_addrlen);
    socket_ = candidate;
  }
  freeaddrinfo(addresses);
  return connected;
}

void UdpSocket::send(ByteView packet) { ::send(static_cast<int>(socket_), packet.data, packet.size, 0); }

size_t UdpSocket::receive(uint8_t* buffer, size_t size) {
  ssize_t received = ::recv(static_cast<int>(socket_), buffer, size, 0);
  return received > 0 ? static_cast<size_t>(received) : 0;
}

}  // namespace chomu
#endif
