#include "kernbridge_client.h"

#include <Windows.h>
#include "../driver/ioctl.h"

struct KernBridgeClient::Impl {
    HANDLE device = INVALID_HANDLE_VALUE;
    ~Impl()
    {
        if (device != INVALID_HANDLE_VALUE) CloseHandle(device);
    }
};

KernBridgeClient::KernBridgeClient() : impl_(std::make_unique<Impl>()) {}
KernBridgeClient::~KernBridgeClient() = default;
KernBridgeClient::KernBridgeClient(KernBridgeClient&&) noexcept = default;
KernBridgeClient& KernBridgeClient::operator=(KernBridgeClient&&) noexcept = default;

bool KernBridgeClient::Connect()
{
    if (!impl_) impl_ = std::make_unique<Impl>();
    if (impl_->device != INVALID_HANDLE_VALUE) return true;
    impl_->device = CreateFileW(L"\\\\.\\KernBridge", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    return impl_->device != INVALID_HANDLE_VALUE;
}

void KernBridgeClient::Disconnect() noexcept
{
    if (impl_ && impl_->device != INVALID_HANDLE_VALUE) {
        CloseHandle(impl_->device);
        impl_->device = INVALID_HANDLE_VALUE;
    }
}

bool KernBridgeClient::GetVersion(KERNBRIDGE_VERSION_INFO* info) const
{
    if (!impl_ || impl_->device == INVALID_HANDLE_VALUE || info == nullptr) return false;
    DWORD returned = 0;
    KERNBRIDGE_VERSION_INFO result{};
    const BOOL ok = DeviceIoControl(impl_->device, IOCTL_KERNBRIDGE_GET_VERSION,
        nullptr, 0, &result, sizeof(result), &returned, nullptr);
    if (!ok || returned != sizeof(result) ||
        result.magic != KERNBRIDGE_PROTOCOL_MAGIC ||
        result.version != KERNBRIDGE_PROTOCOL_VERSION ||
        result.structure_size != sizeof(result)) return false;
    *info = result;
    return true;
}

bool KernBridgeClient::Ping(uint32_t nonce, KERNBRIDGE_PING* reply) const
{
    if (!impl_ || impl_->device == INVALID_HANDLE_VALUE || reply == nullptr) return false;
    KERNBRIDGE_PING request{nonce, 0};
    KERNBRIDGE_PING result{};
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(impl_->device, IOCTL_KERNBRIDGE_PING,
        &request, sizeof(request), &result, sizeof(result), &returned, nullptr);
    if (!ok || returned != sizeof(result) || result.nonce != nonce) return false;
    *reply = result;
    return true;
}

