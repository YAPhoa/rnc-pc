// rnc: GPU-side assertion failures stop the port with exit code 23.
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include "common/assert.h"
#include "common/logging/log.h"

// rnc: set on the shader prebuild's threads (rnc_prebuild.cpp): a failed assertion there throws,
// and that shader is skipped.
thread_local bool rnc_assert_throws = false;

void assert_fail_impl() {
    if (rnc_assert_throws) {
        throw std::runtime_error("GPU library assertion failed");
    }
    std::fflush(stdout);
    std::fputs("STOP: GPU library assertion failed (see GPU log above)\n", stderr);
    std::_Exit(23);
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    assert_fail_impl();
}
