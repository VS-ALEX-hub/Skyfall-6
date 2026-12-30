// Network isolation (2026-12-08): the title runs as a console without a network cable.
//
// Why: this layer passed Winsock and WinHTTP straight to Windows, so the title could reach real online
// services from this machine, against the project's rules (no Xbox Live / Store / live services).
// The private reference emulator, which reaches the world on this title, models an unplugged console
// (behavioural fact; no code taken), and the title's loading screen was observed waiting with a thread
// in Winsock.
//
// What: name lookups other than localhost and IP literals fail as without a network
// (WSAHOST_NOT_FOUND); connections and datagram sends to anything but loopback fail with
// WSAENETUNREACH; a bind to all interfaces is narrowed to loopback; WinHttpConnect to a host that is not
// loopback fails with ERROR_WINHTTP_CANNOT_CONNECT, so no request can exist for one. Each refused
// destination is logged once (host or address only, never data). GDK_NETWORK=host turns it off.

#include "hle/shim_registry.h"
#include "common/log.h"
#include "common/strings.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <set>
#include <string>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")

namespace gdk::hle::net {
namespace {

bool isolated() {
  static const bool on = [] {
    const char* v = std::getenv("GDK_NETWORK");
    return !(v && std::string(v) == "host");
  }();
  return on;
}
void log_once(const std::string& what) {
  static std::mutex m;
  static std::set<std::string> seen;
  std::lock_guard g(m);
  if (seen.size() < 256 && seen.insert(what).second) log::info("network isolation: {} (a console without a network cable; GDK_NETWORK=host to allow)", what);
}
bool loopback_name(const char* n) {
  if (!n) return true;
  std::string s(n);
  for (auto& c : s) c = char(tolower(c));
  return s == "localhost" || s == "::1" || s == "[::1]" || s.rfind("127.", 0) == 0;
}
bool ip_literal(const char* n) {
  if (!n) return false;
  in_addr a4;
  in6_addr a6;
  return inet_pton(AF_INET, n, &a4) == 1 || inet_pton(AF_INET6, n, &a6) == 1;
}
bool loopback_addr(const sockaddr* a, int len) {
  if (!a) return true;
  if (a->sa_family == AF_INET && len >= int(sizeof(sockaddr_in)))
    return (ntohl(reinterpret_cast<const sockaddr_in*>(a)->sin_addr.s_addr) >> 24) == 127;
  if (a->sa_family == AF_INET6 && len >= int(sizeof(sockaddr_in6))) {
    const auto& b = reinterpret_cast<const sockaddr_in6*>(a)->sin6_addr;
    static const in6_addr lo = IN6ADDR_LOOPBACK_INIT;
    return std::memcmp(&b, &lo, sizeof lo) == 0;
  }
  return false;
}
std::string addr_text(const sockaddr* a, int len) {
  char buf[INET6_ADDRSTRLEN] = "?";
  if (a && a->sa_family == AF_INET && len >= int(sizeof(sockaddr_in))) {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(a)->sin_addr, buf, sizeof buf);
    return std::format("{}:{}", buf, ntohs(reinterpret_cast<const sockaddr_in*>(a)->sin_port));
  }
  if (a && a->sa_family == AF_INET6 && len >= int(sizeof(sockaddr_in6))) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(a)->sin6_addr, buf, sizeof buf);
    return std::format("[{}]:{}", buf, ntohs(reinterpret_cast<const sockaddr_in6*>(a)->sin6_port));
  }
  return std::format("family {}", a ? a->sa_family : -1);
}

INT WSAAPI ip_getaddrinfo(PCSTR node, PCSTR service, const ADDRINFOA* hints, PADDRINFOA* res) {
  if (isolated() && node && !loopback_name(node) && !ip_literal(node)) {
    log_once(std::format("name lookup of \"{}\" refused", node));
    if (res) *res = nullptr;
    WSASetLastError(WSAHOST_NOT_FOUND);
    return WSAHOST_NOT_FOUND;
  }
  return getaddrinfo(node, service, hints, res);
}
INT WSAAPI ip_GetAddrInfoW(PCWSTR node, PCWSTR service, const ADDRINFOW* hints, PADDRINFOW* res) {
  if (isolated() && node) {
    const std::string n = to_utf8(node);
    if (!loopback_name(n.c_str()) && !ip_literal(n.c_str())) {
      log_once(std::format("name lookup of \"{}\" refused", n));
      if (res) *res = nullptr;
      WSASetLastError(WSAHOST_NOT_FOUND);
      return WSAHOST_NOT_FOUND;
    }
  }
  return GetAddrInfoW(node, service, hints, res);
}
hostent* WSAAPI ip_gethostbyname(const char* name) {
  if (isolated() && name && !loopback_name(name) && !ip_literal(name)) {
    log_once(std::format("name lookup of \"{}\" refused", name));
    WSASetLastError(WSAHOST_NOT_FOUND);
    return nullptr;
  }
#pragma warning(suppress : 4996)
  return gethostbyname(name);
}
int WSAAPI ip_connect(SOCKET s, const sockaddr* a, int len) {
  if (isolated() && !loopback_addr(a, len)) {
    log_once("connect to " + addr_text(a, len) + " refused");
    WSASetLastError(WSAENETUNREACH);
    return SOCKET_ERROR;
  }
  return connect(s, a, len);
}
int WSAAPI ip_sendto(SOCKET s, const char* buf, int n, int flags, const sockaddr* to, int len) {
  if (isolated() && to && !loopback_addr(to, len)) {
    log_once("datagram to " + addr_text(to, len) + " refused");
    WSASetLastError(WSAENETUNREACH);
    return SOCKET_ERROR;
  }
  return sendto(s, buf, n, flags, to, len);
}
int WSAAPI ip_bind(SOCKET s, const sockaddr* a, int len) {
  if (isolated() && a && a->sa_family == AF_INET && len >= int(sizeof(sockaddr_in)) &&
      reinterpret_cast<const sockaddr_in*>(a)->sin_addr.s_addr == htonl(INADDR_ANY)) {
    sockaddr_in lo = *reinterpret_cast<const sockaddr_in*>(a);
    lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    log_once("bind to all interfaces narrowed to loopback");
    return bind(s, reinterpret_cast<const sockaddr*>(&lo), sizeof lo);
  }
  if (isolated() && a && a->sa_family == AF_INET6 && len >= int(sizeof(sockaddr_in6))) {
    sockaddr_in6 lo = *reinterpret_cast<const sockaddr_in6*>(a);
    static const in6_addr any = IN6ADDR_ANY_INIT;
    if (std::memcmp(&lo.sin6_addr, &any, sizeof any) == 0) {
      lo.sin6_addr = IN6ADDR_LOOPBACK_INIT;
      log_once("bind to all interfaces (IPv6) narrowed to loopback");
      return bind(s, reinterpret_cast<const sockaddr*>(&lo), sizeof lo);
    }
  }
  return bind(s, a, len);
}
HINTERNET WINAPI ip_WinHttpConnect(HINTERNET session, LPCWSTR server, INTERNET_PORT port, DWORD reserved) {
  if (isolated()) {
    const std::string n = server ? to_utf8(server) : std::string();
    if (!loopback_name(n.c_str())) {
      log_once(std::format("WinHTTP connection to \"{}\" port {} refused", n, port));
      SetLastError(ERROR_WINHTTP_CANNOT_CONNECT);
      return nullptr;
    }
  }
  return WinHttpConnect(session, server, port, reserved);
}

}  // namespace

GDK_HLE_REGISTER {
  r.add_interposer("getaddrinfo", &ip_getaddrinfo);
  r.add_interposer("GetAddrInfoW", &ip_GetAddrInfoW);
  r.add_interposer("gethostbyname", &ip_gethostbyname);
  r.add_interposer("connect", &ip_connect);
  r.add_interposer("sendto", &ip_sendto);
  r.add_interposer("bind", &ip_bind);
  r.add_interposer("WinHttpConnect", &ip_WinHttpConnect);
};

}  // namespace gdk::hle::net
