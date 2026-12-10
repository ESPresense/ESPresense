// Inbound MQTT reassembly with a size cap (MqttInbound.h), and the discovery topic set the
// stale-discovery prune checks (TopicHashSet.h).
#include <unity.h>

#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

#include "../../main/MqttInbound.h"
#include "../../main/TopicHashSet.h"

// Counts allocations, and can make the next nothrow one fail.
static size_t allocations = 0;
static bool failNext = false;
void* operator new(size_t n) {
    ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    std::abort();
}
void* operator new[](size_t n) { return operator new(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept {
    ++allocations;
    if (failNext) {
        failNext = false;
        return nullptr;
    }
    return std::malloc(n ? n : 1);
}
void* operator new[](size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }

namespace {

using R = MqttInbound::Result;

constexpr size_t MAX_PAYLOAD = 4096, MAX_TOPIC = 256;

std::string payload(const MqttInbound& in) { return std::string(in.payload(), in.payloadLen()); }
std::string topic(const MqttInbound& in) { return std::string(in.topic(), in.topicLen()); }

// What esp-mqtt does with a message larger than its 1024-byte buffer.
R feedChunked(MqttInbound& in, const std::string& t, const std::string& p, size_t chunk) {
    R r = R::Pending;
    for (size_t off = 0; off < p.size() || off == 0; off += chunk) {
        size_t const n = std::min(chunk, p.size() - off);
        r = in.feed(off == 0 ? t.data() : nullptr, off == 0 ? t.size() : 0, p.data() + off, n, off, p.size());
        if (off + n >= p.size()) break;
        if (r != R::Pending) return r;
    }
    return r;
}

void test_whole_message_passes_through_without_copy(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const t = "espresense/settings/tile:c19526aa1209/config";
    std::string const p = R"({"id":"keys:front","name":"Front Keys"})";
    size_t const a = allocations;
    TEST_ASSERT_TRUE(R::Ready == in.feed(t.data(), t.size(), p.data(), p.size(), 0, p.size()));
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    TEST_ASSERT_TRUE(in.payload() == p.data());
    TEST_ASSERT_TRUE(in.topic() == t.data());
    TEST_ASSERT_EQUAL_UINT(p.size(), in.payloadLen());
}

void test_empty_payload_is_a_whole_message(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const t = "espresense/settings/x/config";
    TEST_ASSERT_TRUE(R::Ready == in.feed(t.data(), t.size(), "", 0, 0, 0));
    TEST_ASSERT_EQUAL_UINT(0, in.payloadLen());
    TEST_ASSERT_EQUAL_STRING(t.c_str(), topic(in).c_str());
}

void test_chunks_are_reassembled_in_one_allocation(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const t = "espresense/rooms/office/known_macs/set";
    std::string p;
    for (int i = 0; i < 250; i++) p += "a4c138a4048c ";  // 3250 bytes, four chunks
    size_t const a = allocations;
    TEST_ASSERT_TRUE(R::Ready == feedChunked(in, t, p, 1024));
    TEST_ASSERT_EQUAL_UINT(a + 1, allocations);
    TEST_ASSERT_EQUAL_STRING(t.c_str(), topic(in).c_str());
    TEST_ASSERT_TRUE(payload(in) == p);
    TEST_ASSERT_EQUAL_UINT(t.size() + p.size(), in.held());
    in.release();
    TEST_ASSERT_EQUAL_UINT(0, in.held());
}

void test_exactly_the_cap_is_accepted(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const p(MAX_PAYLOAD, 'x');
    TEST_ASSERT_TRUE(R::Ready == feedChunked(in, "t/set", p, 1024));
    TEST_ASSERT_TRUE(payload(in) == p);
}

// A broker-supplied length past the cap is never allocated, and its later chunks are ignored.
void test_oversized_message_is_dropped_before_any_allocation(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const p(MAX_PAYLOAD + 1, 'x');
    size_t const a = allocations;
    TEST_ASSERT_TRUE(R::Dropped == in.feed("t/set", 5, p.data(), 1024, 0, p.size()));
    TEST_ASSERT_EQUAL_STRING("payload too large", in.reason());
    TEST_ASSERT_TRUE(R::Ignored == in.feed(nullptr, 0, p.data() + 1024, 1024, 1024, p.size()));
    TEST_ASSERT_TRUE(R::Ignored == in.feed(nullptr, 0, p.data() + 2048, 2049, 2048, p.size()));
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    // Even a whole one that size: dropped, not passed through.
    TEST_ASSERT_TRUE(R::Dropped == in.feed("t/set", 5, p.data(), p.size(), 0, p.size()));
    // The 2 GB a hostile broker could claim.
    TEST_ASSERT_TRUE(R::Dropped == in.feed("t/set", 5, p.data(), 1024, 0, 0x7fffffff));
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    // And the next message is fine.
    TEST_ASSERT_TRUE(R::Ready == in.feed("t/set", 5, "ON", 2, 0, 2));
}

void test_long_or_empty_topic_is_dropped(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const t(MAX_TOPIC + 1, 't');
    TEST_ASSERT_TRUE(R::Dropped == in.feed(t.data(), t.size(), "x", 1, 0, 1));
    TEST_ASSERT_EQUAL_STRING("topic too long", in.reason());
    TEST_ASSERT_TRUE(R::Dropped == in.feed("", 0, "x", 1, 0, 1));
    std::string const ok(MAX_TOPIC, 't');
    TEST_ASSERT_TRUE(R::Ready == in.feed(ok.data(), ok.size(), "x", 1, 0, 1));
}

void test_failed_allocation_drops_the_message(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const p(2000, 'x');
    failNext = true;
    TEST_ASSERT_TRUE(R::Dropped == in.feed("t/set", 5, p.data(), 1024, 0, p.size()));
    TEST_ASSERT_EQUAL_STRING("out of memory", in.reason());
    TEST_ASSERT_TRUE(R::Ignored == in.feed(nullptr, 0, p.data() + 1024, 976, 1024, p.size()));
    TEST_ASSERT_EQUAL_UINT(0, in.held());
}

void test_out_of_order_chunk_drops_and_frees(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const p(3000, 'x');
    TEST_ASSERT_TRUE(R::Pending == in.feed("t/set", 5, p.data(), 1024, 0, p.size()));
    TEST_ASSERT_TRUE(R::Dropped == in.feed(nullptr, 0, p.data() + 2048, 952, 2048, p.size()));
    TEST_ASSERT_EQUAL_STRING("chunk out of order", in.reason());
    TEST_ASSERT_EQUAL_UINT(0, in.held());
    TEST_ASSERT_TRUE(R::Ignored == in.feed(nullptr, 0, p.data() + 1024, 1024, 1024, p.size()));
    // A chunk claiming more than the total is out of order too.
    TEST_ASSERT_TRUE(R::Pending == in.feed("t/set", 5, p.data(), 1024, 0, p.size()));
    TEST_ASSERT_TRUE(R::Dropped == in.feed(nullptr, 0, p.data(), 2000, 1024, p.size()));
}

// A connection that drops mid-message: the next message's first chunk frees the partial one.
void test_new_message_replaces_an_unfinished_one(void) {
    MqttInbound in(MAX_PAYLOAD, MAX_TOPIC);
    std::string const p(3000, 'x');
    TEST_ASSERT_TRUE(R::Pending == in.feed("t/set", 5, p.data(), 1024, 0, p.size()));
    TEST_ASSERT_TRUE(R::Ready == in.feed("u/set", 5, "OFF", 3, 0, 3));
    TEST_ASSERT_EQUAL_STRING("OFF", payload(in).c_str());
    TEST_ASSERT_EQUAL_UINT(0, in.held());
}

void test_topic_set_insert_contains_erase(void) {
    TopicHashSet<4> s;
    s.insert("homeassistant/sensor/espresense_abcdef/uptime/config");
    s.insert("homeassistant/sensor/espresense_abcdef/free_mem/config");
    s.insert("homeassistant/sensor/espresense_abcdef/uptime/config");  // again: no second entry
    TEST_ASSERT_EQUAL_UINT(2, s.size());
    TEST_ASSERT_TRUE(s.contains("homeassistant/sensor/espresense_abcdef/uptime/config"));
    TEST_ASSERT_FALSE(s.contains("homeassistant/sensor/espresense_abcdef/count/config"));
    s.erase("homeassistant/sensor/espresense_abcdef/uptime/config");
    TEST_ASSERT_FALSE(s.contains("homeassistant/sensor/espresense_abcdef/uptime/config"));
    TEST_ASSERT_TRUE(s.contains("homeassistant/sensor/espresense_abcdef/free_mem/config"));
    s.erase("never/added");
    TEST_ASSERT_EQUAL_UINT(1, s.size());
    TEST_ASSERT_TRUE(s.complete());
}

// Past capacity the set can't vouch for what it dropped, so the prune must be skipped.
void test_topic_set_overflow_is_reported_until_cleared(void) {
    TopicHashSet<2> s;
    s.insert("a");
    s.insert("b");
    TEST_ASSERT_TRUE(s.complete());
    s.insert("c");
    TEST_ASSERT_FALSE(s.complete());
    TEST_ASSERT_FALSE(s.contains("c"));
    s.clear();
    TEST_ASSERT_TRUE(s.complete());
    TEST_ASSERT_EQUAL_UINT(0, s.size());
    TEST_ASSERT_FALSE(s.contains("a"));
}

void test_topic_set_never_allocates(void) {
    TopicHashSet<96> s;
    size_t const a = allocations;
    char topic[80];
    for (int i = 0; i < 96; i++) {
        std::snprintf(topic, sizeof(topic), "homeassistant/sensor/espresense_abcdef/s%d/config", i);
        s.insert(topic);
    }
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    TEST_ASSERT_EQUAL_UINT(96, s.size());  // no collisions among these
    TEST_ASSERT_TRUE(s.complete());
}

}  // namespace

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_whole_message_passes_through_without_copy);
    RUN_TEST(test_empty_payload_is_a_whole_message);
    RUN_TEST(test_chunks_are_reassembled_in_one_allocation);
    RUN_TEST(test_exactly_the_cap_is_accepted);
    RUN_TEST(test_oversized_message_is_dropped_before_any_allocation);
    RUN_TEST(test_long_or_empty_topic_is_dropped);
    RUN_TEST(test_failed_allocation_drops_the_message);
    RUN_TEST(test_out_of_order_chunk_drops_and_frees);
    RUN_TEST(test_new_message_replaces_an_unfinished_one);
    RUN_TEST(test_topic_set_insert_contains_erase);
    RUN_TEST(test_topic_set_overflow_is_reported_until_cleared);
    RUN_TEST(test_topic_set_never_allocates);
    return UNITY_END();
}
