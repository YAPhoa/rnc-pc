// SPDX-FileCopyrightText: Copyright 2026 the rnc-pc contributors
// SPDX-License-Identifier: MIT
//
// rnc: the few MSVC runtime symbols NVIDIA's static NGX library (nvsdk_ngx_s.lib, built with MSVC)
// needs when rnc_dlss.dll is linked by MSYS2 CLANG64 (MinGW, UCRT), which has no LIBCMT/libcpmt
// (CMakeLists.txt drops those default libraries). Only what the objects the bridge pulls in
// reference: thread-safe statics, /GS cookies, _fltused, the MSVC-mangled operator new/delete and
// two STL error paths. Those objects throw no C++ exceptions (_CxxThrowException is not pulled in).

#include <windows.h>

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {

// The compiler marks objects that use floating point with a reference to it; its value is unused.
int _fltused = 0x9875;

// /GS: functions xor the cookie with their frame and check it on return. Any fixed value works for
// the check; a fresh one per load would only add hardening the rest of the process lacks.
uintptr_t __security_cookie = 0x2B992DDFA232ull;

// MSVC contract: called with the frame's cookie; on a mismatch the process ends at once.
void __security_check_cookie(uintptr_t cookie) {
    if (cookie != __security_cookie) __fastfail(FAST_FAIL_STACK_COOKIE_CHECK_FAILURE);
}

// Unwind handlers of /GS functions (and those with C++ EH). Called only while an exception unwinds
// through NGX's frames; nothing there handles one (no C++ throw in the linked objects), so the
// search goes on to the caller's handlers, as it would for a frame without a handler.
EXCEPTION_DISPOSITION __GSHandlerCheck(EXCEPTION_RECORD*, void*, CONTEXT*, void*) {
    return ExceptionContinueSearch;
}
EXCEPTION_DISPOSITION __GSHandlerCheck_EH(EXCEPTION_RECORD*, void*, CONTEXT*, void*) {
    return ExceptionContinueSearch;
}

// Thread-safe statics (MSVC's thread_safe_statics.cpp contract): a guard is 0 before, -1 while one
// thread runs the initializer, then the global epoch at the time it finished. Code tests
// `guard > _Init_thread_epoch` (this thread's last seen epoch) and only then calls the header,
// which returns with guard -1 when this thread must initialize (then the footer).
int _Init_global_epoch = INT_MIN;
thread_local int _Init_thread_epoch = INT_MIN;
}

namespace {
SRWLOCK init_lock = SRWLOCK_INIT;
CONDITION_VARIABLE init_done = CONDITION_VARIABLE_INIT;
} // namespace

extern "C" void _Init_thread_header(int* guard) {
    AcquireSRWLockExclusive(&init_lock);
    while (*guard == -1) SleepConditionVariableSRW(&init_done, &init_lock, INFINITE, 0);
    if (*guard == 0) *guard = -1;
    else _Init_thread_epoch = _Init_global_epoch;
    ReleaseSRWLockExclusive(&init_lock);
}

extern "C" void _Init_thread_footer(int* guard) {
    AcquireSRWLockExclusive(&init_lock);
    *guard = ++_Init_global_epoch;
    _Init_thread_epoch = _Init_global_epoch;
    ReleaseSRWLockExclusive(&init_lock);
    WakeAllConditionVariable(&init_done);
}

// operator new(size_t) / operator delete(void*) under their MSVC names; new never returns null.
void* RncMsvcNew(size_t size) __asm__("??2@YAPEAX_K@Z");
void* RncMsvcNew(size_t size) {
    if (void* p = std::malloc(size ? size : 1)) return p;
    std::fputs("DLSS: NGX out of memory\n", stderr);
    std::abort();
}
void RncMsvcDelete(void* p) __asm__("??3@YAXPEAX@Z");
void RncMsvcDelete(void* p) {
    std::free(p);
}

// std::_Xbad_alloc() / std::_Xlength_error(const char*): the STL's throw paths. They would throw;
// with no MSVC C++ runtime here they end the process with the reason instead.
[[noreturn]] void RncMsvcBadAlloc() __asm__("?_Xbad_alloc@std@@YAXXZ");
[[noreturn]] void RncMsvcBadAlloc() {
    std::fputs("DLSS: NGX: bad_alloc\n", stderr);
    std::abort();
}
[[noreturn]] void RncMsvcLengthError(const char* what) __asm__("?_Xlength_error@std@@YAXPEBD@Z");
[[noreturn]] void RncMsvcLengthError(const char* what) {
    std::fprintf(stderr, "DLSS: NGX: length_error: %s\n", what ? what : "");
    std::abort();
}
