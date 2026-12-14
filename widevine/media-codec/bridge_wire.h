#pragma once
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace wire {
constexpr char kName[] = "b8000-wv-media-codec-v2";
constexpr uid_t kMediaUid = 1013;
constexpr uid_t kWorkerUid = 29001;
constexpr size_t kMaxBody = 2 * 1024 * 1024;
enum Command : uint32_t { Request = 1, Response = 2, Close = 3, Decrypt = 4, ConfigureVideo = 5, DecodeVideo = 6, DrainVideo = 7, ResetVideo = 8, ClearVideo = 9, StopVideo = 10 };
enum OfflineCommand : uint32_t {
  RequestOffline = 11, RestoreOffline = 12, ReleaseOffline = 13,
  OfflineStatus = 14, RemoveOffline = 15
};
constexpr size_t kKeySetSize = 16;

class Socket {
 public:
  explicit Socket(int descriptor) : fd(descriptor) {}
  ~Socket() { if (fd >= 0) close(fd); }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  explicit operator bool() const { return fd >= 0; }
  const int fd;
};

inline socklen_t Address(sockaddr_un& address) {
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path + 1, kName, sizeof(kName) - 1);
  return offsetof(sockaddr_un, sun_path) + sizeof(kName);
}

inline bool PeerIs(int fd, uid_t expected) {
  ucred peer{};
  socklen_t size = sizeof(peer);
  return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 &&
         size == sizeof(peer) && peer.uid == expected;
}

inline bool SetTimeout(int fd, int seconds) {
  timeval timeout{seconds, 0};
  return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
         setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
}

inline bool Write(int fd, const void* input, size_t size) {
  const auto* data = static_cast<const uint8_t*>(input);
  while (size) {
    const auto count = send(fd, data, size, MSG_NOSIGNAL);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    data += count;
    size -= count;
  }
  return true;
}

inline bool Read(int fd, void* output, size_t size) {
  auto* data = static_cast<uint8_t*>(output);
  while (size) {
    const auto count = recv(fd, data, size, 0);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    data += count;
    size -= count;
  }
  return true;
}

inline bool Send(int fd, uint32_t op, const uint8_t* body, size_t size) {
  if (size > kMaxBody) return false;
  const uint32_t header[] = {op, static_cast<uint32_t>(size)};
  return Write(fd, header, sizeof(header)) && Write(fd, body, size);
}

inline bool Send(int fd, bool ok, const std::vector<uint8_t>& body = {}) {
  return Send(fd, ok ? 1 : 0, body.data(), body.size());
}

inline bool Receive(int fd, uint32_t& op, std::vector<uint8_t>& body) {
  uint32_t header[2]{};
  if (!Read(fd, header, sizeof(header)) || header[1] > kMaxBody) return false;
  op = header[0];
  body.resize(header[1]);
  return Read(fd, body.data(), body.size());
}
}  // namespace wire
