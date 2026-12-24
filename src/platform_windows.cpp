// The clock, random bytes, time zone and UDP socket on Windows 10 and later.
#ifdef _WIN32
// This comes first, because it includes Winsock in the way ngtcp2 needs it.
#include "platform.hpp"

#include <bcrypt.h>
#include <mswsock.h>

#include <chrono>
#include <cstdlib>
#include <string_view>

// Some Windows headers lack these.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef SIO_UDP_NETRESET
#define SIO_UDP_NETRESET _WSAIOW(IOC_VENDOR, 15)
#endif

namespace chomu {
namespace {

/// How much may arrive between two frames. Windows keeps only 64 KiB unless
/// asked.
constexpr int kReceiveBuffer = 1024 * 1024;

/// Winsock needs this once. It lasts as long as the program.
bool start_sockets() {
  static const bool started = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return started;
}

/// Windows names its zones in its own way. Its ICU library knows the IANA
/// name. Windows 10 has that library from version 1903 on.
std::string find_time_zone() {
  using Zone = int32_t(__cdecl*)(char16_t* out, int32_t capacity, int* error);
  HMODULE icu = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  Zone zone = icu ? reinterpret_cast<Zone>(GetProcAddress(icu, "ucal_getDefaultTimeZone")) : nullptr;
  char16_t wide[64];
  int error = 0;
  int32_t size = zone ? zone(wide, static_cast<int32_t>(sizeof(wide) / sizeof(wide[0])), &error) : 0;
  if (error > 0 || size <= 0 || size > 64) return {};
  constexpr std::string_view allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-_/";
  std::string name;
  for (int32_t i = 0; i < size; i++) {
    if (wide[i] > 127 || allowed.find(static_cast<char>(wide[i])) == allowed.npos) return {};
    name += static_cast<char>(wide[i]);
  }
  // ICU says "Etc/Unknown" for a zone that it cannot place.
  return name == "Etc/Unknown" ? std::string() : name;
}

}  // namespace

ngtcp2_tstamp now() {
  auto time = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<ngtcp2_tstamp>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count());
}

void fill_random(uint8_t* out, size_t size) {
  // It fails only on a broken system, where no connection could be safe.
  if (BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) std::abort();
}

std::string time_zone() {
  // Loading the library takes a moment, so it happens once.
  static const std::string zone = find_time_zone();
  return zone;
}

UdpSocket::~UdpSocket() {
  if (socket_ != -1) ::closesocket(static_cast<SOCKET>(socket_));
}

bool UdpSocket::connect(const std::string& host, const std::string& port) {
  if (!start_sockets()) return false;
  addrinfo hints{}, *addresses = nullptr;
  hints.ai_socktype = SOCK_DGRAM;
  // The local Chomu server listens on ::1 only.
  const char* name = host == "localhost" ? "::1" : host.c_str();
  if (getaddrinfo(name, port.c_str(), &hints, &addresses) != 0) return false;
  bool connected = false;
  // This takes the first address that has a route, IPv6 or IPv4. It cannot
  // tell whether a server is there.
  for (addrinfo* address = addresses; address && !connected; address = address->ai_next) {
    SOCKET candidate = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    if (candidate == INVALID_SOCKET) continue;
    ngtcp2_path_storage_zero(&path_);
    ngtcp2_addr& local = path_.path.local;
    local.addrlen = static_cast<ngtcp2_socklen>(sizeof(path_.local_addrbuf));
    u_long on = 1;
    connected = ::connect(candidate, address->ai_addr, static_cast<int>(address->ai_addrlen)) == 0 &&
                ioctlsocket(candidate, FIONBIO, &on) == 0 && getsockname(candidate, local.addr, &local.addrlen) == 0;
    if (!connected) {
      ::closesocket(candidate);
      continue;
    }
    // Without these, one packet that the network refuses makes later calls
    // fail. QUIC has its own timers for a server that is gone.
    BOOL report = FALSE;
    DWORD ignored = 0;
    WSAIoctl(candidate, SIO_UDP_CONNRESET, &report, sizeof(report), nullptr, 0, &ignored, nullptr, nullptr);
    WSAIoctl(candidate, SIO_UDP_NETRESET, &report, sizeof(report), nullptr, 0, &ignored, nullptr, nullptr);
    // A QUIC packet must arrive whole or not at all.
    DWORD whole = 1;
    bool v6 = address->ai_family == AF_INET6;
    setsockopt(candidate, v6 ? IPPROTO_IPV6 : IPPROTO_IP, v6 ? IPV6_DONTFRAG : IP_DONTFRAGMENT,
               reinterpret_cast<const char*>(&whole), sizeof(whole));
    setsockopt(candidate, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&kReceiveBuffer), sizeof(kReceiveBuffer));
    ngtcp2_addr_copy_byte(&path_.path.remote, address->ai_addr, static_cast<ngtcp2_socklen>(address->ai_addrlen));
    socket_ = static_cast<intptr_t>(candidate);
  }
  freeaddrinfo(addresses);
  return connected;
}

void UdpSocket::send(ByteView packet) {
  ::send(static_cast<SOCKET>(socket_), reinterpret_cast<const char*>(packet.data), static_cast<int>(packet.size), 0);
}

size_t UdpSocket::receive(uint8_t* buffer, size_t size) {
  int received = ::recv(static_cast<SOCKET>(socket_), reinterpret_cast<char*>(buffer), static_cast<int>(size), 0);
  return received > 0 ? static_cast<size_t>(received) : 0;
}

}  // namespace chomu
#endif
