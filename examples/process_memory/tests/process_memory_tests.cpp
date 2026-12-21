#include <process_memory/process_memory.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using kb::example::AccessMode;
using kb::example::ErrorCode;
using kb::example::MemoryAccess;
using kb::example::Outcome;
using kb::example::ProcessMemory;
using kb::example::Status;

int g_failures = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #condition "\n"; \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (false)

constexpr uint32_t kPid = 4242;
constexpr uint32_t kMemCommit = 0x1000;
constexpr uint32_t kMemReserve = 0x2000;
constexpr uint32_t kPageNoAccess = 0x01;
constexpr uint32_t kPageReadOnly = 0x02;
constexpr uint32_t kPageReadWrite = 0x04;
constexpr uint32_t kPageExecute = 0x10;
constexpr uint32_t kPageExecuteRead = 0x20;
constexpr uint32_t kPageGuard = 0x100;

/* In-memory port implementation. It models Windows allocation semantics that
   matter to the facade: committed state, protection and guard pages. */
class FakeMemoryAccess final : public MemoryAccess {
public:
    struct Region {
        std::vector<uint8_t> bytes;
        uint32_t state = kMemCommit;
        uint32_t protect = kPageNoAccess;
        uint32_t type = 0x20000;
    };

    mutable std::map<uint64_t, Region> regions;

    void Add(uint64_t base, size_t size, uint32_t state, uint32_t protect, uint8_t fill = 0xCC)
    {
        Region region;
        region.bytes.assign(size, fill);
        region.state = state;
        region.protect = protect;
        regions.emplace(base, std::move(region));
    }

    Region* Find(uint64_t address, size_t size)
    {
        auto it = regions.upper_bound(address);
        if (it == regions.begin()) return nullptr;
        --it;
        const uint64_t offset = address - it->first;
        if (offset > it->second.bytes.size() || size > it->second.bytes.size() - offset) {
            return nullptr;
        }
        return &it->second;
    }

    static bool Readable(uint32_t protect)
    {
        const uint32_t base = protect & 0xFFu;
        return base == kPageReadOnly || base == kPageReadWrite || base == kPageExecuteRead;
    }

    static bool Writable(uint32_t protect)
    {
        const uint32_t base = protect & 0xFFu;
        return base == kPageReadWrite || base == 0x08u || base == 0x40u || base == 0x80u;
    }

    Outcome<KB_PROCESS_IDENTITY> ProcessIdentity(uint32_t pid) const override
    {
        if (pid != kPid) {
            return Outcome<KB_PROCESS_IDENTITY>::Failure(ErrorCode::ProcessNotFound, "no such pid");
        }
        KB_PROCESS_IDENTITY identity{};
        identity.pid = pid;
        identity.parent_pid = 100;
        identity.session_id = 1;
        identity.image_base = 0x10000;
        identity.peb = 0x70000;
        identity.create_time = 123456789;
        std::memcpy(identity.image_name, "fake.exe", 9);
        return Outcome<KB_PROCESS_IDENTITY>::Success(identity);
    }

    Outcome<KB_REGION_INFO> QueryRegion(uint32_t pid, uint64_t address) const override
    {
        if (pid != kPid) {
            return Outcome<KB_REGION_INFO>::Failure(ErrorCode::ProcessNotFound, "no such pid");
        }
        auto it = regions.upper_bound(address);
        if (it == regions.begin()) {
            return Outcome<KB_REGION_INFO>::Failure(ErrorCode::InvalidAddress, "unmapped address");
        }
        --it;
        const uint64_t end = it->first + it->second.bytes.size();
        if (address < it->first || address >= end) {
            return Outcome<KB_REGION_INFO>::Failure(ErrorCode::InvalidAddress, "unmapped address");
        }
        KB_REGION_INFO info{};
        info.base_address = it->first;
        info.allocation_base = it->first;
        info.region_size = it->second.bytes.size();
        info.state = it->second.state;
        info.protect = it->second.protect;
        info.type = it->second.type;
        return Outcome<KB_REGION_INFO>::Success(info);
    }

    Status Read(uint32_t pid, uint64_t address, void* out, size_t size) const override
    {
        if (pid != kPid) return Status::Failure(ErrorCode::ProcessNotFound, "no such pid");
        auto it = regions.upper_bound(address);
        if (it == regions.begin()) return Status::Failure(ErrorCode::DriverError, "fake read fault");
        --it;
        const uint64_t offset = address - it->first;
        const bool guard = (it->second.protect & kPageGuard) != 0;
        if (offset > it->second.bytes.size() || size > it->second.bytes.size() - offset ||
            it->second.state != kMemCommit || guard || !Readable(it->second.protect)) {
            return Status::Failure(ErrorCode::DriverError, "fake read fault");
        }
        std::memcpy(out, it->second.bytes.data() + offset, size);
        return Status::Success();
    }

    Status Write(uint32_t pid, uint64_t address, const void* in, size_t size) const override
    {
        if (pid != kPid) return Status::Failure(ErrorCode::ProcessNotFound, "no such pid");
        auto it = regions.upper_bound(address);
        if (it == regions.begin()) return Status::Failure(ErrorCode::DriverError, "fake write fault");
        --it;
        const uint64_t offset = address - it->first;
        const bool guard = (it->second.protect & kPageGuard) != 0;
        if (offset > it->second.bytes.size() || size > it->second.bytes.size() - offset ||
            it->second.state != kMemCommit || guard || !Writable(it->second.protect)) {
            return Status::Failure(ErrorCode::DriverError, "fake write fault");
        }
        std::memcpy(it->second.bytes.data() + offset, in, size);
        return Status::Success();
    }
};

using FakePtr = std::shared_ptr<FakeMemoryAccess>;

constexpr uint64_t kRw = 0x10000;
constexpr uint64_t kRo = 0x11000;
constexpr uint64_t kReserve = 0x12000;
constexpr uint64_t kGuard = 0x13000;
constexpr uint64_t kExec = 0x14000;
constexpr uint64_t kExecRead = 0x15000;
constexpr size_t kPage = 0x1000;

FakePtr MakeFake()
{
    auto fake = std::make_shared<FakeMemoryAccess>();
    fake->Add(kRw, kPage, kMemCommit, kPageReadWrite, 0xCC);
    fake->Add(kRo, kPage, kMemCommit, kPageReadOnly, 0x11);
    fake->Add(kReserve, kPage, kMemReserve, kPageNoAccess, 0x00);
    fake->Add(kGuard, kPage, kMemCommit, kPageReadWrite | kPageGuard, 0x22);
    fake->Add(kExec, kPage, kMemCommit, kPageExecute, 0x33);
    fake->Add(kExecRead, kPage, kMemCommit, kPageExecuteRead, 0x44);
    return fake;
}

void TestOpenAndIdentity()
{
    auto fake = MakeFake();
    ProcessMemory memory(fake);
    CHECK(!memory.is_open());
    CHECK(memory.CheckAddress(kRw, 1, AccessMode::Read).code == ErrorCode::NotOpen);

    const Status missing = memory.Open(1);
    CHECK(!missing.ok() && missing.code == ErrorCode::ProcessNotFound);
    CHECK(!memory.is_open());

    const Status opened = memory.Open(kPid);
    CHECK(opened.ok());
    CHECK(memory.is_open() && memory.pid() == kPid);
    CHECK(std::string(memory.identity().image_name) == "fake.exe");
    CHECK(memory.identity().parent_pid == 100 && memory.identity().image_base == 0x10000);

    memory.Close();
    CHECK(!memory.is_open());
    CHECK(!memory.ReadBytes(kRw, 4).ok());
    CHECK(memory.ReadBytes(kRw, 4).status.code == ErrorCode::NotOpen);
}

void TestAddressValidation()
{
    auto fake = MakeFake();
    ProcessMemory memory(fake);
    CHECK(memory.Open(kPid).ok());
    CHECK(memory.WriteValue<uint32_t>(kRw + 0x300, 0xDEADBEEFu).ok());

    auto check = memory.CheckAddress(kRw + 0x20, 4, AccessMode::Read);
    CHECK(check.valid && check.code == ErrorCode::Ok);
    CHECK(check.region_base == kRw && check.region_size == kPage);
    CHECK(check.state == kMemCommit && check.protect == kPageReadWrite);

    check = memory.CheckAddress(kRw + 0x20, 4, AccessMode::Write);
    CHECK(check.valid);
    check = memory.CheckAddress(kRo + 0x20, 4, AccessMode::Read);
    CHECK(check.valid && check.protect == kPageReadOnly);
    check = memory.CheckAddress(kRo + 0x20, 4, AccessMode::Write);
    CHECK(!check.valid && check.code == ErrorCode::NotWritable);

    check = memory.CheckAddress(kExecRead + 0x10, 2, AccessMode::Read);
    CHECK(check.valid);
    check = memory.CheckAddress(kExec + 0x10, 2, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::NotReadable);
    check = memory.CheckAddress(kReserve + 0x10, 2, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::NotReadable);
    check = memory.CheckAddress(kReserve + 0x10, 2, AccessMode::Write);
    CHECK(!check.valid && check.code == ErrorCode::NotWritable);
    check = memory.CheckAddress(kGuard + 0x10, 2, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::NotReadable);
    check = memory.CheckAddress(kGuard + 0x10, 2, AccessMode::Write);
    CHECK(!check.valid && check.code == ErrorCode::NotWritable);
    check = memory.CheckAddress(0x20000, 2, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::InvalidAddress);
    check = memory.CheckAddress(0, 2, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::InvalidAddress);
    check = memory.CheckAddress(0xFFFFF80001234000ull, 2, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::InvalidAddress);
    check = memory.CheckAddress(kRw, 0, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::InvalidArgument);
    check = memory.CheckAddress(std::numeric_limits<uint64_t>::max() - 1, 4, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::InvalidAddress);
    check = memory.CheckAddress(KB_USER_VA_LIMIT - 2, 4, AccessMode::Read);
    CHECK(!check.valid && check.code == ErrorCode::InvalidAddress);

    // A range spanning two readable regions is valid for reading. For writing
    // it must be rejected as a whole before the first byte is modified.
    check = memory.CheckAddress(kRw + kPage - 4, 8, AccessMode::Read);
    CHECK(check.valid && check.region_base == kRw);
    check = memory.CheckAddress(kRw + kPage - 4, 8, AccessMode::Write);
    CHECK(!check.valid && check.code == ErrorCode::NotWritable);

    const uint8_t before = fake->regions.at(kRw).bytes[kPage - 1];
    const Status crossed = memory.WriteValue<uint64_t>(kRw + kPage - 4, 0x1122334455667788ull);
    CHECK(!crossed.ok() && crossed.code == ErrorCode::NotWritable);
    CHECK(fake->regions.at(kRw).bytes[kPage - 1] == before);
    CHECK(fake->regions.at(kRo).bytes[0] == 0x11);

    const Status readonly_write = memory.WriteValue<uint32_t>(kRo + 0x40, 7u);
    CHECK(!readonly_write.ok() && readonly_write.code == ErrorCode::NotWritable);
    CHECK(memory.WriteBytes(kRw + 0x100, nullptr, 4).code == ErrorCode::InvalidArgument);
    CHECK(memory.WriteBytes(kRw + 0x100, &before, 1).ok());
    CHECK(memory.WriteBytes(kRw, nullptr, 0).ok());
}

void TestArithmeticRoundTrips()
{
    auto fake = MakeFake();
    ProcessMemory memory(fake);
    CHECK(memory.Open(kPid).ok());

    CHECK(memory.WriteValue<int8_t>(kRw + 0x00, -128).ok());
    CHECK(memory.ReadValue<int8_t>(kRw + 0x00).value == -128);
    CHECK(memory.WriteValue<int16_t>(kRw + 0x10, -32768).ok());
    CHECK(memory.ReadValue<int16_t>(kRw + 0x10).value == -32768);
    CHECK(memory.WriteValue<int32_t>(kRw + 0x20, -123456789).ok());
    CHECK(memory.ReadValue<int32_t>(kRw + 0x20).value == -123456789);
    CHECK(memory.WriteValue<int64_t>(kRw + 0x30, (std::numeric_limits<int64_t>::min)()).ok());
    CHECK(memory.ReadValue<int64_t>(kRw + 0x30).value == (std::numeric_limits<int64_t>::min)());

    CHECK(memory.WriteValue<uint8_t>(kRw + 0x40, 255).ok());
    CHECK(memory.ReadValue<uint8_t>(kRw + 0x40).value == 255);
    CHECK(memory.WriteValue<uint16_t>(kRw + 0x42, 65535).ok());
    CHECK(memory.ReadValue<uint16_t>(kRw + 0x42).value == 65535);
    CHECK(memory.WriteValue<uint32_t>(kRw + 0x48, 0xDEADBEEFu).ok());
    CHECK(memory.ReadValue<uint32_t>(kRw + 0x48).value == 0xDEADBEEFu);
    CHECK(memory.WriteValue<uint64_t>(kRw + 0x50, 0x0123456789ABCDEFull).ok());
    CHECK(memory.ReadValue<uint64_t>(kRw + 0x50).value == 0x0123456789ABCDEFull);

    constexpr float kPi = 3.1415927f;
    constexpr double kE = -2.718281828459045;
    CHECK(memory.WriteValue<float>(kRw + 0x60, kPi).ok());
    CHECK(memory.ReadValue<float>(kRw + 0x60).value == kPi);
    CHECK(memory.WriteValue<double>(kRw + 0x68, kE).ok());
    CHECK(memory.ReadValue<double>(kRw + 0x68).value == kE);
    CHECK(memory.WriteValue<double>(kRw + 0x70, 0.0).ok());
    CHECK(memory.ReadValue<double>(kRw + 0x70).value == 0.0);
    CHECK(memory.WriteValue<float>(kRw + 0x78, -0.125f).ok());
    CHECK(memory.ReadValue<float>(kRw + 0x78).value == -0.125f);

    // Target memory uses native x64 little-endian layout; -42 is D6 FF FF FF.
    CHECK(memory.WriteValue<int32_t>(kRw + 0x80, -42).ok());
    const auto& bytes = fake->regions.at(kRw).bytes;
    CHECK(bytes[0x80] == 0xD6 && bytes[0x81] == 0xFF && bytes[0x82] == 0xFF && bytes[0x83] == 0xFF);
    CHECK(memory.ReadValue<int32_t>(kRw + 0x11).ok());  // unaligned access is allowed

    auto bad = memory.ReadValue<int32_t>(kRo + kPage - 1);
    CHECK(!bad.ok() && bad.status.code == ErrorCode::NotReadable && bad.value == 0);
    bad = memory.ReadValue<int32_t>(0x90000);
    CHECK(!bad.ok() && bad.status.code == ErrorCode::InvalidAddress);
    const Status bad_write = memory.WriteValue<int32_t>(0x90000, 1);
    CHECK(!bad_write.ok());
}

void TestStrings()
{
    auto fake = MakeFake();
    ProcessMemory memory(fake);
    CHECK(memory.Open(kPid).ok());

    const uint64_t narrow = kRw + 0x100;
    CHECK(memory.WriteCString(narrow, "hello").ok());
    auto text = memory.ReadCString(narrow, 6);
    CHECK(text.ok() && text.value == "hello");
    const auto too_long = memory.ReadCString(narrow, 5);
    CHECK(!too_long.ok() && too_long.status.code == ErrorCode::StringTooLong);
    CHECK(memory.ReadCString(narrow, 0).status.code == ErrorCode::InvalidArgument);

    CHECK(memory.WriteCString(narrow + 0x20, "").ok());
    text = memory.ReadCString(narrow + 0x20, 16);
    CHECK(text.ok() && text.value.empty());
    CHECK(memory.WriteCString(narrow + 0x30, std::string_view("a\0b", 3)).code ==
          ErrorCode::InvalidArgument);
    CHECK(memory.WriteCString(kRo + 4, "x").code == ErrorCode::NotWritable);

    // A real C string may cross a region boundary. The scanner reads only the
    // readable span and finds its NUL in the next region.
    auto& a = fake->regions.at(kRw).bytes;
    auto& b = fake->regions.at(kRo).bytes;
    a[kPage - 3] = 'h';
    a[kPage - 2] = 'e';
    a[kPage - 1] = 'l';
    b[0] = 'l';
    b[1] = 'o';
    b[2] = '\0';
    text = memory.ReadCString(kRw + kPage - 3, 16);
    CHECK(text.ok() && text.value == "hello");

    const uint64_t wide = kRw + 0x200;
    const std::wstring unicode = L"Hello \u4E16\u754C";
    CHECK(memory.WriteWString(wide, unicode).ok());
    auto wtext = memory.ReadWString(wide, 9);
    CHECK(wtext.ok() && wtext.value == unicode);
    const auto wide_too_long = memory.ReadWString(wide, 8);
    CHECK(!wide_too_long.ok() && wide_too_long.status.code == ErrorCode::StringTooLong);
    CHECK(memory.WriteWString(wide + 1, L"x").code == ErrorCode::InvalidArgument);
    CHECK(memory.WriteWString(wide, std::wstring_view(L"a\0b", 3)).code ==
          ErrorCode::InvalidArgument);
    CHECK(memory.WriteWString(kRo + 0x100, L"x").code == ErrorCode::NotWritable);

    CHECK(memory.WriteWString(wide + 0x40, L"").ok());
    wtext = memory.ReadWString(wide + 0x40, 4);
    CHECK(wtext.ok() && wtext.value.empty());
    CHECK(memory.ReadWString(wide + 0x60, 1).status.code == ErrorCode::StringTooLong);
}

}  // namespace

int main()
{
    TestOpenAndIdentity();
    TestAddressValidation();
    TestArithmeticRoundTrips();
    TestStrings();
    if (g_failures != 0) {
        std::cerr << "process_memory_tests: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "process_memory_tests: PASS\n";
    return 0;
}
