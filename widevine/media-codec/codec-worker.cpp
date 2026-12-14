#include "content_decryption_module.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <charconv>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <poll.h>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
using Module = cdm::ContentDecryptionModule_10;
#include "bridge_wire.h"
#include "OfflineStorage.h"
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

class SessionProbe final : public cdm::Host_10 {
 public:
  explicit SessionProbe(std::string directory) : directory_(std::move(directory)) {}
  void* GetInterface(int version) {
    return version == kVersion ? static_cast<cdm::Host_10*>(this) : nullptr;
  }

  void Attach(Module* module) { module_ = module; }

  template <typename Condition>
  bool Await(Condition done) {
    const auto deadline = Clock::now() + std::chrono::seconds(8);
    ReplyToOutputQuery();
    while (!failed_ && Clock::now() < deadline) {
      if (RunJob()) {
        ReplyToOutputQuery();
        continue;
      }
      if (done()) break;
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
      ReplyToOutputQuery();
    }
    return done() && !failed_;
  }

  void ReplyToOutputQuery() {
    if (!output_query_pending_) return;
    output_query_pending_ = false;
    module_->OnQueryOutputProtectionStatus(cdm::kQueryFailed, cdm::kLinkTypeNone,
                                           cdm::kProtectionNone);
  }

  bool WaitForCommand(int fd) {
    while (true) {
      ReplyToOutputQuery();
      if (RunJob()) continue;
      const auto now = Clock::now();
      auto next = std::min_element(timers_.begin(), timers_.end(),
          [](const Timer& a, const Timer& b) { return a.due < b.due; });
      if (next != timers_.end() && next->due <= now) {
        const auto timer = *next;
        timers_.erase(next);
        module_->TimerExpired(timer.context);
        continue;
      }
      int waitMillis = -1;
      if (next != timers_.end()) {
        const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(next->due - now).count();
        waitMillis = std::max<int64_t>(1, std::min<int64_t>(delay, 30000));
      }
      pollfd event{fd, POLLIN, 0};
      const int result = poll(&event, 1, waitMillis);
      if (result > 0) return (event.revents & POLLIN) != 0;
      if (result < 0 && errno != EINTR) return false;
    }
  }

  bool initialized() const { return initialized_; }
  bool session_ready() const { return !session_.empty() && license_request_; }
  bool closed() const { return closed_; }
  bool session_exists() const { return !session_.empty(); }
  bool accepted() const { return accepted_; }
  bool keys_reported() const { return keys_reported_; }
  bool usable() const { return usable_; }
  bool HasUsableKey(const uint8_t* id) const {
    return std::any_of(usable_ids_.begin(), usable_ids_.end(), [id](const auto& item) {
      return item.size() == 16 && !std::memcmp(item.data(), id, 16);
    });
  }
  const std::vector<uint8_t>& request() const { return request_; }
  const std::string& session() const { return session_; }
  bool removed() const { return removed_; }
  int64_t RemainingSeconds() {
    const auto remaining = expiration_ - GetCurrentWallTime();
    if (!std::isfinite(remaining) || expiration_ == 0) return -1;
    return remaining > 0 ? static_cast<int64_t>(remaining) : 0;
  }

  void Remove() {
    expected_message_ = cdm::kLicenseRelease;
    license_request_ = false;
    request_.clear();
    module_->RemoveSession(4, session_.data(), session_.size());
  }
  void ExpectRelease() { expected_message_ = cdm::kLicenseRelease; }

  void Update(const std::vector<uint8_t>& response) {
    accepted_ = false;
    keys_reported_ = false;
    module_->UpdateSession(3, session_.data(), session_.size(), response.data(), response.size());
  }

  void Close() {
    if (!session_.empty()) module_->CloseSession(2, session_.data(), session_.size());
  }

 private:
  struct Timer { Clock::time_point due; void* context; };
  bool RunJob() {
    if (jobs_.empty()) return false;
    auto job = std::move(jobs_.front());
    jobs_.pop_front();
    job();
    return true;
  }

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
    if (id == 4) removed_ = true;
  }
  void OnRejectPromise(uint32_t id, cdm::Exception exception, uint32_t code,
                       const char*, uint32_t) override {
    failed_ = true;
    std::printf("CDM rejected promise=%u exception=%d code=%u\n", id, exception, code);
  }
  void OnSessionMessage(const char*, uint32_t, cdm::MessageType type,
                        const char* message, uint32_t size) override {
    license_request_ = type == expected_message_ && size != 0;
    std::printf("CDM request type=%d bytes=%u\n", type, size);
    if (license_request_ && size <= 256 * 1024) request_.assign(message, message + size);
    else failed_ = true;
  }
  void OnSessionKeysChange(const char*, uint32_t, bool,
                           const cdm::KeyInformation* keys, uint32_t count) override {
    keys_reported_ = true;
    usable_ids_.clear();
    for (uint32_t index = 0; index < count; ++index) {
      if (keys[index].status == cdm::kUsable && keys[index].key_id_size == 16) {
        usable_ids_.emplace_back(keys[index].key_id, keys[index].key_id + keys[index].key_id_size);
      }
    }
    usable_ = !usable_ids_.empty();
    std::printf("CDM usable keys=%zu of %u\n", usable_ids_.size(), count);
  }
  void OnExpirationChange(const char*, uint32_t, cdm::Time time) override { expiration_ = time; }
  void OnSessionClosed(const char*, uint32_t) override {}
  void SendPlatformChallenge(const char*, uint32_t, const char*, uint32_t) override {
    std::puts("CDM requested a platform challenge outside probe scope");
    failed_ = true;
  }
  void EnableOutputProtection(uint32_t) override { failed_ = true; }
  void QueryOutputProtectionStatus() override { output_query_pending_ = true; }
  void OnDeferredInitializationDone(cdm::StreamType, cdm::Status) override {}
  cdm::FileIO* CreateFileIO(cdm::FileIOClient* client) override {
    return directory_.empty() ? nullptr : new offline::File(client, jobs_, directory_);
  }
  void RequestStorageId(uint32_t version) override {
    jobs_.push_back([this, version] { module_->OnStorageId(version, nullptr, 0); });
  }

  Module* module_ = nullptr;
  const std::string directory_;
  offline::Jobs jobs_;
  bool initialized_ = false;
  bool license_request_ = false;
  bool closed_ = false;
  bool failed_ = false;
  bool accepted_ = false;
  bool keys_reported_ = false;
  bool removed_ = false;
  bool usable_ = false;
  bool output_query_pending_ = false;
  cdm::Time expiration_ = 0;
  cdm::MessageType expected_message_ = cdm::kLicenseRequest;
  std::vector<uint8_t> request_;
  std::vector<std::vector<uint8_t>> usable_ids_;
  std::string session_;
  std::vector<Timer> timers_;
};

static void* GetHost(int version, void* context) {
  return static_cast<SessionProbe*>(context)->GetInterface(version);
}

class CodecFrame final : public cdm::VideoFrame {
 public:
  ~CodecFrame() override { if (buffer_) buffer_->Destroy(); }
  void SetFormat(cdm::VideoFormat format) override { format_ = format; }
  cdm::VideoFormat Format() const override { return format_; }
  void SetSize(cdm::Size size) override { size_ = size; }
  cdm::Size Size() const override { return size_; }
  void SetFrameBuffer(cdm::Buffer* buffer) override {
    if (buffer_) buffer_->Destroy();
    buffer_ = buffer;
  }
  cdm::Buffer* FrameBuffer() override { return buffer_; }
  void SetPlaneOffset(cdm::VideoPlane plane, uint32_t offset) override {
    if (plane < cdm::kMaxPlanes) offsets_[plane] = offset;
  }
  uint32_t PlaneOffset(cdm::VideoPlane plane) override {
    return plane < cdm::kMaxPlanes ? offsets_[plane] : 0;
  }
  void SetStride(cdm::VideoPlane plane, uint32_t stride) override {
    if (plane < cdm::kMaxPlanes) strides_[plane] = stride;
  }
  uint32_t Stride(cdm::VideoPlane plane) override {
    return plane < cdm::kMaxPlanes ? strides_[plane] : 0;
  }
  void SetTimestamp(int64_t timestamp) override { timestamp_ = timestamp; }
  int64_t Timestamp() const override { return timestamp_; }

 private:
  cdm::VideoFormat format_ = cdm::kUnknownVideoFormat;
  cdm::Size size_{};
  cdm::Buffer* buffer_ = nullptr;
  uint32_t offsets_[cdm::kMaxPlanes]{};
  uint32_t strides_[cdm::kMaxPlanes]{};
  int64_t timestamp_ = 0;
};

static bool SendFrame(int fd, cdm::Status status, CodecFrame& frame) {
  if (status == cdm::kNeedMoreData) return wire::Send(fd, true);
  auto* buffer = frame.FrameBuffer();
  const auto size = frame.Size();
  if (status != cdm::kSuccess || !buffer || size.width <= 0 || size.height <= 0 ||
      size.width > 1280 || size.height > 720 ||
      (frame.Format() != cdm::kI420 && frame.Format() != cdm::kYv12)) {
    std::printf("CDM codec status=%u, frame=%d\n", status, buffer != nullptr);
    return wire::Send(fd, false);
  }

  std::vector<uint8_t> packet(16);
  const int64_t time = frame.Timestamp();
  std::memcpy(packet.data(), &time, sizeof(time));
  std::memcpy(packet.data() + 8, &size.width, sizeof(size.width));
  std::memcpy(packet.data() + 12, &size.height, sizeof(size.height));
  for (cdm::VideoPlane plane : {cdm::kYPlane, cdm::kUPlane, cdm::kVPlane}) {
    const uint32_t width = plane == cdm::kYPlane ? size.width : (size.width + 1) / 2;
    const uint32_t height = plane == cdm::kYPlane ? size.height : (size.height + 1) / 2;
    const auto stride = frame.Stride(plane);
    const auto offset = frame.PlaneOffset(plane);
    const uint64_t end = uint64_t(offset) + uint64_t(stride) * (height - 1) + width;
    if (stride < width || end > buffer->Size()) return wire::Send(fd, false);
    for (uint32_t row = 0; row < height; ++row) {
      const auto* pixels = buffer->Data() + offset + row * stride;
      packet.insert(packet.end(), pixels, pixels + width);
    }
  }
  return wire::Send(fd, true, packet);
}

static bool DecodeSample(int fd, Module& module, const std::vector<uint8_t>& packet) {
  constexpr size_t fixed = 44;
  if (packet.size() < fixed) return wire::Send(fd, false);
  uint32_t count{};
  std::memcpy(&count, packet.data() + 40, sizeof(count));
  if (!count || count > 128) return wire::Send(fd, false);
  std::vector<cdm::SubsampleEntry> subs(count);
  const size_t header = fixed + count * sizeof(subs[0]);
  if (packet.size() <= header) return wire::Send(fd, false);
  std::memcpy(subs.data(), packet.data() + fixed, count * sizeof(subs[0]));
  uint64_t size = 0;
  for (const auto& sub : subs) size += uint64_t(sub.clear_bytes) + sub.cipher_bytes;
  if (size != packet.size() - header) return wire::Send(fd, false);

  cdm::InputBuffer_2 input{};
  std::memcpy(&input.timestamp, packet.data(), sizeof(input.timestamp));
  input.data = packet.data() + header;
  input.data_size = size;
  input.encryption_scheme = cdm::EncryptionScheme::kCenc;
  input.key_id = packet.data() + 8;
  input.key_id_size = 16;
  input.iv = packet.data() + 24;
  input.iv_size = 16;
  input.subsamples = subs.data();
  input.num_subsamples = count;
  CodecFrame frame;
  return SendFrame(fd, module.DecryptAndDecodeFrame(input, &frame), frame);
}

static bool InitializeDecoder(Module& module, const std::vector<uint8_t>& body) {
  if (body.size() != 12) return false;
  cdm::VideoDecoderConfig_2 config{};
  std::memcpy(&config.coded_size.width, body.data(), 4);
  std::memcpy(&config.coded_size.height, body.data() + 4, 4);
  if (config.coded_size.width <= 0 || config.coded_size.width > 1280 ||
      config.coded_size.height <= 0 || config.coded_size.height > 720) return false;
  config.codec = cdm::kCodecH264;
  uint32_t profile = 0;
  std::memcpy(&profile, body.data() + 8, 4);
  switch (profile) {
    case 66: config.profile = cdm::kH264ProfileBaseline; break;
    case 77: config.profile = cdm::kH264ProfileMain; break;
    case 88: config.profile = cdm::kH264ProfileExtended; break;
    case 100: config.profile = cdm::kH264ProfileHigh; break;
    default: return false;
  }
  config.format = cdm::kI420;
  config.encryption_scheme = cdm::EncryptionScheme::kCenc;
  const auto status = module.InitializeVideoDecoder(config);
  std::printf("CDM AVC decoder init status=%u\n", status);
  return status == cdm::kSuccess;
}


static bool HandleSession(int fd, decltype(&CreateCdmInstance) create) {
  constexpr char key_system[] = "com.widevine.alpha";
  std::unique_ptr<SessionProbe> host;
  std::unique_ptr<Module, void(*)(Module*)> module(
      nullptr,
      [](Module* cdm) { if (cdm) cdm->Destroy(); });
  auto initialize = [&](const std::string& directory) {
    module.reset();
    host.reset(new SessionProbe(directory));
    module.reset(static_cast<Module*>(
        create(Module::kVersion, key_system, sizeof(key_system) - 1, GetHost, host.get())));
    if (!module) return false;
    host->Attach(module.get());
    module->Initialize(false, !directory.empty(), false);
    return host->Await([&] { return host->initialized(); });
  };
  if (!initialize({})) return wire::Send(fd, false);
  if (!wire::Send(fd, true)) return false;

  bool decoder_initialized = false;
  std::vector<uint8_t> decoder_config;
  std::string directory;
  std::string releasing;
  bool restoring = false;
  std::vector<uint8_t> issued_key_set;
  uint32_t op;
  std::vector<uint8_t> body;
  while (host->WaitForCommand(fd) && wire::Receive(fd, op, body)) {
    switch (op) {
      case wire::Request:
        if (body.size() < 32 || std::memcmp(body.data() + 4, "pssh", 4) ||
            host->session_exists() || !directory.empty()) return wire::Send(fd, false);
        module->CreateSessionAndGenerateRequest(1, cdm::kTemporary, cdm::kCenc,
                                               body.data(), body.size());
        if (!host->Await([&] { return host->session_ready(); })) return wire::Send(fd, false);
        if (!wire::Send(fd, true, host->request())) return false;
        break;
      case wire::RequestOffline:
      case wire::RestoreOffline:
      case wire::ReleaseOffline:
      case wire::RemoveOffline: {
        const bool request = op == wire::RequestOffline;
        if (host->session_exists() || !directory.empty() ||
            (request ? body.size() < 36 || std::memcmp(body.data() + 8, "pssh", 4)
                     : body.size() != 4 + wire::kKeySetSize)) return wire::Send(fd, false);
        uint32_t uid = 0;
        std::memcpy(&uid, body.data(), sizeof(uid));
        const auto app_directory = offline::AppDirectory(uid);
        if (app_directory.empty()) {
          if (!wire::Send(fd, false)) return false;
          break;
        }
        std::string key_set;
        std::vector<uint8_t> session;
        if (!request) {
          key_set = offline::KeySetPath(app_directory, body.data() + 4);
          if (!offline::ReadRecord(key_set, session) || session.empty() || session.size() > 256) {
            if (!wire::Send(fd, false)) return false;
            break;
          }
        }
        directory = app_directory;
        if (!initialize(directory)) return wire::Send(fd, false);
        if (decoder_initialized && !InitializeDecoder(*module, decoder_config))
          return wire::Send(fd, false);
        if (request) {
          std::puts("CDM offline license requested");
          module->CreateSessionAndGenerateRequest(1, cdm::kPersistentLicense, cdm::kCenc,
                                                  body.data() + 4, body.size() - 4);
          if (!host->Await([&] { return host->session_ready(); })) return wire::Send(fd, false);
          if (!wire::Send(fd, true, host->request())) return false;
          break;
        }
        if (op != wire::RestoreOffline) host->ExpectRelease();
        module->LoadSession(1, cdm::kPersistentLicense,
                            reinterpret_cast<const char*>(session.data()), session.size());
        if (!host->Await([&] { return host->session_exists(); })) return wire::Send(fd, false);
        if (op == wire::RestoreOffline) {
          restoring = true;
          if (!wire::Send(fd, host->Await([&] { return host->usable(); }))) return false;
          break;
        }
        if (!host->session_ready()) host->Remove();
        if (!host->Await([&] { return host->session_ready() || host->removed(); }))
          return wire::Send(fd, false);
        if (op == wire::RemoveOffline) {
          if (!wire::Send(fd, unlink(key_set.c_str()) == 0)) return false;
          break;
        }
        releasing = key_set;
        if (!host->session_ready() || !wire::Send(fd, true, host->request())) return false;
        break;
      }
      case wire::Response: {
        if (!host->session_exists() || body.empty() || restoring) {
          std::printf("CDM response skipped: session=%d empty=%d restored=%d\n",
                      host->session_exists(), body.empty(), restoring);
          if (!wire::Send(fd, false)) return false;
          break;
        }
        host->Update(body);
        const bool settled = host->Await([&] {
          return host->accepted() && (!releasing.empty() || host->keys_reported() || host->usable());
        });
        std::printf("CDM license response resolved=%d usable=%d persistent=%d\n",
                    host->accepted(), host->usable(), !directory.empty());
        if (!settled) return wire::Send(fd, false);
        if (!releasing.empty()) {
          if (!wire::Send(fd, unlink(releasing.c_str()) == 0)) return false;
          releasing.clear();
        } else {
          bool ok = host->usable();
          if (ok && !directory.empty() && issued_key_set.empty()) {
            ok = offline::NewKeySet(directory, host->session(), issued_key_set);
            if (!ok) issued_key_set.clear();
          }
          if (!wire::Send(fd, ok, ok ? issued_key_set : std::vector<uint8_t>{})) return false;
        }
        break;
      }
      case wire::OfflineStatus: {
        if (!body.empty() || directory.empty() || !host->session_exists())
          return wire::Send(fd, false);
        const auto remaining = host->RemainingSeconds();
        if (!wire::Send(fd, 1, reinterpret_cast<const uint8_t*>(&remaining), sizeof(remaining)))
          return false;
        break;
      }
      case wire::ConfigureVideo:
        if (decoder_initialized) module->DeinitializeDecoder(cdm::kStreamTypeVideo);
        decoder_initialized = InitializeDecoder(*module, body);
        if (!wire::Send(fd, decoder_initialized) || !decoder_initialized) return false;
        decoder_config = body;
        break;
      case wire::DecodeVideo:
        if (!decoder_initialized || body.size() < 24 || !host->HasUsableKey(body.data() + 8))
          return wire::Send(fd, false);
        if (!DecodeSample(fd, *module, body)) return false;
        break;
      case wire::ResetVideo:
        if (!body.empty() || !decoder_initialized) return wire::Send(fd, false);
        module->ResetDecoder(cdm::kStreamTypeVideo);
        if (!wire::Send(fd, true)) return false;
        break;
      case wire::ClearVideo: {
        if (!decoder_initialized || body.size() <= 8) return wire::Send(fd, false);
        cdm::InputBuffer_2 input{};
        std::memcpy(&input.timestamp, body.data(), 8);
        input.data = body.data() + 8;
        input.data_size = body.size() - 8;
        CodecFrame frame;
        if (!SendFrame(fd, module->DecryptAndDecodeFrame(input, &frame), frame)) return false;
        break;
      }
      case wire::DrainVideo: {
        if (!decoder_initialized || !body.empty()) return wire::Send(fd, false);
        cdm::InputBuffer_2 eos{};
        CodecFrame frame;
        if (!SendFrame(fd, module->DecryptAndDecodeFrame(eos, &frame), frame)) return false;
        break;
      }
      case wire::StopVideo:
        if (!body.empty()) return wire::Send(fd, false);
        if (decoder_initialized) module->DeinitializeDecoder(cdm::kStreamTypeVideo);
        decoder_initialized = false;
        if (!wire::Send(fd, true)) return false;
        break;
      case wire::Close:
        if (decoder_initialized) module->DeinitializeDecoder(cdm::kStreamTypeVideo);
        host->Close();
        return wire::Send(fd, !host->session_exists() || host->Await([&] { return host->closed(); }));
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
  static std::atomic<unsigned> active{0};
  while (true) {
    const int client = accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC);
    if (client < 0) {
      if (errno == EINTR) continue;
      return 4;
    }
    if (!wire::PeerIs(client, wire::kMediaUid) ||
        !wire::SetTimeout(client, 15) || active.load() >= 4) {
      close(client);
      continue;
    }
    ++active;
    std::thread([client, create]() {
      wire::Socket socket(client);
      HandleSession(socket.fd, create);
      --active;
    }).detach();
  }
}
