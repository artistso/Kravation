#pragma once

// Fixed-capacity diagnostic ring. `push` copies into a preallocated slot and
// does not allocate. The ring is primed from JNI_OnLoad so the first stylus
// sample never constructs it. Formatting a dump allocates and is only for the
// debugger pull path, never the touch path.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

namespace kravation::diag {

template <size_t Capacity>
class DiagRingT {
public:
    static constexpr size_t kCapacity = Capacity;
    static constexpr size_t kTagCap = 24;
    static constexpr size_t kMsgCap = 192;

    struct Entry {
        uint64_t seq = 0;
        int64_t timestampMs = 0;
        char level = 'I';
        char tag[kTagCap]{};
        char message[kMsgCap]{};
    };

    // Copies tag and message into the next slot. No heap traffic.
    void push(char level, const char* tag, const char* message) {
        char tagBuf[kTagCap];
        char msgBuf[kMsgCap];
        copySanitized(tagBuf, kTagCap, tag);
        copySanitized(msgBuf, kMsgCap, message);

        std::lock_guard<std::mutex> lock(mutex_);
        Entry& slot = slots_[head_];
        slot.seq = nextSeq_++;
        slot.timestampMs = wallTimeMs();
        slot.level = normalizeLevel(level);
        std::memcpy(slot.tag, tagBuf, kTagCap);
        std::memcpy(slot.message, msgBuf, kMsgCap);
        head_ = (head_ + 1) % kCapacity;
        if (count_ < kCapacity) {
            ++count_;
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        head_ = 0;
        count_ = 0;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }

    // Oldest retained message, or an empty string when the ring is empty.
    void copyOldestMessage(char* out, size_t cap) const {
        if (out == nullptr || cap == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ == 0) {
            out[0] = '\0';
            return;
        }
        copyCString(out, cap, oldestUnlocked(0).message);
    }

    uint64_t oldestSequence() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ == 0) {
            return 0;
        }
        return oldestUnlocked(0).seq;
    }

    // One tab-separated record per line: seq, timestampMs, level, tag, message.
    // Allocates. Call only when building a debugger report.
    std::string formatDumpString() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string out;
        out.reserve(count_ * 96);
        for (size_t i = 0; i < count_; ++i) {
            const Entry& entry = oldestUnlocked(i);
            char line[kTagCap + kMsgCap + 64];
            std::snprintf(
                line,
                sizeof(line),
                "%llu\t%lld\t%c\t%s\t%s\n",
                static_cast<unsigned long long>(entry.seq),
                static_cast<long long>(entry.timestampMs),
                entry.level,
                entry.tag,
                entry.message
            );
            out.append(line);
        }
        return out;
    }

private:
    const Entry& oldestUnlocked(size_t oldestIndex) const {
        const size_t start = (count_ == kCapacity) ? head_ : 0;
        return slots_[(start + oldestIndex) % kCapacity];
    }

    static char normalizeLevel(char level) {
        switch (level) {
            case 'D':
            case 'I':
            case 'W':
            case 'E':
                return level;
            default:
                return 'I';
        }
    }

    static int64_t wallTimeMs() {
        timespec ts{};
        if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
            return 0;
        }
        return static_cast<int64_t>(ts.tv_sec) * 1000 +
            static_cast<int64_t>(ts.tv_nsec / 1000000L);
    }

    static void copyCString(char* dst, size_t cap, const char* src) {
        if (cap == 0) {
            return;
        }
        size_t i = 0;
        if (src != nullptr) {
            while (src[i] != '\0' && i + 1 < cap) {
                dst[i] = src[i];
                ++i;
            }
        }
        dst[i] = '\0';
    }

    // Printable ASCII only, so the dump is one line per record and valid modified UTF-8.
    static void copySanitized(char* dst, size_t cap, const char* src) {
        if (cap == 0) {
            return;
        }
        size_t out = 0;
        if (src != nullptr) {
            for (size_t i = 0; src[i] != '\0' && out + 1 < cap; ++i) {
                const unsigned char c = static_cast<unsigned char>(src[i]);
                if (c < 0x20 || c >= 0x7f) {
                    if (c == '\t' || c == '\n' || c == '\r') {
                        dst[out++] = ' ';
                    }
                    continue;
                }
                dst[out++] = static_cast<char>(c);
            }
        }
        if (out == 0) {
            dst[out++] = '-';
        }
        dst[out] = '\0';
    }

    mutable std::mutex mutex_;
    std::array<Entry, kCapacity> slots_{};
    size_t head_ = 0;
    size_t count_ = 0;
    uint64_t nextSeq_ = 1;
};

using DiagRing = DiagRingT<1536>;

inline DiagRing& sharedDiagRing() {
    static DiagRing ring;
    return ring;
}

} // namespace kravation::diag
