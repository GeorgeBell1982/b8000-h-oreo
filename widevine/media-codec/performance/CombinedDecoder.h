#pragma once

#include <binder/MemoryDealer.h>
#include <media/MediaCodecBuffer.h>
#include <media/stagefright/MediaCodec.h>
#include <media/stagefright/foundation/ABuffer.h>
#include <media/stagefright/foundation/AMessage.h>
#include <media/stagefright/CodecBase.h>
#include <array>
#include <condition_variable>
#include <deque>
#include <thread>
#include <algorithm>
#include <mutex>
#include <vector>
#include "CombinedBinder.h"

namespace android {
namespace combined_codec {
constexpr char kName[] = "android.widevine.combined.avc";
constexpr size_t kInputBytes = kMaxPacket - 4096;
constexpr size_t kOutputs = 5;
constexpr size_t kQueuedInputs = 6;

class Channel final : public BufferChannelBase {
public:
    Channel() : decodeThread_(&Channel::decodeLoop, this) {}

    ~Channel() override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
            quitting_ = true;
            ready_.notify_all();
        }
        decodeThread_.join();
    }

    void setErrorHandler(const sp<AMessage> &error) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = error;
    }
    status_t configure(const sp<AMessage> &format, const sp<ICrypto> &crypto,
            sp<AMessage> *output) {
        std::lock_guard<std::mutex> lock(mutex_);
        int32_t width = 0, height = 0;
        if (crypto == nullptr || !format->findInt32("width", &width) || !format->findInt32("height", &height)
                || width < 1 || width > 1280 || height < 1 || height > 720 ||
                (width & 1) || (height & 1)) return BAD_VALUE;
        parameterSets_.clear();
        for (const char *name : {"csd-0", "csd-1"}) {
            sp<ABuffer> csd;
            if (!format->findBuffer(name, &csd)) continue;
            if (csd == nullptr || csd->size() > 1024) return BAD_VALUE;
            parameterSets_.insert(parameterSets_.end(), csd->data(), csd->data() + csd->size());
        }
        if (parameterSets_.size() < 6 || parameterSets_[0] || parameterSets_[1] ||
                parameterSets_[2] || parameterSets_[3] != 1 ||
                (parameterSets_[4] & 31) != 7) return ERROR_UNSUPPORTED;
        uint32_t init[] = {static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                           parameterSets_[5]};

        sp<MemoryDealer> dealer = new MemoryDealer(kMaxPacket + kMaxFrame, "combined-avc");
        request_ = dealer->allocate(kMaxPacket);
        response_ = dealer->allocate(kMaxFrame);
        if (request_ == nullptr || response_ == nullptr) return NO_MEMORY;
        std::memcpy(request_->pointer(), init, sizeof(init));
        crypto_ = crypto;
        size_t transferred = 0;
        const auto status = call(Configure, sizeof(init), &transferred);
        if (status != OK) {
            crypto_.clear();
            return status;
        }
        configured_ = true;
        inputFormat_ = format->dup();
        inputFormat_->setInt32("max-input-size", kInputBytes);
        outputFormat_ = new AMessage;
        outputFormat_->setString("mime", "video/raw");
        outputFormat_->setInt32("width", width);
        outputFormat_->setInt32("height", height);
        outputFormat_->setInt32("stride", width);
        outputFormat_->setInt32("slice-height", height);
        outputFormat_->setInt32("color-format", OMX_COLOR_FormatYUV420Planar);
        outputFormat_->setRect("crop", 0, 0, width - 1, height - 1);
        outputFormat_->setInt32("using-sw-renderer", 1);
        width_ = width;
        height_ = height;
        *output = outputFormat_->dup();
        return OK;
    }

    sp<AMessage> inputFormat() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return inputFormat_;
    }

    void resume() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!configured_) return;
        running_ = true;
        offerInput();
        ready_.notify_all();
    }

    void stop() {
        std::unique_lock<std::mutex> lock(mutex_);
        quiesce(lock);
        if (configured_) {
            size_t transferred = 0;
            call(Stop, 0, &transferred);
        }
        configured_ = false;
        crypto_.clear();
        request_.clear();
        response_.clear();
        input_.clear();
        output_.fill(nullptr);
        eof_ = false;
        eosPosted_ = false;
        needsHeader_ = true;
    }

    status_t flush() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!configured_) return NO_INIT;
        quiesce(lock);
        input_.clear();
        output_.fill(nullptr);
        eof_ = false;
        eosPosted_ = false;
        needsHeader_ = true;
        size_t transferred = 0;
        return call(Reset, 0, &transferred);
    }

    status_t queueInputBuffer(const sp<MediaCodecBuffer> &) override {
        return INVALID_OPERATION;
    }

    status_t queueSecureInputBuffer(const sp<MediaCodecBuffer> &buffer,
            bool secure, const uint8_t *key, const uint8_t *iv, CryptoPlugin::Mode mode,
            CryptoPlugin::Pattern pattern, const CryptoPlugin::SubSample *samples,
            size_t count, AString *errorDetail) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || buffer != input_ || eof_) return INVALID_OPERATION;
        if (secure || pattern.mEncryptBlocks || pattern.mSkipBlocks) return ERROR_UNSUPPORTED;

        const auto metadata = buffer->meta();
        int32_t csd = 0, eos = 0;
        int64_t time = 0;
        metadata->findInt32("csd", &csd);
        metadata->findInt32("eos", &eos);
        metadata->findInt64("timeUs", &time);
        if (csd) {
            input_.clear();
            offerInput();
            return OK;
        }

        if (buffer->size() != 0) {
            if (pending_.size() >= kQueuedInputs) return WOULD_BLOCK;
            Pending pending;
            const auto status = buildPacket(buffer, time, key, iv, mode, samples, count, &pending);
            if (status != OK) {
                if (errorDetail) errorDetail->setTo("Invalid combined Widevine access unit");
                return status;
            }
            pending_.push_back(std::move(pending));
        }
        input_.clear();
        if (eos) {
            eof_ = true;
            lastTime_ = time;
        }
        offerInput();
        ready_.notify_all();
        return OK;
    }

    status_t renderOutputBuffer(const sp<MediaCodecBuffer> &buffer, int64_t) override {
        return discardBuffer(buffer);
    }

    status_t discardBuffer(const sp<MediaCodecBuffer> &buffer) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (buffer == input_) {
            input_.clear();
            return OK;
        }
        auto slot = std::find(output_.begin(), output_.end(), buffer);
        if (slot == output_.end()) return NAME_NOT_FOUND;
        slot->clear();
        offerInput();
        ready_.notify_all();
        return OK;
    }

    void getInputBufferArray(Vector<sp<MediaCodecBuffer>> *buffers) override {
        std::lock_guard<std::mutex> lock(mutex_);
        buffers->clear();
        buffers->add(input_);
    }

    void getOutputBufferArray(Vector<sp<MediaCodecBuffer>> *buffers) override {
        std::lock_guard<std::mutex> lock(mutex_);
        buffers->clear();
        for (const auto &buffer : output_) buffers->add(buffer);
    }

private:
    struct Pending {
        Operation operation = Clear;
        std::vector<uint8_t> packet;
    };

    void quiesce(std::unique_lock<std::mutex> &lock) {
        running_ = false;
        pending_.clear();
        ready_.wait(lock, [this] { return !inFlight_; });
    }

    void decodeLoop() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (true) {
            ready_.wait(lock, [this] {
                return quitting_ || (running_ && hasOutputSlot() &&
                        (!pending_.empty() || (eof_ && !eosPosted_)));
            });
            if (quitting_) return;
            Pending job;
            if (pending_.empty()) {
                job.operation = Drain;
            } else {
                job = std::move(pending_.front());
                pending_.pop_front();
                offerInput();
            }
            inFlight_ = true;
            lock.unlock();

            if (!job.packet.empty())
                std::memcpy(request_->pointer(), job.packet.data(), job.packet.size());
            size_t length = 0;
            status_t status = call(job.operation, job.packet.size(), &length);

            lock.lock();
            inFlight_ = false;
            ready_.notify_all();
            if (!running_) continue;
            if (status == OK) {
                if (length) status = emit(length);
                else if (job.operation == Drain) {
                    status = emit(0, lastTime_);
                    eosPosted_ = status == OK;
                }
            }
            if (status != OK) {
                running_ = false;
                pending_.clear();
                if (error_ != nullptr) {
                    const auto report = error_->dup();
                    report->setInt32("status", status);
                    report->post();
                }
            }
        }
    }

    status_t call(Operation operation, size_t size, size_t *returned) {
        return exchange(crypto_, operation, request_, size, response_, returned);
    }

    bool hasOutputSlot() const {
        return std::find(output_.begin(), output_.end(), nullptr) != output_.end();
    }

    void offerInput() {
        if (!running_ || eof_ || input_ != nullptr || pending_.size() >= kQueuedInputs) return;
        input_ = new MediaCodecBuffer(inputFormat_, new ABuffer(kInputBytes));
        mCallback->onInputBufferAvailable(0, input_);
    }

    status_t emit(size_t length, int64_t eosTime = -1) {
        auto slot = std::find(output_.begin(), output_.end(), nullptr);
        if (slot == output_.end()) return WOULD_BLOCK;
        int64_t time = eosTime;
        const size_t expected = static_cast<size_t>(width_) * height_ * 3 / 2;
        const uint8_t *data = static_cast<const uint8_t *>(response_->pointer());
        if (length) {
            if (length != 16 + expected) return ERROR_MALFORMED;
            int32_t w = 0, h = 0;
            std::memcpy(&time, data, 8);
            std::memcpy(&w, data + 8, 4);
            std::memcpy(&h, data + 12, 4);
            if (w != width_ || h != height_) return ERROR_MALFORMED;
        }
        sp<ABuffer> pixels = new ABuffer(length ? expected : 1);
        if (length) std::memcpy(pixels->data(), data + 16, expected);
        else pixels->setRange(0, 0);
        sp<MediaCodecBuffer> buffer = new MediaCodecBuffer(outputFormat_, pixels);
        buffer->meta()->setInt64("timeUs", time);
        buffer->meta()->setInt32("flags", length ? 0 : MediaCodec::BUFFER_FLAG_EOS);
        const size_t index = std::distance(output_.begin(), slot);
        *slot = buffer;
        mCallback->onOutputBufferAvailable(index, buffer);
        return OK;
    }

    status_t buildPacket(const sp<MediaCodecBuffer> &buffer, int64_t time,
            const uint8_t *key, const uint8_t *iv, CryptoPlugin::Mode mode,
            const CryptoPlugin::SubSample *samples, size_t count, Pending *job) {
        if (mode != CryptoPlugin::kMode_AES_CTR && mode != CryptoPlugin::kMode_Unencrypted)
            return ERROR_UNSUPPORTED;
        const bool encrypted = mode == CryptoPlugin::kMode_AES_CTR;
        if (!samples || !count || count > 128 || (encrypted && (!key || !iv))) return BAD_VALUE;

        size_t prefix = needsHeader_ ? parameterSets_.size() : 0;
        const size_t header = encrypted ? 44 + count * 8 : 8;
        if (header + prefix + buffer->size() > kMaxPacket) return BAD_VALUE;
        job->operation = encrypted ? Decode : Clear;
        job->packet.resize(header + prefix + buffer->size());
        auto* packet = job->packet.data();
        std::memcpy(packet, &time, 8);
        uint64_t covered = 0;
        if (encrypted) {
            std::memcpy(packet + 8, key, 16);
            std::memcpy(packet + 24, iv, 16);
            const uint32_t number = count;
            std::memcpy(packet + 40, &number, 4);
        }
        for (size_t i = 0; i < count; ++i) {
            const uint32_t clear = samples[i].mNumBytesOfClearData;
            const uint32_t cipher = samples[i].mNumBytesOfEncryptedData;
            covered += static_cast<uint64_t>(clear) + cipher;
            if (covered > buffer->size() || (!encrypted && cipher)) return BAD_VALUE;
            if (encrypted) {
                const uint32_t adjusted = clear + (i == 0 ? prefix : 0);
                std::memcpy(packet + 44 + i * 8, &adjusted, 4);
                std::memcpy(packet + 48 + i * 8, &cipher, 4);
            }
        }
        if (covered != buffer->size()) return BAD_VALUE;
        if (prefix) std::memcpy(packet + header, parameterSets_.data(), prefix);
        std::memcpy(packet + header + prefix, buffer->data(), buffer->size());

        needsHeader_ = false;
        return OK;
    }

    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Pending> pending_;
    sp<AMessage> error_;
    sp<ICrypto> crypto_;
    sp<IMemory> request_, response_;
    sp<AMessage> inputFormat_, outputFormat_;
    std::vector<uint8_t> parameterSets_;
    std::array<sp<MediaCodecBuffer>, kOutputs> output_{};
    sp<MediaCodecBuffer> input_;
    int32_t width_ = 0, height_ = 0;
    int64_t lastTime_ = 0;
    bool configured_ = false, running_ = false, needsHeader_ = true;
    bool eof_ = false, eosPosted_ = false;
    bool quitting_ = false, inFlight_ = false;
    std::thread decodeThread_;
};

class Decoder final : public CodecBase {
public:
    Decoder() : channel_(std::make_shared<Channel>()) {}
    std::shared_ptr<BufferChannelBase> getBufferChannel() override { return channel_; }
    void initiateAllocateComponent(const sp<AMessage> &) override {
        mCallback->onComponentAllocated(kName);
    }
    void initiateConfigureComponent(const sp<AMessage> &message) override {
        void *crypto = nullptr;
        if (!message->findPointer("combined-crypto", &crypto)) {
            mCallback->onError(NO_INIT, ACTION_CODE_FATAL);
            return;
        }
        sp<AMessage> out;
        const auto status = channel_->configure(message, static_cast<ICrypto *>(crypto), &out);
        if (status == OK) mCallback->onComponentConfigured(channel_->inputFormat(), out);
        else mCallback->onError(status, ACTION_CODE_FATAL);
    }
    void initiateCreateInputSurface() override {
        mCallback->onInputSurfaceCreationFailed(ERROR_UNSUPPORTED);
    }
    void initiateSetInputSurface(const sp<PersistentSurface> &) override {
        mCallback->onInputSurfaceDeclined(ERROR_UNSUPPORTED);
    }
    void initiateStart() override {
        channel_->setErrorHandler(new AMessage(kError, this));
        mCallback->onStartCompleted();
        channel_->resume();
    }
    void initiateShutdown(bool keep) override {
        channel_->stop();
        if (keep) mCallback->onStopCompleted();
        else mCallback->onReleaseCompleted();
    }
    void onMessageReceived(const sp<AMessage> &msg) override {
        int32_t status = UNKNOWN_ERROR;
        if (msg->what() == kError && msg->findInt32("status", &status))
            mCallback->onError(status, ACTION_CODE_FATAL);
    }
    void signalFlush() override {
        const auto status = channel_->flush();
        if (status == OK) mCallback->onFlushCompleted();
        else mCallback->onError(status, ACTION_CODE_FATAL);
    }
    void signalResume() override { channel_->resume(); }
    void signalRequestIDRFrame() override {}
    void signalSetParameters(const sp<AMessage> &) override {}
    void signalEndOfInputStream() override {
        mCallback->onSignaledInputEOS(ERROR_UNSUPPORTED);
    }

private:
    enum : uint32_t { kError = 'wver' };
    const std::shared_ptr<Channel> channel_;
};
}  // namespace combined_codec
}  // namespace android
