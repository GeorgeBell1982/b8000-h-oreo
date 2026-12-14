#include "content_decryption_module.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
using Module = cdm::ContentDecryptionModule_10;
#include "bridge_wire.h"
class MediaBuffer final : public cdm::Buffer {
 public:
  explicit MediaBuffer(uint32_t capacity) : bytes_(capacity) {}
  void Destroy() override { delete this; }
  uint32_t Capacity() const override { return bytes_.size(); }
  uint8_t* Data() override { return bytes_.data(); }
  void SetSize(uint32_t size) override { size_ = size <= Capacity() ? size : 0; }
  uint32_t Size() const override { return size_; }
 private:
  std::vector<uint8_t> bytes_;
  uint32_t size_ = 0;
};

class DecryptedMedia final : public cdm::DecryptedBlock {
 public:
  ~DecryptedMedia() override { if (buffer_) buffer_->Destroy(); }
  void SetDecryptedBuffer(cdm::Buffer* buffer) override {
    if (buffer_) buffer_->Destroy();
    buffer_ = buffer;
  }
  cdm::Buffer* DecryptedBuffer() override { return buffer_; }
  void SetTimestamp(int64_t timestamp) override { timestamp_ = timestamp; }
  int64_t Timestamp() const override { return timestamp_; }
 private:
  cdm::Buffer* buffer_ = nullptr;
  int64_t timestamp_ = 0;
};



class SessionProbe final : public cdm::Host_10 {
 public:
  void* GetInterface(int version) {
    return version == kVersion ? static_cast<cdm::Host_10*>(this) : nullptr;
  }

  void Attach(Module* module) { module_ = module; }

  template <typename Condition>
  bool Await(Condition done) {
    const auto deadline = Clock::now() + std::chrono::seconds(8);
    while (!done() && !failed_ && Clock::now() < deadline) {
      if (timers_.empty()) {
        std::this_thread::sleep_until(deadline);
        break;
      }
      auto next = std::min_element(timers_.begin(), timers_.end(),
          [](const Timer& a, const Timer& b) { return a.due < b.due; });
      if (next->due > deadline) break;
      const Timer timer = *next;
      timers_.erase(next);
      std::this_thread::sleep_until(timer.due);
      module_->TimerExpired(timer.context);
    }
    return done() && !failed_;
  }

  bool initialized() const { return initialized_; }
  bool session_ready() const { return !session_.empty() && license_request_; }
  bool closed() const { return closed_; }
  bool session_exists() const { return !session_.empty(); }
  bool accepted() const { return accepted_; }
  bool usable() const { return usable_; }
  bool HasUsableKey(const uint8_t* id) const {
    return std::any_of(usable_ids_.begin(), usable_ids_.end(), [id](const auto& item) {
      return item.size() == 16 && !std::memcmp(item.data(), id, 16);
    });
  }
  const std::vector<uint8_t>& request() const { return request_; }

  void Update(const std::vector<uint8_t>& response) {
    accepted_ = false;
    module_->UpdateSession(3, session_.data(), session_.size(), response.data(), response.size());
  }

  void Close() {
    if (!session_.empty()) module_->CloseSession(2, session_.data(), session_.size());
  }

 private:
  struct Timer { Clock::time_point due; void* context; };

  cdm::Buffer* Allocate(uint32_t capacity) override {
    return capacity <= wire::kMaxBody ? new MediaBuffer(capacity) : nullptr;
  }
  void SetTimer(int64_t delay, void* context) override {
    timers_.push_back({Clock::now() + std::chrono::milliseconds(delay), context});
  }
  cdm::Time GetCurrentWallTime() override {
    return std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
  }
  void OnInitialized(bool success) override {
    initialized_ = success;
    failed_ = !success;
    std::printf("CDM initialized=%d\n", success);
  }
  void OnResolveKeyStatusPromise(uint32_t, cdm::KeyStatus) override {}
  void OnResolveNewSessionPromise(uint32_t id, const char* session, uint32_t size) override {
    if (id == 1 && size) session_.assign(session, size);
    std::printf("CDM session created=%d\n", !session_.empty());
  }
  void OnResolvePromise(uint32_t id) override {
    if (id == 2) closed_ = true;
    if (id == 3) accepted_ = true;
  }
  void OnRejectPromise(uint32_t id, cdm::Exception exception, uint32_t code,
                       const char*, uint32_t) override {
    failed_ = true;
    std::printf("CDM rejected promise=%u exception=%d code=%u\n", id, exception, code);
  }
  void OnSessionMessage(const char*, uint32_t, cdm::MessageType type,
                        const char* message, uint32_t size) override {
    license_request_ = type == cdm::kLicenseRequest && size != 0;
    std::printf("CDM request type=%d bytes=%u\n", type, size);
    if (license_request_ && size <= 256 * 1024) request_.assign(message, message + size);
    else failed_ = true;
  }
  void OnSessionKeysChange(const char*, uint32_t, bool,
                           const cdm::KeyInformation* keys, uint32_t count) override {
    usable_ids_.clear();
    for (uint32_t index = 0; index < count; ++index) {
      if (keys[index].status == cdm::kUsable && keys[index].key_id_size == 16) {
        usable_ids_.emplace_back(keys[index].key_id, keys[index].key_id + keys[index].key_id_size);
      }
    }
    usable_ = !usable_ids_.empty();
    std::printf("CDM usable key IDs=%zu\n", usable_ids_.size());
  }
  void OnExpirationChange(const char*, uint32_t, cdm::Time) override {}
  void OnSessionClosed(const char*, uint32_t) override {}
  void SendPlatformChallenge(const char*, uint32_t, const char*, uint32_t) override {
    std::puts("CDM requested a platform challenge outside probe scope");
    failed_ = true;
  }
  void EnableOutputProtection(uint32_t) override { failed_ = true; }
  void QueryOutputProtectionStatus() override { failed_ = true; }
  void OnDeferredInitializationDone(cdm::StreamType, cdm::Status) override {}
  cdm::FileIO* CreateFileIO(cdm::FileIOClient*) override { return nullptr; }
  void RequestStorageId(uint32_t) override { failed_ = true; }

  Module* module_ = nullptr;
  bool initialized_ = false;
  bool license_request_ = false;
  bool closed_ = false;
  bool failed_ = false;
  bool accepted_ = false;
  bool usable_ = false;
  std::vector<uint8_t> request_;
  std::vector<std::vector<uint8_t>> usable_ids_;
  std::string session_;
  std::vector<Timer> timers_;
};

static void* GetHost(int version, void* context) {
  return static_cast<SessionProbe*>(context)->GetInterface(version);
}

static bool DecryptSample(int fd, Module& module, const std::vector<uint8_t>& packet) {
  uint32_t count{};
  if (packet.size() < 36) return wire::Send(fd, false);
  std::memcpy(&count, packet.data() + 32, sizeof(count));
  if (!count || count > 128) return wire::Send(fd, false);
  std::vector<cdm::SubsampleEntry> subs(count);
  const size_t header_size = 36 + count * sizeof(subs[0]);
  if (header_size >= packet.size()) return wire::Send(fd, false);
  std::memcpy(subs.data(), packet.data() + 36, count * sizeof(subs[0]));
  uint64_t sample_size = 0;
  for (const auto& sub : subs) sample_size += uint64_t(sub.clear_bytes) + sub.cipher_bytes;
  if (sample_size != packet.size() - header_size) return wire::Send(fd, false);

  cdm::InputBuffer_2 input{};
  input.data = packet.data() + header_size;
  input.data_size = sample_size;
  input.encryption_scheme = cdm::EncryptionScheme::kCenc;
  input.key_id = packet.data();
  input.key_id_size = 16;
  input.iv = packet.data() + 16;
  input.iv_size = 16;
  input.subsamples = subs.data();
  input.num_subsamples = count;
  DecryptedMedia output;
  const auto status = module.Decrypt(input, &output);
  auto* bytes = output.DecryptedBuffer();
  if (status != cdm::kSuccess || !bytes || bytes->Size() != sample_size) {
    std::printf("CDM decrypt failed, status=%u\n", status);
    return wire::Send(fd, false);
  }
  return wire::Send(fd, 1, bytes->Data(), bytes->Size());
}

static bool HandleSession(int fd, decltype(&CreateCdmInstance) create) {
  SessionProbe host;
  constexpr char key_system[] = "com.widevine.alpha";
  std::unique_ptr<Module, void(*)(Module*)> module(
      static_cast<Module*>(create(Module::kVersion, key_system, sizeof(key_system) - 1, GetHost, &host)),
      [](Module* cdm) { if (cdm) cdm->Destroy(); });
  if (!module) return wire::Send(fd, false);
  host.Attach(module.get());
  module->Initialize(false, false, false);
  if (!host.Await([&] { return host.initialized(); })) return wire::Send(fd, false);
  if (!wire::Send(fd, true)) return false;

  uint32_t op;
  std::vector<uint8_t> body;
  while (wire::Receive(fd, op, body)) {
    switch (op) {
      case wire::Request:
        if (body.size() < 32 || std::memcmp(body.data() + 4, "pssh", 4) ||
            host.session_exists()) return wire::Send(fd, false);
        module->CreateSessionAndGenerateRequest(1, cdm::kTemporary, cdm::kCenc,
                                               body.data(), body.size());
        if (!host.Await([&] { return host.session_ready(); })) return wire::Send(fd, false);
        if (!wire::Send(fd, true, host.request())) return false;
        break;
      case wire::Response:
        if (!host.session_exists() || body.empty()) return wire::Send(fd, false);
        host.Update(body);
        if (!wire::Send(fd, host.Await([&] { return host.accepted(); }) && host.usable())) return false;
        break;
      case wire::Decrypt:
        if (body.size() >= 16 && !host.HasUsableKey(body.data())) {
          std::puts("Android sample key ID does not match a licensed usable ID");
          if (!wire::Send(fd, false)) return false;
        } else if (!host.usable() || !DecryptSample(fd, *module, body)) return false;
        break;
      case wire::Close:
        host.Close();
        return wire::Send(fd, !host.session_exists() || host.Await([&] { return host.closed(); }));
      default:
        return wire::Send(fd, false);
    }
  }
  return false;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc != 2 || getuid() != wire::kWorkerUid) return 2;
  void* library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!library) {
    std::fprintf(stderr, "CDM load failed: %s\n", dlerror());
    return 3;
  }
  auto init = reinterpret_cast<decltype(&InitializeCdmModule_4)>(dlsym(library, "InitializeCdmModule_4"));
  auto create = reinterpret_cast<decltype(&CreateCdmInstance)>(dlsym(library, "CreateCdmInstance"));
  if (!init || !create) return 3;
  init();

  wire::Socket listener(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  sockaddr_un address{};
  const auto size = wire::Address(address);
  if (!listener || bind(listener.fd, reinterpret_cast<sockaddr*>(&address), size) ||
      listen(listener.fd, 2)) {
    std::perror("bridge socket");
    return 4;
  }
  std::puts("Widevine worker listening");
  while (true) {
    wire::Socket client(accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC));
    if (!client) {
      if (errno == EINTR) continue;
      return 4;
    }
    if (wire::PeerIs(client.fd, wire::kMediaUid) && wire::SetTimeout(client.fd, 20)) {
      HandleSession(client.fd, create);
    }
  }
}
