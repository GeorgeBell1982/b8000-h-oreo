#pragma once

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace offline {
using Jobs = std::deque<std::function<void()>>;
using Status = cdm::FileIOClient::Status;
constexpr size_t kMaxRecord = 512 * 1024;

inline bool AppUid(uid_t uid) {
  const auto app = uid % 100000;
  return app >= 10000 && app < 20000;
}

inline bool ValidName(const std::string& name) {
  return !name.empty() && name.size() <= 240 && name[0] != '_' &&
      name != "." && name != ".." &&
      name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")
          == std::string::npos;
}

inline bool PrivateDirectory(const std::string& path) {
  if (mkdir(path.c_str(), 0700) && errno != EEXIST) return false;
  struct stat info{};
  return lstat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode) &&
      info.st_uid == getuid() && (info.st_mode & 0777) == 0700;
}

inline std::string AppDirectory(uid_t uid) {
  if (!AppUid(uid)) return {};
  const std::string root = "/home/playback/.b8000-offline";
  const auto path = root + "/" + std::to_string(uid);
  if (!PrivateDirectory(root) || !PrivateDirectory(path)) return {};
  return path;
}

inline bool ReadRecord(const std::string& path, std::vector<uint8_t>& data) {
  wire::Socket file(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (!file) return errno == ENOENT;
  struct stat info{};
  if (fstat(file.fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != getuid() ||
      (info.st_mode & 0077) != 0 || info.st_size < 0 ||
      static_cast<uint64_t>(info.st_size) > kMaxRecord) return false;
  data.resize(info.st_size);
  size_t offset = 0;
  while (offset < data.size()) {
    const auto count = read(file.fd, data.data() + offset, data.size() - offset);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    offset += count;
  }
  return true;
}

inline bool WriteRecord(const std::string& path, const uint8_t* data, size_t size) {
  if (size > kMaxRecord || (size && !data)) return false;
  const auto stem = path.substr(0, path.rfind('/')) + "/_record.XXXXXX";
  std::vector<char> temporary(stem.begin(), stem.end());
  temporary.push_back('\0');
  wire::Socket file(mkostemp(temporary.data(), O_CLOEXEC));
  if (!file) return false;
  size_t offset = 0;
  while (offset < size) {
    const auto count = write(file.fd, data + offset, size - offset);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) break;
    offset += count;
  }
  if (offset != size || fsync(file.fd) || rename(temporary.data(), path.c_str())) {
    unlink(temporary.data());
    return false;
  }
  wire::Socket directory(open(path.substr(0, path.rfind('/')).c_str(),
                              O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  return directory && fsync(directory.fd) == 0;
}

inline std::string KeySetPath(const std::string& directory, const uint8_t* token) {
  constexpr char hex[] = "0123456789abcdef";
  std::string path = directory + "/_license.";
  for (size_t i = 0; i < wire::kKeySetSize; ++i) {
    path.push_back(hex[token[i] >> 4]);
    path.push_back(hex[token[i] & 15]);
  }
  return path;
}

inline bool NewKeySet(const std::string& directory, const std::string& session,
                      std::vector<uint8_t>& token) {
  wire::Socket entropy(open("/dev/urandom", O_RDONLY | O_CLOEXEC));
  token.resize(wire::kKeySetSize);
  if (!entropy || read(entropy.fd, token.data(), token.size()) !=
                      static_cast<ssize_t>(token.size())) return false;
  return WriteRecord(KeySetPath(directory, token.data()),
                     reinterpret_cast<const uint8_t*>(session.data()), session.size());
}

class File final : public cdm::FileIO {
 public:
  File(cdm::FileIOClient* client, Jobs& jobs, std::string directory)
      : client_(client), jobs_(jobs), directory_(std::move(directory)) {}

  void Open(const char* bytes, uint32_t size) override {
    Status status = Status::kError;
    if (bytes && size <= 240 && path_.empty()) {
      const std::string name(bytes, size);
      if (ValidName(name)) {
        const std::string path = directory_ + "/" + name;
        auto lock = std::make_unique<wire::Socket>(
            open((directory_ + "/_lock." + name).c_str(),
                 O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (*lock) {
          if (flock(lock->fd, LOCK_EX | LOCK_NB) == 0) {
            path_ = path;
            file_lock_ = std::move(lock);
            status = Status::kSuccess;
          } else if (errno == EWOULDBLOCK) {
            status = Status::kInUse;
          }
        }
      }
    }
    Post([this, status] { client_->OnOpenComplete(status); });
  }

  void Read() override {
    if (pending_) {
      Post([this] { client_->OnReadComplete(Status::kInUse, nullptr, 0); });
      return;
    }
    pending_ = true;
    Post([this] {
      std::vector<uint8_t> bytes;
      const bool ok = !path_.empty() && ReadRecord(path_, bytes);
      pending_ = false;
      client_->OnReadComplete(ok ? Status::kSuccess : Status::kError,
                              ok && !bytes.empty() ? bytes.data() : nullptr,
                              ok ? bytes.size() : 0);
    });
  }

  void Write(const uint8_t* data, uint32_t size) override {
    if (pending_) {
      Post([this] { client_->OnWriteComplete(Status::kInUse); });
      return;
    }
    const bool ok = !path_.empty() && WriteRecord(path_, data, size);
    pending_ = true;
    Post([this, ok] {
      pending_ = false;
      client_->OnWriteComplete(ok ? Status::kSuccess : Status::kError);
    });
  }

  void Close() override { delete this; }

 private:
  void Post(std::function<void()> action) {
    std::weak_ptr<int> alive = alive_;
    jobs_.push_back([alive, action = std::move(action)] {
      if (alive.lock()) action();
    });
  }

  cdm::FileIOClient* client_;
  Jobs& jobs_;
  std::string directory_;
  std::string path_;
  std::unique_ptr<wire::Socket> file_lock_;
  bool pending_ = false;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};
}  // namespace offline
