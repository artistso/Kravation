#include "diag/diag_ring.h"

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int gFailures = 0;

void expect(bool cond, const char* message) {
    if (!cond) {
        std::cerr << "FAIL: " << message << "\n";
        ++gFailures;
    }
}

int countLines(const std::string& dump) {
    int lines = 0;
    for (char c : dump) {
        if (c == '\n') {
            ++lines;
        }
    }
    return lines;
}

void testCapacityConstant() {
    static_assert(kravation::diag::DiagRing::kCapacity >= 1000);
    static_assert(kravation::diag::DiagRing::kCapacity <= 2000);
    expect(kravation::diag::DiagRing::kCapacity == 1536, "native ring holds 1536 records");
}

void testBoundedEvictionAndDumpFormat() {
    kravation::diag::DiagRingT<4> ring;
    for (int i = 0; i < 6; ++i) {
        char message[16];
        std::snprintf(message, sizeof(message), "m%d", i);
        ring.push('W', "Native", message);
    }

    expect(ring.size() == 4, "ring stays at capacity");
    char oldest[32];
    ring.copyOldestMessage(oldest, sizeof(oldest));
    expect(std::strcmp(oldest, "m2") == 0, "oldest retained message is m2");
    expect(ring.oldestSequence() == 3, "oldest sequence survived two evictions");

    const std::string dump = ring.formatDumpString();
    expect(countLines(dump) == 4, "dump has one line per retained record");
    expect(dump.find("m0") == std::string::npos, "evicted message is absent");
    expect(dump.find("m1") == std::string::npos, "second evicted message is absent");
    expect(dump.find("\tW\tNative\tm5\n") != std::string::npos, "newest record is tab-separated");

    ring.clear();
    expect(ring.size() == 0, "clear empties the ring");
    ring.copyOldestMessage(oldest, sizeof(oldest));
    expect(oldest[0] == '\0', "cleared ring has no oldest message");
}

void testSanitizedSingleLineRecords() {
    kravation::diag::DiagRingT<2> ring;
    ring.push('E', "Bad\tTag", "line\nbreak\tand more");
    const std::string dump = ring.formatDumpString();
    expect(countLines(dump) == 1, "embedded breaks stay on one record");
    expect(dump.find("Bad Tag") != std::string::npos, "tab in the tag becomes a space");
    expect(dump.find("line break and more") != std::string::npos, "breaks in the message become spaces");
}

void testConcurrentPushStaysBounded() {
    kravation::diag::DiagRingT<128> ring;
    std::vector<std::thread> threads;
    for (int threadIndex = 0; threadIndex < 4; ++threadIndex) {
        threads.emplace_back([&ring, threadIndex]() {
            for (int i = 0; i < 400; ++i) {
                char message[32];
                std::snprintf(message, sizeof(message), "t%d-%d", threadIndex, i);
                ring.push('I', "Thr", message);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    expect(ring.size() == 128, "concurrent pushes keep the cap");
    expect(countLines(ring.formatDumpString()) == 128, "concurrent dump matches the cap");
}

} // namespace

int main() {
    testCapacityConstant();
    testBoundedEvictionAndDumpFormat();
    testSanitizedSingleLineRecords();
    testConcurrentPushStaysBounded();
    if (gFailures != 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "diag ring host tests passed\n";
    return 0;
}
