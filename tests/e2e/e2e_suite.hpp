/*
 * e2e_suite.hpp -- one case list shared by mock and live E2E modes.
 * Every case returns PASS / FAIL / SKIP with a human-readable detail string.
 */
#pragma once

#include <kernbridge/client.hpp>
#include <kernbridge/transport.hpp>
#include <functional>
#include <string>
#include <vector>

namespace kernbridge_e2e {

enum class CaseResult { Pass, Fail, Skip };

struct CaseOutcome {
    std::string name;
    CaseResult result = CaseResult::Skip;
    std::string detail;
};

struct SuiteConfig {
    bool mock = false;
    uint32_t pid = 0;
    uint32_t tid = 0;           // 0 = derive from ThreadEnum in live mode
    uint64_t thread_start = 0;  // 0 = skip CreateThread case
    uint64_t alloc_base = 0;    // filled by AllocMemory case for read/write chain
    /* Same transport the client uses. The wire_* cases bypass the typed facade
       to send headers no well-behaved client would build; they are the only
       way to prove the kernel rejects malformed requests instead of trusting
       them. NULL = skip those cases. */
    kernbridge::Transport* raw = nullptr;
    /* Mock-only oracles. The wire reply reports success but cannot prove a
       thread was really suspended or created; the fake worker exposes that
       bookkeeping through these callbacks. Live mode leaves them unset (the
       live runner uses external Win32 oracles instead). */
    std::function<bool(uint32_t tid)> is_thread_suspended;
    std::function<bool(uint32_t tid, uint64_t* start)> thread_start_oracle;

    /* Unrestricted-kernel cases. kernel_base/fn are supplied by the caller;
       0 skips the relevant case. The oracles let a mock prove the target and
       arguments actually reached the worker, not just that status was zero. */
    uint64_t kernel_base = 0;
    uint64_t kernel_fn = 0;
    std::function<uint32_t()> kernel_call_count;
    std::function<bool(uint64_t* target, uint32_t* argc)> last_kernel_call;
};

const char* CaseResultName(CaseResult result);

/* Stop must be last in the returned vector. */
std::vector<CaseOutcome> RunSuite(KernBridgeClient* client, const SuiteConfig& config);

}  // namespace kernbridge_e2e
