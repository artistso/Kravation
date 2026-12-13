#pragma once

#include "diag/diag_ring.h"

#include <android/log.h>
#include <cstdarg>
#include <cstdio>

namespace kravation::diag {

// Formats into a stack buffer, mirrors to logcat, then copies into the ring.
// Neither step allocates.
inline void logPrint(int priority, char level, const char* tag, const char* fmt, ...) {
    char message[DiagRing::kMsgCap];
    va_list args;
    va_start(args, fmt);
    if (fmt == nullptr) {
        message[0] = '\0';
    } else {
        std::vsnprintf(message, sizeof(message), fmt, args);
    }
    va_end(args);
    const char* safeTag = (tag != nullptr && tag[0] != '\0') ? tag : "Kravation";
    __android_log_write(priority, safeTag, message);
    sharedDiagRing().push(level, safeTag, message);
}

} // namespace kravation::diag

#define KLOG_I(tag, ...) ::kravation::diag::logPrint(ANDROID_LOG_INFO, 'I', tag, __VA_ARGS__)
#define KLOG_W(tag, ...) ::kravation::diag::logPrint(ANDROID_LOG_WARN, 'W', tag, __VA_ARGS__)
#define KLOG_E(tag, ...) ::kravation::diag::logPrint(ANDROID_LOG_ERROR, 'E', tag, __VA_ARGS__)
