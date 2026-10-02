#include "WardrobeAdapterBridge.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>

namespace {
using wardrobe_adapter::SnapshotCallback;

constexpr const char* kUnavailable =
    R"({"schemaVersion":1,"ready":false,"reason":"managed_snapshot_unavailable"})";
constexpr int kUsePayload = std::numeric_limits<int>::min();

int g_failures = 0;

void check(bool condition, const char* description) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

int copy_literal(char* buffer, int capacity, const char* value) {
    if (buffer == nullptr || capacity <= 0 || value == nullptr) {
        return 0;
    }
    const auto length = static_cast<int>(std::strlen(value));
    if (length < capacity) {
        std::memcpy(buffer, value, static_cast<size_t>(length));
    }
    return length;
}

int __cdecl callback_a(char* buffer, int capacity) {
    return copy_literal(buffer, capacity, "callback-a");
}

int __cdecl callback_b(char* buffer, int capacity) {
    return copy_literal(buffer, capacity, "callback-b");
}

int __cdecl recursive_callback(char* buffer, int capacity) {
    // The real bridge must fail closed before taking its non-recursive mutex
    // when a callback asks for another snapshot on the same thread.
    const auto nested = wardrobe_adapter::snapshot();
    if (nested != kUnavailable) return 0;
    return copy_literal(buffer, capacity, "recursive-guarded");
}

struct FixedCallbackState {
    std::string payload = "fixed-payload";
    std::atomic<int> return_override{kUsePayload};
    std::atomic<int> calls{0};
    std::atomic<int> last_capacity{0};
};

FixedCallbackState g_fixed;

int __cdecl fixed_callback(char* buffer, int capacity) {
    g_fixed.calls.fetch_add(1, std::memory_order_relaxed);
    g_fixed.last_capacity.store(capacity, std::memory_order_relaxed);
    const int override = g_fixed.return_override.load(std::memory_order_relaxed);
    if (override != kUsePayload) {
        return override;
    }
    if (buffer == nullptr || capacity <= 0 || g_fixed.payload.size() >= static_cast<size_t>(capacity)) {
        return 0;
    }
    std::memcpy(buffer, g_fixed.payload.data(), g_fixed.payload.size());
    return static_cast<int>(g_fixed.payload.size());
}

struct BlockingCallbackState {
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false;
    bool release = false;
};

BlockingCallbackState g_blocking;

int __cdecl blocking_callback(char* buffer, int capacity) {
    {
        std::unique_lock lock{g_blocking.mutex};
        g_blocking.entered = true;
        g_blocking.condition.notify_all();
        g_blocking.condition.wait(lock, [] { return g_blocking.release; });
    }
    return copy_literal(buffer, capacity, "inflight-payload");
}

void test_unregistered_and_null_registration() {
    wardrobe_adapter::unregister_snapshot(callback_a);
    check(!wardrobe_adapter::register_snapshot(nullptr), "null callback registration is rejected");
    check(wardrobe_adapter::snapshot() == kUnavailable,
          "unregistered snapshot returns the unavailable JSON");
}

void test_correct_registration() {
    check(wardrobe_adapter::register_snapshot(callback_a), "first callback registration succeeds");
    check(wardrobe_adapter::snapshot() == "callback-a", "registered callback result is returned exactly");
    wardrobe_adapter::unregister_snapshot(callback_a);
}

void test_replacement_rejection() {
    check(wardrobe_adapter::register_snapshot(callback_a), "callback A registration succeeds");
    check(!wardrobe_adapter::register_snapshot(callback_b), "different callback replacement is rejected");
    check(wardrobe_adapter::snapshot() == "callback-a", "rejected replacement leaves callback A active");
    wardrobe_adapter::unregister_snapshot(callback_a);
}

void test_wrong_owner_unregister() {
    check(wardrobe_adapter::register_snapshot(callback_a), "callback A registration for owner test succeeds");
    wardrobe_adapter::unregister_snapshot(callback_b);
    check(wardrobe_adapter::snapshot() == "callback-a",
          "unregister by the wrong owner does not clear callback A");
    wardrobe_adapter::unregister_snapshot(callback_a);
    check(wardrobe_adapter::snapshot() == kUnavailable,
          "matching owner unregister clears the callback");
}

void test_recursive_snapshot_is_guarded() {
    check(wardrobe_adapter::register_snapshot(recursive_callback),
          "recursive callback registration succeeds");
    check(wardrobe_adapter::snapshot() == "recursive-guarded",
          "same-thread recursive snapshot returns unavailable to the callback and outer query completes");
    wardrobe_adapter::unregister_snapshot(recursive_callback);
    check(wardrobe_adapter::snapshot() == kUnavailable,
          "recursive callback is unavailable after unregister");
}

void test_size_boundaries() {
    g_fixed.payload = "fixed-payload";
    g_fixed.return_override.store(kUsePayload, std::memory_order_relaxed);
    g_fixed.calls.store(0, std::memory_order_relaxed);
    check(wardrobe_adapter::register_snapshot(fixed_callback), "boundary callback registration succeeds");

    g_fixed.return_override.store(0, std::memory_order_relaxed);
    check(wardrobe_adapter::snapshot() == kUnavailable, "zero callback count is rejected");

    g_fixed.return_override.store(-1, std::memory_order_relaxed);
    check(wardrobe_adapter::snapshot() == kUnavailable, "negative callback count is rejected");

    g_fixed.return_override.store(kUsePayload, std::memory_order_relaxed);
    check(wardrobe_adapter::snapshot() == "fixed-payload", "ordinary positive callback count is accepted");

    g_fixed.return_override.store(kUsePayload, std::memory_order_relaxed);
    g_fixed.payload.assign(65535, 'x');
    const auto maximumAccepted = wardrobe_adapter::snapshot();
    check(maximumAccepted.size() == 65535, "count capacity-1 is accepted");
    check(maximumAccepted == std::string(65535, 'x'), "capacity-1 payload is copied without a terminator");

    g_fixed.return_override.store(65536, std::memory_order_relaxed);
    check(wardrobe_adapter::snapshot() == kUnavailable, "count equal to capacity is rejected");

    g_fixed.return_override.store(65537, std::memory_order_relaxed);
    check(wardrobe_adapter::snapshot() == kUnavailable, "count greater than capacity is rejected");

    g_fixed.return_override.store(kUsePayload, std::memory_order_relaxed);
    g_fixed.payload = "fixed-payload";
    check(g_fixed.last_capacity.load(std::memory_order_relaxed) == 65536,
          "bridge supplies the documented 65536-byte callback capacity");
    check(g_fixed.calls.load(std::memory_order_relaxed) == 6,
          "boundary cases invoke the callback once per snapshot");
    wardrobe_adapter::unregister_snapshot(fixed_callback);
}

void test_unregister_waits_for_inflight_callback() {
    {
        std::lock_guard lock{g_blocking.mutex};
        g_blocking.entered = false;
        g_blocking.release = false;
    }

    std::string queryResult;
    std::thread query([&] { queryResult = wardrobe_adapter::snapshot(); });

    bool entered = false;
    {
        std::unique_lock lock{g_blocking.mutex};
        entered = g_blocking.condition.wait_for(lock, std::chrono::seconds(2),
                                                [] { return g_blocking.entered; });
    }
    check(entered, "blocking callback entered before unregister test");

    std::atomic<bool> unregisterStarted{false};
    std::atomic<bool> unregisterReturned{false};
    std::thread unregisterer([&] {
        unregisterStarted.store(true, std::memory_order_release);
        wardrobe_adapter::unregister_snapshot(blocking_callback);
        unregisterReturned.store(true, std::memory_order_release);
    });
    while (!unregisterStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check(!unregisterReturned.load(std::memory_order_acquire),
          "unregister remains blocked while callback is in flight");

    {
        std::lock_guard lock{g_blocking.mutex};
        g_blocking.release = true;
    }
    g_blocking.condition.notify_all();
    query.join();
    unregisterer.join();

    check(queryResult == "inflight-payload", "in-flight snapshot completes after release");
    check(unregisterReturned.load(std::memory_order_acquire), "unregister completes after callback returns");
    check(wardrobe_adapter::snapshot() == kUnavailable,
          "callback is unavailable after the matching unregister completes");
}

} // namespace

int main() {
    test_unregistered_and_null_registration();
    test_correct_registration();
    test_replacement_rejection();
    test_wrong_owner_unregister();
    test_recursive_snapshot_is_guarded();
    test_size_boundaries();
    check(wardrobe_adapter::register_snapshot(blocking_callback),
          "blocking callback registration succeeds");
    test_unregister_waits_for_inflight_callback();

    if (g_failures == 0) {
        std::cout << "wardrobe adapter bridge tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " wardrobe adapter bridge test(s) failed\n";
    return 1;
}
