#include <process_memory/process_memory.hpp>
#include <process_memory/sdk_memory_access.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using kb::example::AccessMode;
using kb::example::AddressCheck;
using kb::example::ErrorCode;
using kb::example::Hex;
using kb::example::Outcome;
using kb::example::ProcessMemory;
using kb::example::SdkMemoryAccess;
using kb::example::Status;

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;
constexpr int kExitConnect = 3;
constexpr int kExitOpen = 4;
constexpr int kExitOperation = 5;

const char* kUsage =
    "KernBridge process-memory example\n"
    "\n"
    "Usage:\n"
    "  kb_process_memory [--transport auto|ioctl|section] --pid <pid> info\n"
    "  kb_process_memory [--transport ...] --pid <pid> check <address> [size] [--write]\n"
    "  kb_process_memory [--transport ...] --pid <pid> read <type> <address> [--max-bytes N|--max-chars N]\n"
    "  kb_process_memory [--transport ...] --pid <pid> write <type> <address> <value>\n"
    "\n"
    "Types:\n"
    "  int8 int16 int32 int64 uint8 uint16 uint32 uint64 float double string wstring\n"
    "  float is IEEE-754 binary32; double is binary64; string is narrow NUL-terminated\n"
    "  bytes; wstring is UTF-16LE and is printed as UTF-8.\n"
    "\n"
    "Examples:\n"
    "  kb_process_memory --pid 1234 read int32 0x7FF612345678\n"
    "  kb_process_memory --pid 1234 write double 0x7FF612345678 3.141592653589793\n"
    "  kb_process_memory --pid 1234 read string 0x7FF612345678 --max-bytes 4096\n"
    "  kb_process_memory --pid 1234 check 0x7FF612345678 4 --write\n"
    "\n"
    "Addresses and integer values accept decimal, 0x hex or leading-0 octal via strto*;\n"
    "addresses are always hexadecimal. PID and sizes are decimal. --transport auto tries\n"
    "the Service IOCTL device first, then the kdmapper Section channel. No value written\n"
    "is larger than the requested string or scalar; no implicit unprotect is performed.\n";

std::string Lower(std::string text)
{
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::optional<uint32_t> ParsePid(std::string_view text)
{
    if (text.empty() || text.front() == '-') return std::nullopt;
    try {
        size_t used = 0;
        const std::string copy(text);
        const unsigned long long value = std::stoull(copy, &used, 10);
        if (used != copy.size() || value == 0 || value > 0xFFFFFFFFull) return std::nullopt;
        return static_cast<uint32_t>(value);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<uint64_t> ParseAddress(std::string_view text)
{
    if (text.empty() || text.front() == '-' || text.front() == '+') return std::nullopt;
    try {
        const std::string copy(text);
        size_t used = 0;
        const unsigned long long value = std::stoull(copy, &used, 16);
        if (used != copy.size()) return std::nullopt;
        return static_cast<uint64_t>(value);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<uint64_t> ParseSize(std::string_view text)
{
    if (text.empty() || text.front() == '-') return std::nullopt;
    try {
        const std::string copy(text);
        size_t used = 0;
        const int base = (copy.size() > 2 && copy[0] == '0' &&
                          (copy[1] == 'x' || copy[1] == 'X')) ? 16 : 10;
        const unsigned long long value = std::stoull(copy, &used, base);
        if (used != copy.size()) return std::nullopt;
        return static_cast<uint64_t>(value);
    } catch (...) {
        return std::nullopt;
    }
}

template <typename T>
std::optional<T> ParseInteger(const std::string& text)
{
    static_assert(std::is_integral<T>::value && !std::is_same<T, bool>::value, "integer only");
    try {
        size_t used = 0;
        if constexpr (std::is_signed<T>::value) {
            const long long value = std::stoll(text, &used, 0);
            if (used != text.size() ||
                value < static_cast<long long>((std::numeric_limits<T>::min)()) ||
                value > static_cast<long long>((std::numeric_limits<T>::max)())) {
                return std::nullopt;
            }
            return static_cast<T>(value);
        } else {
            if (text.empty() || text.front() == '-') return std::nullopt;
            const unsigned long long value = std::stoull(text, &used, 0);
            if (used != text.size() ||
                value > static_cast<unsigned long long>((std::numeric_limits<T>::max)())) {
                return std::nullopt;
            }
            return static_cast<T>(value);
        }
    } catch (...) {
        return std::nullopt;
    }
}

template <typename T>
std::optional<T> ParseReal(const std::string& text)
{
    static_assert(std::is_same<T, float>::value || std::is_same<T, double>::value, "real only");
    errno = 0;
    char* end = nullptr;
    T value{};
    if constexpr (std::is_same<T, float>::value) {
        value = std::strtof(text.c_str(), &end);
    } else {
        value = std::strtod(text.c_str(), &end);
    }
    if (end == text.c_str() || end != text.c_str() + text.size() || errno == ERANGE) {
        return std::nullopt;
    }
    return value;
}

std::string WideToUtf8(std::wstring_view text)
{
    if (text.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0,
                                           nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::optional<std::wstring> Utf8ToWide(std::string_view text)
{
    if (text.empty()) return std::wstring{};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) return std::nullopt;
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), out.data(), needed);
    return out;
}

std::string Quote(std::string_view text)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7F) {
                out += "\\x";
                out.push_back(kHex[(c >> 4) & 0xFu]);
                out.push_back(kHex[c & 0xFu]);
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

int PrintFailure(ErrorCode code, const std::string& message)
{
    std::cerr << "error[" << kb::example::ErrorCodeName(code) << "]: " << message << '\n';
    return kExitOperation;
}

std::unique_ptr<KernBridgeClient> ConnectClient(const std::string& preference, std::string* error)
{
    std::string failures;
    auto try_kind = [&](kernbridge::TransportKind kind) -> std::unique_ptr<KernBridgeClient> {
        std::unique_ptr<kernbridge::Transport> transport =
            (kind == kernbridge::TransportKind::Ioctl)
                ? kernbridge::MakeIoctlTransport()
                : kernbridge::MakeSectionTransport();
        auto client = std::make_unique<KernBridgeClient>(std::move(transport));
        std::string why;
        if (client->Connect(&why)) return client;
        failures += (kind == kernbridge::TransportKind::Ioctl ? "ioctl: " : "section: ") + why + "; ";
        return nullptr;
    };

    if (preference == "ioctl" || preference == "auto") {
        if (auto client = try_kind(kernbridge::TransportKind::Ioctl)) return client;
    }
    if (preference == "section" || preference == "auto") {
        if (auto client = try_kind(kernbridge::TransportKind::Section)) return client;
    }
    if (error) *error = failures.empty() ? "unknown transport" : failures;
    return nullptr;
}

template <typename T>
int ReadArithmetic(const ProcessMemory& memory, const std::string& type, uint64_t address)
{
    auto result = memory.ReadValue<T>(address);
    if (!result.ok()) return PrintFailure(result.status.code, result.status.message);
    std::cout << type << " @ " << Hex(address) << " = ";
    if constexpr (std::is_integral<T>::value) {
        if constexpr (std::is_signed<T>::value) {
            std::cout << static_cast<long long>(result.value);
        } else {
            std::cout << static_cast<unsigned long long>(result.value);
        }
    } else {
        std::cout << std::setprecision(std::numeric_limits<T>::max_digits10) << result.value;
    }
    std::cout << '\n';
    return kExitOk;
}

template <typename T>
int WriteArithmetic(const ProcessMemory& memory, const std::string& type, uint64_t address,
                    const std::string& text)
{
    std::optional<T> value;
    if constexpr (std::is_integral<T>::value) {
        value = ParseInteger<T>(text);
    } else {
        value = ParseReal<T>(text);
    }
    if (!value.has_value()) {
        std::cerr << "invalid " << type << " value: " << text << '\n';
        return kExitUsage;
    }
    const Status status = memory.WriteValue<T>(address, *value);
    if (!status.ok()) return PrintFailure(status.code, status.message);
    std::cout << "wrote " << type << " @ " << Hex(address) << " (" << sizeof(T) << " bytes)\n";
    return kExitOk;
}

int RunInfo(const ProcessMemory& memory)
{
    const KB_PROCESS_IDENTITY& id = memory.identity();
    size_t image_length = 0;
    while (image_length < sizeof(id.image_name) && id.image_name[image_length] != '\0') {
        ++image_length;
    }
    std::cout << "pid=" << memory.pid() << " parent_pid=" << id.parent_pid
              << " session=" << id.session_id << '\n'
              << "image_name=" << std::string(id.image_name, image_length) << '\n'
              << "image_base=" << Hex(id.image_base) << " peb=" << Hex(id.peb) << '\n'
              << "create_time=" << id.create_time << '\n';
    return kExitOk;
}

int RunCheck(const ProcessMemory& memory, const std::vector<std::string>& args)
{
    bool write = false;
    std::vector<std::string> positional;
    for (const auto& arg : args) {
        if (arg == "--write") write = true;
        else positional.push_back(arg);
    }
    if (positional.empty() || positional.size() > 2) {
        std::cerr << "check expects <address> [size] [--write]\n";
        return kExitUsage;
    }
    const auto address = ParseAddress(positional[0]);
    if (!address.has_value()) {
        std::cerr << "invalid hexadecimal address: " << positional[0] << '\n';
        return kExitUsage;
    }
    uint64_t size = 1;
    if (positional.size() == 2) {
        const auto parsed = ParseSize(positional[1]);
        if (!parsed.has_value() || *parsed == 0 || *parsed > std::numeric_limits<size_t>::max()) {
            std::cerr << "invalid size: " << positional[1] << '\n';
            return kExitUsage;
        }
        size = *parsed;
    }
    const AddressCheck check = memory.CheckAddress(
        *address, static_cast<size_t>(size), write ? AccessMode::Write : AccessMode::Read);
    std::cout << (check.valid ? "valid=true" : "valid=false")
              << " access=" << (write ? "write" : "read")
              << " range=" << Hex(check.address) << ".." << Hex(check.address + check.size)
              << " reason=" << kb::example::ErrorCodeName(check.code) << '\n';
    if (!check.valid) {
        std::cout << "detail=" << check.message << '\n';
        return kExitOperation;
    }
    std::cout << "region_base=" << Hex(check.region_base)
              << " region_size=" << Hex(check.region_size)
              << " state=" << Hex(check.state)
              << " protect=" << Hex(check.protect)
              << " type=" << Hex(check.type) << '\n';
    return kExitOk;
}

int RunRead(const ProcessMemory& memory, const std::vector<std::string>& args)
{
    if (args.size() < 2) {
        std::cerr << "read expects <type> <address> [--max-bytes N|--max-chars N]\n";
        return kExitUsage;
    }
    const std::string type = Lower(args[0]);
    const auto address = ParseAddress(args[1]);
    if (!address.has_value()) {
        std::cerr << "invalid hexadecimal address: " << args[1] << '\n';
        return kExitUsage;
    }
    std::optional<uint64_t> limit;
    if (args.size() > 2 && type != "string" && type != "wstring") {
        std::cerr << "numeric reads take no extra options\n";
        return kExitUsage;
    }
    if (args.size() > 2) {
        if (args.size() != 4 || (args[2] != "--max-bytes" && args[2] != "--max-chars")) {
            std::cerr << "unexpected read options\n";
            return kExitUsage;
        }
        if ((type == "wstring") != (args[2] == "--max-chars")) {
            std::cerr << "--max-bytes is for string; --max-chars is for wstring\n";
            return kExitUsage;
        }
        limit = ParseSize(args[3]);
        if (!limit.has_value() || *limit == 0 ||
            *limit > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
            std::cerr << "invalid string limit: " << args[3] << '\n';
            return kExitUsage;
        }
    }

    if (type == "int8") return ReadArithmetic<int8_t>(memory, type, *address);
    if (type == "int16") return ReadArithmetic<int16_t>(memory, type, *address);
    if (type == "int32") return ReadArithmetic<int32_t>(memory, type, *address);
    if (type == "int64") return ReadArithmetic<int64_t>(memory, type, *address);
    if (type == "uint8") return ReadArithmetic<uint8_t>(memory, type, *address);
    if (type == "uint16") return ReadArithmetic<uint16_t>(memory, type, *address);
    if (type == "uint32") return ReadArithmetic<uint32_t>(memory, type, *address);
    if (type == "uint64") return ReadArithmetic<uint64_t>(memory, type, *address);
    if (type == "float") return ReadArithmetic<float>(memory, type, *address);
    if (type == "double") return ReadArithmetic<double>(memory, type, *address);
    if (type == "string") {
        auto result = memory.ReadCString(*address, limit.value_or(4096));
        if (!result.ok()) return PrintFailure(result.status.code, result.status.message);
        std::cout << "string @ " << Hex(*address) << " = " << Quote(result.value)
                  << " (" << result.value.size() << " bytes)\n";
        return kExitOk;
    }
    if (type == "wstring") {
        auto result = memory.ReadWString(*address, limit.value_or(2048));
        if (!result.ok()) return PrintFailure(result.status.code, result.status.message);
        const std::string utf8 = WideToUtf8(result.value);
        if (result.value.size() != 0 && utf8.empty()) {
            return PrintFailure(ErrorCode::EncodingError, "wstring is not valid UTF-16");
        }
        std::cout << "wstring @ " << Hex(*address) << " = " << Quote(utf8)
                  << " (" << result.value.size() << " UTF-16 units)\n";
        return kExitOk;
    }
    std::cerr << "unknown type: " << type << '\n';
    return kExitUsage;
}

int RunWrite(const ProcessMemory& memory, const std::vector<std::string>& args)
{
    if (args.size() != 3) {
        std::cerr << "write expects <type> <address> <value>\n";
        return kExitUsage;
    }
    const std::string type = Lower(args[0]);
    const auto address = ParseAddress(args[1]);
    if (!address.has_value()) {
        std::cerr << "invalid hexadecimal address: " << args[1] << '\n';
        return kExitUsage;
    }
    const std::string& text = args[2];
    if (type == "int8") return WriteArithmetic<int8_t>(memory, type, *address, text);
    if (type == "int16") return WriteArithmetic<int16_t>(memory, type, *address, text);
    if (type == "int32") return WriteArithmetic<int32_t>(memory, type, *address, text);
    if (type == "int64") return WriteArithmetic<int64_t>(memory, type, *address, text);
    if (type == "uint8") return WriteArithmetic<uint8_t>(memory, type, *address, text);
    if (type == "uint16") return WriteArithmetic<uint16_t>(memory, type, *address, text);
    if (type == "uint32") return WriteArithmetic<uint32_t>(memory, type, *address, text);
    if (type == "uint64") return WriteArithmetic<uint64_t>(memory, type, *address, text);
    if (type == "float") return WriteArithmetic<float>(memory, type, *address, text);
    if (type == "double") return WriteArithmetic<double>(memory, type, *address, text);
    if (type == "string") {
        const Status status = memory.WriteCString(*address, text);
        if (!status.ok()) return PrintFailure(status.code, status.message);
        std::cout << "wrote string @ " << Hex(*address) << " (" << text.size() + 1
                  << " bytes including NUL)\n";
        return kExitOk;
    }
    if (type == "wstring") {
        const auto wide = Utf8ToWide(text);
        if (!wide.has_value()) {
            return PrintFailure(ErrorCode::EncodingError, "command-line value is not valid UTF-8");
        }
        const Status status = memory.WriteWString(*address, *wide);
        if (!status.ok()) return PrintFailure(status.code, status.message);
        std::cout << "wrote wstring @ " << Hex(*address) << " (" << (wide->size() + 1) * 2
                  << " bytes including NUL)\n";
        return kExitOk;
    }
    std::cerr << "unknown type: " << type << '\n';
    return kExitUsage;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    /* wmain preserves non-ASCII command-line text on Windows. Internally all
       arguments are UTF-8; wstring values are converted to UTF-16LE on write
       and console output is switched to UTF-8 so read-back is lossless. */
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<size_t>(argc > 0 ? argc : 0));
    for (int i = 0; i < argc; ++i) arguments.push_back(WideToUtf8(argv[i] ? argv[i] : L""));

    std::string transport = "auto";
    std::optional<uint32_t> pid;
    std::string command;
    std::vector<std::string> command_args;

    for (int i = 1; i < argc; ++i) {
        const std::string& arg = arguments[static_cast<size_t>(i)];
        if (arg == "--help" || arg == "-h") {
            std::cout << kUsage;
            return kExitOk;
        }
        if (command.empty() && arg == "--transport") {
            if (i + 1 >= argc) { std::cerr << "--transport needs a value\n"; return kExitUsage; }
            transport = Lower(arguments[static_cast<size_t>(++i)]);
            if (transport != "auto" && transport != "ioctl" && transport != "section") {
                std::cerr << "unknown transport: " << transport << '\n';
                return kExitUsage;
            }
            continue;
        }
        if (command.empty() && arg == "--pid") {
            if (i + 1 >= argc) { std::cerr << "--pid needs a value\n"; return kExitUsage; }
            pid = ParsePid(arguments[static_cast<size_t>(++i)]);
            if (!pid.has_value()) { std::cerr << "invalid PID\n"; return kExitUsage; }
            continue;
        }
        if (command.empty()) {
            if (!arg.empty() && arg[0] == '-') {
                std::cerr << "unknown option: " << arg << '\n';
                return kExitUsage;
            }
            command = Lower(arg);
        } else {
            command_args.emplace_back(arg);
        }
    }
    if (command.empty() || !pid.has_value()) {
        std::cerr << kUsage;
        return kExitUsage;
    }
    if (command != "info" && command != "check" && command != "read" && command != "write") {
        std::cerr << "unknown command: " << command << '\n';
        return kExitUsage;
    }
    if (command == "info" && !command_args.empty()) {
        std::cerr << "info takes no arguments\n";
        return kExitUsage;
    }
    if (command == "read" && command_args.size() < 2) {
        std::cerr << "read expects <type> <address>\n";
        return kExitUsage;
    }
    if (command == "write" && command_args.size() != 3) {
        std::cerr << "write expects <type> <address> <value>\n";
        return kExitUsage;
    }

    std::string connect_error;
    auto client = ConnectClient(transport, &connect_error);
    if (client == nullptr) {
        std::cerr << "error[driver_error]: cannot connect to KernBridge driver (" << connect_error
                  << "). Load the driver first or select --transport ioctl|section.\n";
        return kExitConnect;
    }

    SdkMemoryAccess sdk(*client);
    ProcessMemory memory(std::make_shared<SdkMemoryAccess>(sdk));
    const Status opened = memory.Open(*pid);
    if (!opened.ok()) {
        std::cerr << "error[" << kb::example::ErrorCodeName(opened.code) << "]: " << opened.message
                  << '\n';
        client->Disconnect();
        return kExitOpen;
    }

    int result = kExitUsage;
    if (command == "info") result = RunInfo(memory);
    else if (command == "check") result = RunCheck(memory, command_args);
    else if (command == "read") result = RunRead(memory, command_args);
    else if (command == "write") result = RunWrite(memory, command_args);

    memory.Close();
    client->Disconnect();
    return result;
}
