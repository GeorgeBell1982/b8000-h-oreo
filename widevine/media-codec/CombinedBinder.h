#pragma once

#include <binder/IBinder.h>
#include <binder/IMemory.h>
#include <binder/Parcel.h>
#include <media/ICrypto.h>

namespace android {
namespace combined_codec {
constexpr uint32_t kTransaction = IBinder::FIRST_CALL_TRANSACTION + 256;
constexpr size_t kMaxPacket = 512 * 1024;
constexpr size_t kMaxFrame = 2 * 1024 * 1024;
enum Operation : uint32_t {
    Query = 0, Configure = 5, Decode = 6, Drain = 7, Reset = 8, Clear = 9, Stop = 10
};

inline status_t exchange(const sp<ICrypto> &crypto, Operation op,
        const sp<IMemory> &input, size_t inputSize, const sp<IMemory> &output,
        size_t *outputSize) {
    if (crypto == nullptr || !outputSize || inputSize > kMaxPacket) return BAD_VALUE;
    *outputSize = 0;
    const auto binder = IInterface::asBinder(crypto);
    Parcel data, reply;
    data.writeInterfaceToken(ICrypto::descriptor);
    data.writeInt32(op);
    data.writeInt32(inputSize);
    data.writeStrongBinder(IInterface::asBinder(input));
    data.writeStrongBinder(IInterface::asBinder(output));
    status_t result = binder->transact(kTransaction, data, &reply);
    if (result != OK) return result;
    result = reply.readInt32();
    const int32_t size = reply.readInt32();
    if (size < 0 || size > static_cast<int32_t>(kMaxFrame)) return BAD_VALUE;
    *outputSize = size;
    return result;
}

status_t handleTransaction(const BnCrypto *owner, uint32_t op,
        const sp<IMemory> &input, size_t size, const sp<IMemory> &output, size_t *written);
}  // namespace combined_codec
}  // namespace android
