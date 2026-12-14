#include <fcntl.h>
#include <media/hardware/CryptoAPI.h>
#include <map>
#include <string>
#include <media/drm/DrmAPI.h>
#include <media/stagefright/MediaErrors.h>
#include <utils/Errors.h>
#include <utils/String8.h>
#include <utils/Vector.h>

#include <memory>
#include <mutex>

#include "bridge_wire.h"

using namespace android;

namespace {
constexpr uint8_t kWidevine[] = {
    0xed, 0xef, 0x8b, 0xa9, 0x79, 0xd6, 0x4a, 0xce,
    0xa3, 0xc8, 0x27, 0xdc, 0xd5, 0x1d, 0x21, 0xed
};

std::mutex bridge_mutex;
std::map<std::string, std::weak_ptr<wire::Socket>> session_sockets;

std::string SessionId(const Vector<uint8_t>& id) {
  return id.empty() ? std::string{} :
      std::string(reinterpret_cast<const char*>(id.array()), id.size());
}

class BridgePlugin final : public DrmPlugin {
 public:
  ~BridgePlugin() override {
    std::lock_guard<std::mutex> lock(bridge_mutex);
    if (socket_) ForgetSession();
  }

  status_t openSession(Vector<uint8_t>& session_id) override {
    std::lock_guard<std::mutex> lock(bridge_mutex);
    if (socket_) return ERROR_DRM_RESOURCE_BUSY;
    std::shared_ptr<wire::Socket> next(new wire::Socket(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)));
    sockaddr_un address{};
    const auto size = wire::Address(address);
    if (!*next || !wire::SetTimeout(next->fd, 12) ||
        connect(next->fd, reinterpret_cast<sockaddr*>(&address), size) ||
        !wire::PeerIs(next->fd, wire::kWorkerUid)) return ERROR_DRM_CANNOT_HANDLE;
    uint32_t status{};
    std::vector<uint8_t> body;
    if (!wire::Receive(next->fd, status, body) || status != 1 || !body.empty())
      return ERROR_DRM_CANNOT_HANDLE;

    uint8_t token[16]{};
    wire::Socket random(open("/dev/urandom", O_RDONLY | O_CLOEXEC));
    if (!random || read(random.fd, token, sizeof(token)) != sizeof(token)) return NO_INIT;
    if (session_id.appendArray(token, sizeof(token)) < 0) return NO_MEMORY;
    std::memcpy(token_, token, sizeof(token));
    socket_ = std::move(next);
    session_sockets[SessionId(session_id)] = socket_;
    return OK;
  }

  status_t closeSession(const Vector<uint8_t>& id) override {
    std::lock_guard<std::mutex> lock(bridge_mutex);
    std::vector<uint8_t> answer;
    const auto status = Exchange(id, wire::Close, Vector<uint8_t>{}, answer);
    if (status != ERROR_DRM_SESSION_NOT_OPENED) ForgetSession();
    return status;
  }

  status_t getKeyRequest(const Vector<uint8_t>& id, const Vector<uint8_t>& data,
      const String8& mime, KeyType type, const KeyedVector<String8, String8>& parameters,
      Vector<uint8_t>& request, String8& url, KeyRequestType* request_type) override {
    if (type != kKeyType_Streaming || !request_type ||
        (mime != String8("video/mp4") && mime != String8("audio/mp4")) ||
        parameters.size() != 0) return ERROR_DRM_CANNOT_HANDLE;
    std::lock_guard<std::mutex> lock(bridge_mutex);
    std::vector<uint8_t> answer;
    const auto status = Exchange(id, wire::Request, data, answer);
    if (status != OK) return status;
    if (answer.empty()) return ERROR_DRM_CANNOT_HANDLE;
    if (request.appendArray(answer.data(), answer.size()) < 0) return NO_MEMORY;
    url.clear();
    *request_type = kKeyRequestType_Initial;
    return OK;
  }

  status_t provideKeyResponse(const Vector<uint8_t>& id, const Vector<uint8_t>& response,
      Vector<uint8_t>& key_set) override {
    std::lock_guard<std::mutex> lock(bridge_mutex);
    std::vector<uint8_t> answer;
    const auto status = Exchange(id, wire::Response, response, answer);
    if (status == OK) key_set.clear();
    return status;
  }

  status_t removeKeys(const Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t restoreKeys(const Vector<uint8_t>&, const Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t queryKeyStatus(const Vector<uint8_t>&, KeyedVector<String8, String8>&) const override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t getProvisionRequest(const String8&, const String8&, Vector<uint8_t>&, String8&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t provideProvisionResponse(const Vector<uint8_t>&, Vector<uint8_t>&, Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t getSecureStops(List<Vector<uint8_t>>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t getSecureStop(const Vector<uint8_t>&, Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t releaseSecureStops(const Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t releaseAllSecureStops() override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t getPropertyString(const String8&, String8&) const override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t getPropertyByteArray(const String8&, Vector<uint8_t>&) const override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t setPropertyString(const String8&, const String8&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t setPropertyByteArray(const String8&, const Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t setCipherAlgorithm(const Vector<uint8_t>&, const String8&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t setMacAlgorithm(const Vector<uint8_t>&, const String8&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t encrypt(const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t decrypt(const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t sign(const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t verify(const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, const Vector<uint8_t>&, bool&) override { return ERROR_DRM_CANNOT_HANDLE; }
  status_t signRSA(const Vector<uint8_t>&, const String8&, const Vector<uint8_t>&, const Vector<uint8_t>&, Vector<uint8_t>&) override { return ERROR_DRM_CANNOT_HANDLE; }

 private:
  void ForgetSession() {
    session_sockets.erase(std::string(reinterpret_cast<const char*>(token_), sizeof(token_)));
    socket_.reset();
  }

  status_t Exchange(const Vector<uint8_t>& id, uint32_t command,
                    const Vector<uint8_t>& data, std::vector<uint8_t>& answer) {
    if (!socket_ || id.size() != sizeof(token_) ||
        std::memcmp(id.array(), token_, sizeof(token_))) return ERROR_DRM_SESSION_NOT_OPENED;
    uint32_t state{};
    if (!wire::Send(socket_->fd, command, data.array(), data.size()) ||
        !wire::Receive(socket_->fd, state, answer)) {
      ForgetSession();
      return DEAD_OBJECT;
    }
    return state == 1 ? OK : ERROR_DRM_CANNOT_HANDLE;
  }

  uint8_t token_[16]{};
  std::shared_ptr<wire::Socket> socket_;
};

class BridgeFactory final : public DrmFactory {
 public:
  bool isCryptoSchemeSupported(const uint8_t uuid[16]) override {
    return std::memcmp(uuid, kWidevine, sizeof(kWidevine)) == 0;
  }
  bool isContentTypeSupported(const String8& mime) override {
    return mime == String8("video/mp4") || mime == String8("audio/mp4");
  }
  status_t createDrmPlugin(const uint8_t uuid[16], DrmPlugin** plugin) override {
    if (!plugin) return BAD_VALUE;
    *plugin = nullptr;
    if (!isCryptoSchemeSupported(uuid)) return ERROR_DRM_CANNOT_HANDLE;
    *plugin = new BridgePlugin;
    return OK;
  }
};

class BridgeCrypto final : public CryptoPlugin {
 public:
  bool requiresSecureDecoderComponent(const char*) const override { return false; }

  status_t setMediaDrmSession(const Vector<uint8_t>& id) override {
    std::lock_guard<std::mutex> lock(bridge_mutex);
    const auto entry = session_sockets.find(SessionId(id));
    if (id.size() != 16 || entry == session_sockets.end() || entry->second.expired())
      return ERROR_DRM_SESSION_NOT_OPENED;
    session_ = entry->second;
    return OK;
  }

  ssize_t decrypt(bool secure, const uint8_t key[16], const uint8_t iv[16],
                  Mode mode, const Pattern& pattern, const void* src, const SubSample* subs,
                  size_t count, void* dst, AString*) override {
    if (secure || !src || !dst || !count || count > 128 ||
        (mode != kMode_Unencrypted && mode != kMode_AES_CTR) ||
        pattern.mEncryptBlocks || pattern.mSkipBlocks) return ERROR_DRM_CANNOT_HANDLE;
    const size_t metadata = 32 + sizeof(uint32_t) + count * sizeof(SubSample);
    size_t size = metadata;
    for (size_t index = 0; index < count; ++index) {
      const uint64_t length = static_cast<uint64_t>(subs[index].mNumBytesOfClearData) +
                              subs[index].mNumBytesOfEncryptedData;
      if (length > wire::kMaxBody - size) return BAD_VALUE;
      size += length;
    }
    if (mode == kMode_Unencrypted) {
      for (size_t index = 0; index < count; ++index)
        if (subs[index].mNumBytesOfEncryptedData) return BAD_VALUE;
      std::memmove(dst, src, size - metadata);
      return size - metadata;
    }
    if (!key || !iv) return BAD_VALUE;
    std::lock_guard<std::mutex> lock(bridge_mutex);
    const auto session = session_.lock();
    if (!session) return ERROR_DRM_SESSION_NOT_OPENED;

    std::vector<uint8_t> request(size);
    std::memcpy(request.data(), key, 16);
    std::memcpy(request.data() + 16, iv, 16);
    const uint32_t num_subsamples = count;
    std::memcpy(request.data() + 32, &num_subsamples, sizeof(num_subsamples));
    std::memcpy(request.data() + 36, subs, count * sizeof(SubSample));
    std::memcpy(request.data() + metadata, src, size - metadata);
    uint32_t status{};
    std::vector<uint8_t> response;
    if (!wire::Send(session->fd, wire::Decrypt, request.data(), request.size()) ||
        !wire::Receive(session->fd, status, response)) return DEAD_OBJECT;
    if (status != 1 || response.size() != size - metadata) return ERROR_DRM_DECRYPT;
    std::memcpy(dst, response.data(), response.size());
    return response.size();
  }

 private:
  std::weak_ptr<wire::Socket> session_;
};

class BridgeCryptoFactory final : public CryptoFactory {
 public:
  bool isCryptoSchemeSupported(const uint8_t uuid[16]) const override {
    return std::memcmp(uuid, kWidevine, sizeof(kWidevine)) == 0;
  }
  status_t createPlugin(const uint8_t uuid[16], const void* data, size_t size,
                        CryptoPlugin** plugin) override {
    if (!plugin) return BAD_VALUE;
    *plugin = nullptr;
    if (!isCryptoSchemeSupported(uuid) || (!data && size) || (size && size != 16))
      return ERROR_DRM_CANNOT_HANDLE;
    std::unique_ptr<BridgeCrypto> crypto(new BridgeCrypto);
    if (size) {
      Vector<uint8_t> id;
      if (id.appendArray(static_cast<const uint8_t*>(data), size) < 0) return NO_MEMORY;
      const auto status = crypto->setMediaDrmSession(id);
      if (status != OK) return status;
    }
    *plugin = crypto.release();
    return OK;
  }
};
}  // namespace

extern "C" __attribute__((visibility("default"))) android::DrmFactory* createDrmFactory() {
  return new BridgeFactory;
}

extern "C" __attribute__((visibility("default"))) android::CryptoFactory* createCryptoFactory() {
  return new BridgeCryptoFactory;
}
