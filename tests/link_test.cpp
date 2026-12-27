// Tests of the server-to-server link: the message and record bytes of wirecore/link/, that libzmq is linked and
// works, and link_hub (connection notices, PING/PONG, liveness, sending) between real ZeroMQ sockets on 127.0.0.1.
// The expected bytes are the wire contract (docs/protocol.md section 17). Change them only with the wire.
// `link_test --verbose` prints the server log at debug level; without it the log is dropped.
//
// 서버 간 link 테스트: wirecore/link/의 메시지와 레코드 바이트, libzmq가 링크되고 동작하는지, 그리고 127.0.0.1
// 위의 실제 ZeroMQ 소켓 사이에서 link_hub(연결 알림, PING/PONG, 생존, 송신)를 확인한다.
// 기대 바이트열은 와이어 계약이다(docs/protocol.md 17절). 와이어를 바꿀 때만 고친다.
// `link_test --verbose`는 서버 로그를 debug 수준으로 찍는다. 없으면 로그는 버려진다.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <asio.hpp>
#include <zmq.h>

#include "wirecore/link/link_coalescer.h"
#include "wirecore/link/link_hub.h"
#include "wirecore/link/link_sender.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/link/record.h"
#include "wirecore/lpn/sid.h"
#include "wirecore/testing/test_support.h"

#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            std::cerr << __FILE__ << ":" << __LINE__ << " CHECK failed: " #cond "\n";                                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    }                                                                                                                  \
    while (0)

namespace
{

void test_zmq_version()
{
    int major = 0;
    int minor = 0;
    int patch = 0;
    zmq_version(&major, &minor, &patch);
    CHECK(major == 4 && minor == 3 && patch == 5);
}

void test_inproc_roundtrip()
{
    void* context = zmq_ctx_new();
    CHECK(context != nullptr);
    void* server = zmq_socket(context, ZMQ_PAIR);
    void* client = zmq_socket(context, ZMQ_PAIR);
    CHECK(server != nullptr && client != nullptr);

    // A broken link must fail the test, not hang it.
    // link가 망가지면 테스트는 멈추지 말고 실패해야 한다.
    const int timeout_ms = 5000;
    CHECK(zmq_setsockopt(server, ZMQ_RCVTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);
    CHECK(zmq_setsockopt(client, ZMQ_SNDTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);

    CHECK(zmq_bind(server, "inproc://t") == 0);
    CHECK(zmq_connect(client, "inproc://t") == 0);

    CHECK(zmq_send(client, "ping", 4, 0) == 4);
    char received[16] = {};
    CHECK(zmq_recv(server, received, sizeof(received), 0) == 4);
    CHECK(std::memcmp(received, "ping", 4) == 0);

    CHECK(zmq_close(client) == 0);
    CHECK(zmq_close(server) == 0);
    CHECK(zmq_ctx_term(context) == 0);
}

// The payload of every example: a 6-byte LPN DATA payload.
// 모든 예제의 페이로드: 6바이트 LPN DATA 페이로드.
const std::vector<char> PAYLOAD = {'\x87', '\x29', '\x27', '\xDF', '\x0A', '\x00'};

std::vector<char> bytes(std::initializer_list<int> values)
{
    std::vector<char> out;
    for (const int v : values)
    {
        out.push_back(static_cast<char>(v));
    }
    return out;
}

std::uint64_t example_sid()
{
    return lpn::sid::parse("0.0.2.1").value().value();
}

void test_record_bytes()
{
    std::vector<char> data;
    slink::append_client(data, slink::control::data, 11, 7, PAYLOAD);
    CHECK(data ==
          bytes({0x00, 0x00, 0x00, 0x0C, 0x03, 0x0B, 0x00, 0x00, 0x00, 0x07, 0x87, 0x29, 0x27, 0xDF, 0x0A, 0x00}));

    std::vector<char> multicast;
    const std::uint32_t ctxs[] = {7, 9};
    slink::append_multicast(multicast, 11, ctxs, PAYLOAD);
    CHECK(multicast == bytes({0x00, 0x00, 0x00, 0x12, 0x10, 0x0B, 0x00, 0x02, 0x00, 0x00, 0x00,
                              0x07, 0x00, 0x00, 0x00, 0x09, 0x87, 0x29, 0x27, 0xDF, 0x0A, 0x00}));

    std::vector<char> keepalive;
    slink::append_client(keepalive, slink::control::keepalive, 11, 7);
    CHECK(keepalive == bytes({0x00, 0x00, 0x00, 0x06, 0x06, 0x0B, 0x00, 0x00, 0x00, 0x07}));

    // The other controls without a body, tunnel 11, ctx 7: CONNECT 01, DISCONNECT 02, FAILED 04, CLOSE 11.
    // 본문이 없는 나머지 control, 터널 11, ctx 7: CONNECT 01, DISCONNECT 02, FAILED 04, CLOSE 11.
    auto bodiless = [](slink::control c)
    {
        std::vector<char> out;
        slink::append_client(out, c, 11, 7);
        return out;
    };
    CHECK(bodiless(slink::control::connect) == bytes({0x00, 0x00, 0x00, 0x06, 0x01, 0x0B, 0x00, 0x00, 0x00, 0x07}));
    CHECK(bodiless(slink::control::disconnect) == bytes({0x00, 0x00, 0x00, 0x06, 0x02, 0x0B, 0x00, 0x00, 0x00, 0x07}));
    CHECK(bodiless(slink::control::failed) == bytes({0x00, 0x00, 0x00, 0x06, 0x04, 0x0B, 0x00, 0x00, 0x00, 0x07}));
    CHECK(bodiless(slink::control::close) == bytes({0x00, 0x00, 0x00, 0x06, 0x11, 0x0B, 0x00, 0x00, 0x00, 0x07}));

    // client_record_size is what append_client adds.
    // client_record_size는 append_client가 더하는 바이트 수다.
    static_assert(slink::client_record_size(0) == 10);
    CHECK(data.size() == slink::client_record_size(PAYLOAD.size()));
    CHECK(keepalive.size() == slink::client_record_size(0));
    // multicast_record_size is what append_multicast adds.
    // multicast_record_size는 append_multicast가 더하는 바이트 수다.
    static_assert(slink::multicast_record_size(1, 0) == 12);
    CHECK(multicast.size() == slink::multicast_record_size(2, PAYLOAD.size()));
}

void test_record_roundtrip()
{
    std::vector<char> batch;
    slink::append_client(batch, slink::control::data, 11, 7, PAYLOAD);
    const std::uint32_t ctxs[] = {7, 9};
    slink::append_multicast(batch, 11, ctxs, PAYLOAD);
    slink::append_client(batch, slink::control::keepalive, 11, 7);

    int seen = 0;
    const auto skipped = slink::for_each_record(batch,
                                                [&](const slink::record& r)
                                                {
                                                    const std::vector<char> payload(r.payload.begin(), r.payload.end());
                                                    switch (seen++)
                                                    {
                                                    case 0:
                                                    {
                                                        CHECK(r.c == slink::control::data);
                                                        CHECK(r.tunnel == 11 && r.ctx == 7);
                                                        CHECK(payload == PAYLOAD);
                                                        break;
                                                    }
                                                    case 1:
                                                    {
                                                        CHECK(r.c == slink::control::multicast);
                                                        CHECK(r.tunnel == 11 && r.count == 2);
                                                        CHECK(r.multicast_ctx(0) == 7);
                                                        CHECK(r.multicast_ctx(1) == 9);
                                                        CHECK(payload == PAYLOAD);
                                                        break;
                                                    }
                                                    default:
                                                    {
                                                        CHECK(r.c == slink::control::keepalive);
                                                        CHECK(r.tunnel == 11 && r.ctx == 7);
                                                        CHECK(payload.empty());
                                                        break;
                                                    }
                                                    }
                                                });
    CHECK(seen == 3);
    CHECK(skipped == 0);
}

bool is_protocol_error(const std::vector<char>& batch)
{
    try
    {
        slink::for_each_record(batch,
                               [](const slink::record&)
                               {
                               });
    }
    catch (const slink::protocol_error&)
    {
        return true;
    }
    return false;
}

template <class F>
bool is_invalid_argument(F&& f)
{
    try
    {
        f();
    }
    catch (const std::invalid_argument&)
    {
        return true;
    }
    return false;
}

void test_record_errors()
{
    // the length runs past the end of the batch / 길이가 묶음 끝을 넘는다
    CHECK(is_protocol_error(bytes({0x00, 0x00, 0x00, 0x07, 0x03, 0x0B, 0x00, 0x00, 0x00, 0x07})));
    // the length prefix itself is cut off / 길이 필드 자체가 잘렸다
    CHECK(is_protocol_error(bytes({0x00, 0x00, 0x00})));
    // an empty record / 빈 레코드
    CHECK(is_protocol_error(bytes({0x00, 0x00, 0x00, 0x00})));
    // a client record of 3 bytes / 3바이트짜리 클라이언트 레코드
    CHECK(is_protocol_error(bytes({0x00, 0x00, 0x00, 0x03, 0x03, 0x0B, 0x00})));
    // MULTICAST shorter than its header / 헤더보다 짧은 MULTICAST
    CHECK(is_protocol_error(bytes({0x00, 0x00, 0x00, 0x03, 0x10, 0x0B, 0x00})));
    // MULTICAST with count 3 but two ctxs / count는 3인데 ctx가 2개인 MULTICAST
    CHECK(is_protocol_error(
        bytes({0x00, 0x00, 0x00, 0x0C, 0x10, 0x0B, 0x00, 0x03, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x09})));
    // MULTICAST with count 0 / count가 0인 MULTICAST
    CHECK(is_protocol_error(bytes({0x00, 0x00, 0x00, 0x04, 0x10, 0x0B, 0x00, 0x00})));

    // An unknown control skips only that record: 99, and 32, which no record uses.
    // 모르는 control은 그 레코드만 건너뛴다: 99, 그리고 어느 레코드도 쓰지 않는 32.
    std::vector<char> batch = bytes({0x00, 0x00, 0x00, 0x02, 99, 0x00, 0x00, 0x00, 0x00, 0x01, 0x20});
    slink::append_client(batch, slink::control::data, 11, 7, PAYLOAD);
    int calls = 0;
    const auto skipped = slink::for_each_record(batch,
                                                [&](const slink::record& r)
                                                {
                                                    CHECK(r.c == slink::control::data);
                                                    ++calls;
                                                });
    CHECK(calls == 1);
    CHECK(skipped == 2);

    // The records before a bad one are delivered before the throw: echo_service and gateway_link rely on it.
    // 잘못된 레코드 앞의 레코드는 throw 전에 전달된다. echo_service와 gateway_link가 이것에 기댄다.
    std::vector<char> good_then_bad;
    slink::append_client(good_then_bad, slink::control::data, 11, 7, PAYLOAD);
    slink::append_client(good_then_bad, slink::control::keepalive, 11, 8);
    const std::vector<char> past_end = bytes({0x00, 0x00, 0x00, 0x07, 0x03, 0x0B, 0x00});
    good_then_bad.insert(good_then_bad.end(), past_end.begin(), past_end.end());
    std::vector<std::uint32_t> delivered;
    bool threw = false;
    try
    {
        slink::for_each_record(good_then_bad,
                               [&](const slink::record& r)
                               {
                                   delivered.push_back(r.ctx);
                               });
    }
    catch (const slink::protocol_error&)
    {
        threw = true;
    }
    CHECK(threw);
    CHECK(delivered == std::vector<std::uint32_t>({7, 8}));

    std::vector<char> out;
    CHECK(is_invalid_argument(
        [&]
        {
            slink::append_client(out, static_cast<slink::control>(32), 11, 7);
        }));
    CHECK(is_invalid_argument(
        [&]
        {
            slink::append_client(out, slink::control::multicast, 11, 7);
        }));
    CHECK(is_invalid_argument(
        [&]
        {
            slink::append_multicast(out, 11, {}, PAYLOAD);
        }));
    const std::vector<std::uint32_t> too_many(slink::MAX_MULTICAST + 1u, 1);
    CHECK(is_invalid_argument(
        [&]
        {
            slink::append_multicast(out, 11, too_many, PAYLOAD);
        }));
    CHECK(out.empty());
}

void test_routing_id()
{
    const auto id = slink::routing_id(example_sid());
    CHECK(std::vector<char>(id.begin(), id.end()) == bytes({0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01}));
    CHECK(slink::routing_id_sid(id) == example_sid());
    // ZeroMQ makes up a 5-byte id for a peer that sets none.
    // id를 정하지 않은 상대에게 ZeroMQ는 5바이트 id를 만든다.
    CHECK(!slink::routing_id_sid(bytes({0x00, 0x6B, 0x8B, 0x45, 0x67})).has_value());
}

void test_classify_message()
{
    using slink::message_kind;
    static_assert(slink::PING_BYTE == 0x00 && slink::PONG_BYTE == 0x01 && slink::MIN_BATCH_MESSAGE_SIZE == 5);

    CHECK(slink::classify_message({}) == message_kind::connection_notice);
    CHECK(slink::classify_message(bytes({0x00})) == message_kind::ping);
    CHECK(slink::classify_message(bytes({0x01})) == message_kind::pong);
    CHECK(slink::classify_message(bytes({0x02})) == message_kind::malformed);
    CHECK(slink::classify_message(bytes({0xFF})) == message_kind::malformed);
    CHECK(slink::classify_message(bytes({0x00, 0x00})) == message_kind::malformed);
    CHECK(slink::classify_message(bytes({0x00, 0x00, 0x00})) == message_kind::malformed);
    CHECK(slink::classify_message(bytes({0x00, 0x00, 0x00, 0x01})) == message_kind::malformed);

    std::vector<char> data;
    slink::append_client(data, slink::control::data, 11, 7, PAYLOAD);
    CHECK(slink::classify_message(data) == message_kind::batch);
    // A batch is only sized here; its records are checked later.
    // 묶음은 여기서 크기만 본다. 레코드는 나중에 검사한다.
    CHECK(slink::classify_message(bytes({0x00, 0x00, 0x00, 0x01, 0x03})) == message_kind::batch);
}

// ---- link_coalescer ----

using indices = std::vector<std::size_t>;

void test_coalescer_joins_in_order()
{
    link_coalescer c;
    c.add(1, 0, 10);
    c.add(1, 1, 20);
    c.add(1, 2, 30);
    const auto groups = c.take();
    CHECK(groups.size() == 1);
    CHECK(groups[0].peer == 1 && groups[0].items == indices({0, 1, 2}) && groups[0].bytes == 60);
    // take() leaves it empty.
    // take()는 그것을 비운다.
    CHECK(c.take().empty());
}

void test_coalescer_splits_at_limit()
{
    constexpr std::size_t KIB_100 = 100 * 1024;
    link_coalescer c;
    c.add(1, 0, KIB_100);
    c.add(1, 1, KIB_100);
    c.add(1, 2, KIB_100);
    const auto groups = c.take();
    CHECK(groups.size() == 2);
    CHECK(groups[0].peer == 1 && groups[0].items == indices({0, 1}) && groups[0].bytes == 2 * KIB_100);
    CHECK(groups[1].peer == 1 && groups[1].items == indices({2}) && groups[1].bytes == KIB_100);
}

void test_coalescer_large_batch_alone()
{
    link_coalescer c;
    c.add(1, 0, 10);
    c.add(1, 1, slink::MAX_BATCH_BYTES + 1);
    c.add(1, 2, 10);
    const auto groups = c.take();
    CHECK(groups.size() == 3);
    CHECK(groups[0].items == indices({0}) && groups[0].bytes == 10);
    CHECK(groups[1].items == indices({1}) && groups[1].bytes == slink::MAX_BATCH_BYTES + 1);
    CHECK(groups[2].items == indices({2}) && groups[2].bytes == 10);
}

void test_coalescer_two_peers()
{
    link_coalescer c;
    c.add(1, 0, 10);
    c.add(2, 1, 10);
    c.add(1, 2, 10);
    c.add(2, 3, 10);
    const auto groups = c.take();
    CHECK(groups.size() == 2);
    CHECK(groups[0].peer == 1 && groups[0].items == indices({0, 2}) && groups[0].bytes == 20);
    CHECK(groups[1].peer == 2 && groups[1].items == indices({1, 3}) && groups[1].bytes == 20);
}

void test_coalescer_drop_peer()
{
    link_coalescer c;
    c.add(1, 0, 10);
    c.add(2, 1, 10);
    c.add(1, 2, slink::MAX_BATCH_BYTES); // closes peer 1's first group / 상대 1의 첫 묶음을 닫는다
    c.add(1, 3, 10);
    c.drop(1);
    const auto groups = c.take();
    CHECK(groups.size() == 1);
    CHECK(groups[0].peer == 2 && groups[0].items == indices({1}) && groups[0].bytes == 10);
}

// ---- link_hub ----

using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

const std::uint64_t ROUTER_SID = lpn::sid::parse("0.0.11.1").value().value();
const std::uint64_t GATEWAY_SID = lpn::sid::parse("0.0.2.1").value().value();

// Short timings so the tests are quick. Every wait below is bounded.
// 테스트가 빨리 끝나도록 짧은 타이밍을 쓴다. 아래의 모든 대기에는 한도가 있다.
constexpr auto TEST_PING = 100ms;
constexpr auto TEST_DEAD = 500ms;

link_options router_options()
{
    link_options o;
    o.self = lpn::sid::from_value(ROUTER_SID);
    o.role = link_role::router;
    o.bind_endpoint = "tcp://127.0.0.1:0";
    o.ping_interval = TEST_PING;
    o.dead_after = TEST_DEAD;
    return o;
}

std::string local_endpoint(std::uint16_t port)
{
    return "tcp://127.0.0.1:" + std::to_string(port);
}

link_options dealer_options(std::uint16_t port)
{
    link_options o;
    o.self = lpn::sid::from_value(GATEWAY_SID);
    o.role = link_role::dealer;
    o.peers.push_back({lpn::sid::from_value(ROUTER_SID), local_endpoint(port)});
    o.ping_interval = TEST_PING;
    o.dead_after = TEST_DEAD;
    return o;
}

// Polls `done` every 5 ms until it is true or `limit` passes.
// `done`이 참이 되거나 `limit`이 지날 때까지 5 ms마다 확인한다.
template <class F>
bool wait_until(F&& done, std::chrono::milliseconds limit)
{
    const auto deadline = clock_type::now() + limit;
    while (!done())
    {
        if (clock_type::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

struct hub_event
{
    enum class kind
    {
        up,
        down,
    };
    kind k;
    std::uint64_t sid = 0;
    clock_type::time_point at;
    std::uint32_t generation = 0; // up only / up만
};

struct received_batch
{
    std::uint64_t sid = 0;
    std::vector<char> bytes;
};

// Records what a hub reports. The hooks are set before start() and run on the link thread.
// The test thread reads the records through the locked accessors.
//
// hub가 알리는 것을 기록한다. 훅은 start() 전에 정하고 link 스레드에서 돈다.
// 테스트 스레드는 잠금이 있는 접근자로 기록을 읽는다.
class recording_handler : public link_handler
{
public:
    link_hub* hub = nullptr;
    std::function<void(link_hub&, std::uint64_t, std::span<const char>)> batch_hook;
    std::function<void(link_hub&)> tick_hook;

    void on_peer_up(std::uint64_t sid, std::uint32_t generation) override
    {
        std::lock_guard lock(mutex_);
        events_.push_back({hub_event::kind::up, sid, clock_type::now(), generation});
    }

    void on_peer_down(std::uint64_t sid) override
    {
        std::lock_guard lock(mutex_);
        events_.push_back({hub_event::kind::down, sid, clock_type::now()});
    }

    void on_batch(std::uint64_t sid, std::span<const char> batch) override
    {
        // Parsed as a real handler does: a broken batch throws protocol_error to the hub.
        // 실제 handler처럼 파싱한다. 망가진 묶음은 hub에 protocol_error를 던진다.
        slink::for_each_record(batch,
                               [](const slink::record&)
                               {
                               });
        {
            std::lock_guard lock(mutex_);
            batches_.push_back({sid, std::vector<char>(batch.begin(), batch.end())});
        }
        if (batch_hook)
        {
            batch_hook(*hub, sid, batch);
        }
    }

    void on_tick(clock_type::time_point) override
    {
        if (tick_hook)
        {
            tick_hook(*hub);
        }
    }

    std::vector<hub_event> events() const
    {
        std::lock_guard lock(mutex_);
        return events_;
    }

    std::vector<hub_event> ups() const
    {
        return only(hub_event::kind::up);
    }

    std::vector<hub_event> downs() const
    {
        return only(hub_event::kind::down);
    }

    // The generation of the last up, or 0 before the first.
    // 마지막 up의 generation. 첫 up 전에는 0.
    std::uint32_t generation() const
    {
        const auto all = ups();
        return all.empty() ? 0 : all.back().generation;
    }

    std::vector<received_batch> batches() const
    {
        std::lock_guard lock(mutex_);
        return batches_;
    }

private:
    std::vector<hub_event> only(hub_event::kind k) const
    {
        std::vector<hub_event> out;
        for (const auto& e : events())
        {
            if (e.k == k)
            {
                out.push_back(e);
            }
        }
        return out;
    }

    mutable std::mutex mutex_;
    std::vector<hub_event> events_;
    std::vector<received_batch> batches_;
};

// A hub with its handler, started.
// handler와 함께 시작한 hub.
struct running_hub
{
    recording_handler handler;
    link_hub hub;

    explicit running_hub(link_options o)
        : hub(std::move(o), handler)
    {
        handler.hub = &hub;
    }

    void start()
    {
        hub.init_instance();
        hub.start();
    }

    ~running_hub()
    {
        hub.stop();
        hub.exit_instance();
    }
};

bool both_up(const running_hub& a, const running_hub& b)
{
    return wait_until(
        [&]
        {
            return !a.handler.ups().empty() && !b.handler.ups().empty();
        },
        2000ms);
}

std::vector<char> data_batch()
{
    std::vector<char> data;
    slink::append_client(data, slink::control::data, 11, 7, PAYLOAD);
    return data;
}

const std::vector<char> PING = {slink::PING_BYTE};
const std::vector<char> PONG = {slink::PONG_BYTE};

void test_hub_connect()
{
    running_hub router(router_options());
    router.start();
    CHECK(router.hub.bound_port() != 0);
    running_hub dealer(dealer_options(router.hub.bound_port()));
    dealer.start();

    // Both sides come up from the other's connection notice.
    // 양쪽 모두 상대의 연결 알림으로 살아난다.
    CHECK(both_up(router, dealer));
    CHECK(router.handler.ups()[0].sid == GATEWAY_SID);
    CHECK(dealer.handler.ups()[0].sid == ROUTER_SID);

    // PING and PONG keep both up past dead_after.
    // PING과 PONG이 dead_after가 지나도 양쪽을 살려 둔다.
    std::this_thread::sleep_for(TEST_DEAD + 200ms);
    CHECK(router.handler.downs().empty() && dealer.handler.downs().empty());
    CHECK(router.handler.ups().size() == 1 && dealer.handler.ups().size() == 1);
    CHECK(router.handler.batches().empty() && dealer.handler.batches().empty());
}

void test_hub_batch()
{
    running_hub router(router_options());
    std::atomic<bool> hook_ok{true};
    router.handler.batch_hook = [&](link_hub& hub, std::uint64_t sid, std::span<const char> batch)
    {
        hook_ok = hook_ok && hub.peer_alive(sid) && !hub.peer_alive(ROUTER_SID);
        hook_ok = hook_ok && !hub.send_now(ROUTER_SID, batch); // not a peer / 상대가 아니다
        hook_ok = hook_ok && hub.send_now(sid, batch);
    };
    router.start();
    running_hub dealer(dealer_options(router.hub.bound_port()));
    dealer.hub.init_instance();
    link_sender sender = dealer.hub.make_sender();
    dealer.hub.start();
    CHECK(both_up(router, dealer));

    std::vector<char> batch;
    slink::append_client(batch, slink::control::data, 11, 7, PAYLOAD);
    slink::append_client(batch, slink::control::keepalive, 11, 8);
    const std::vector<char> small = batch;
    const std::uint32_t generation = dealer.handler.generation();
    CHECK(generation == 1);
    sender.send(ROUTER_SID, generation, std::move(batch));

    // MAX_BATCH_BYTES is where a sender flushes, not a cap: a bigger batch is carried whole.
    // MAX_BATCH_BYTES는 송신자가 내보내는 크기이지 상한이 아니다. 더 큰 묶음도 통째로 간다.
    std::vector<char> big;
    const std::vector<char> filler(slink::MAX_BATCH_BYTES, 'x');
    slink::append_client(big, slink::control::data, 11, 7, filler);
    const std::vector<char> big_copy = big;
    sender.send(ROUTER_SID, generation, std::move(big));
    sender.send(ROUTER_SID, generation, {}); // not sent / 보내지 않는다

    CHECK(wait_until(
        [&]
        {
            return router.handler.batches().size() >= 2 && dealer.handler.batches().size() >= 2;
        },
        2000ms));
    const auto at_router = router.handler.batches();
    const auto at_dealer = dealer.handler.batches();
    CHECK(at_router.size() == 2 && at_dealer.size() == 2);
    CHECK(at_router[0].sid == GATEWAY_SID && at_router[0].bytes == small);
    CHECK(at_router[1].sid == GATEWAY_SID && at_router[1].bytes == big_copy);
    CHECK(at_dealer[0].sid == ROUTER_SID && at_dealer[0].bytes == small);
    CHECK(at_dealer[1].sid == ROUTER_SID && at_dealer[1].bytes == big_copy);
    CHECK(hook_ok);
}

void test_hub_restart()
{
    running_hub router(router_options());
    router.start();
    const std::uint16_t port = router.hub.bound_port();
    {
        running_hub dealer(dealer_options(port));
        dealer.start();
        CHECK(both_up(router, dealer));
    }

    // The same gateway sid comes back at once on a new connection.
    // 같은 gateway sid가 새 연결로 곧바로 돌아온다.
    running_hub again(dealer_options(port));
    const auto restarted = clock_type::now();
    again.start();
    CHECK(wait_until(
        [&]
        {
            return router.handler.ups().size() >= 2;
        },
        2000ms));
    const auto events = router.handler.events();
    CHECK(events.size() == 3);
    CHECK(events[0].k == hub_event::kind::up && events[1].k == hub_event::kind::down &&
          events[2].k == hub_event::kind::up);
    CHECK(events[1].sid == GATEWAY_SID && events[2].sid == GATEWAY_SID);
    // Caught by the connection notice, sooner than dead_after.
    // dead_after보다 빨리, 연결 알림으로 잡힌다.
    CHECK(events[2].at - restarted < TEST_DEAD);
    CHECK(wait_until(
        [&]
        {
            return !again.handler.ups().empty();
        },
        2000ms));
}

// A DEALER the test drives by hand, as a gateway would. With ZMQ_PROBE_ROUTER it sends a connection notice on
// connecting; without a routing id ZeroMQ makes up a 5-byte one.
//
// gateway처럼 테스트가 손으로 다루는 DEALER. ZMQ_PROBE_ROUTER가 있으면 연결할 때 연결 알림을 보낸다. routing
// id가 없으면 ZeroMQ가 5바이트 id를 만든다.
struct raw_dealer
{
    void* context = zmq_ctx_new();
    void* socket = nullptr;

    explicit raw_dealer(std::uint16_t port, int rcvhwm = 1000, bool with_routing_id = true)
    {
        socket = zmq_socket(context, ZMQ_DEALER);
        CHECK(socket != nullptr);
        if (with_routing_id)
        {
            const auto id = slink::routing_id(GATEWAY_SID);
            CHECK(zmq_setsockopt(socket, ZMQ_ROUTING_ID, id.data(), id.size()) == 0);
        }
        const int one = 1;
        CHECK(zmq_setsockopt(socket, ZMQ_PROBE_ROUTER, &one, sizeof(one)) == 0);
        const int zero = 0;
        CHECK(zmq_setsockopt(socket, ZMQ_LINGER, &zero, sizeof(zero)) == 0);
        CHECK(zmq_setsockopt(socket, ZMQ_RCVHWM, &rcvhwm, sizeof(rcvhwm)) == 0);
        const int small_buffer = 4096;
        CHECK(zmq_setsockopt(socket, ZMQ_RCVBUF, &small_buffer, sizeof(small_buffer)) == 0);
        const int timeout_ms = 2000;
        CHECK(zmq_setsockopt(socket, ZMQ_SNDTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);
        CHECK(zmq_setsockopt(socket, ZMQ_RCVTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);
        CHECK(zmq_connect(socket, local_endpoint(port).c_str()) == 0);
    }

    void send(const std::vector<char>& message, int flags = 0)
    {
        CHECK(zmq_send(socket, message.data(), message.size(), flags) == static_cast<int>(message.size()));
    }

    // The next message, waiting up to 2 seconds; nullopt if none came. flags ZMQ_DONTWAIT does not wait.
    // 다음 메시지. 2초까지 기다리고, 오지 않으면 nullopt. flags가 ZMQ_DONTWAIT면 기다리지 않는다.
    std::optional<std::vector<char>> receive(int flags = 0)
    {
        std::vector<char> body(1024);
        const int size = zmq_recv(socket, body.data(), body.size(), flags);
        if (size < 0)
        {
            return std::nullopt;
        }
        body.resize(static_cast<std::size_t>(size));
        return body;
    }

    // Drops everything received so far.
    // 지금까지 받은 것을 모두 버린다.
    void drain()
    {
        while (receive(ZMQ_DONTWAIT))
        {
        }
    }

    ~raw_dealer()
    {
        zmq_close(socket);
        zmq_ctx_term(context);
    }
};

void test_hub_silence()
{
    running_hub router(router_options());
    router.start();
    // Stays connected and says nothing after its connection notice, so only silence tells.
    // 연결 알림 뒤에는 연결을 둔 채 아무 말도 하지 않는다. 그래서 조용함만이 알려 준다.
    const auto connected = clock_type::now();
    raw_dealer raw(router.hub.bound_port());
    CHECK(wait_until(
        [&]
        {
            return !router.handler.downs().empty();
        },
        2000ms + TEST_DEAD));
    const auto down = router.handler.downs()[0];
    CHECK(down.sid == GATEWAY_SID);
    // The notice came after `connected`, so silence cannot be declared before this.
    // 연결 알림은 `connected` 뒤에 왔으므로 이보다 먼저 조용함을 선언할 수 없다.
    CHECK(down.at - connected >= TEST_DEAD);
    CHECK(router.handler.ups().size() == 1);
}

void test_hub_dead_gateway()
{
    running_hub router(router_options());
    router.start();
    auto ups = [&]
    {
        return router.handler.ups().size();
    };
    auto downs = [&]
    {
        return router.handler.downs().size();
    };
    auto batches = [&]
    {
        return router.handler.batches().size();
    };

    // The ROUTER's connection notice reaches a DEALER: its first message is empty.
    // ROUTER의 연결 알림은 DEALER에 닿는다. 첫 메시지가 빈 메시지다.
    auto first = std::make_unique<raw_dealer>(router.hub.bound_port());
    const auto notice = first->receive();
    CHECK(notice.has_value() && notice->empty());
    CHECK(wait_until(
        [&]
        {
            return ups() == 1;
        },
        2000ms));
    CHECK(router.handler.ups()[0].sid == GATEWAY_SID);

    // The router PINGs it, and answers its PING with a PONG.
    // router는 그것에 PING을 하고, 그것의 PING에는 PONG으로 답한다.
    first->send(PING);
    bool ping_seen = false;
    bool pong_seen = false;
    const auto until = clock_type::now() + 2000ms;
    while (!(ping_seen && pong_seen) && clock_type::now() < until)
    {
        const auto m = first->receive();
        CHECK(m.has_value());
        ping_seen = ping_seen || *m == PING;
        pong_seen = pong_seen || *m == PONG;
    }
    CHECK(ping_seen && pong_seen);

    // It falls silent: down. From then on the router sends it nothing, PONG included, and drops its messages.
    // 그것이 조용해진다: down. 그 뒤로 router는 그것에 PONG을 포함해 아무것도 보내지 않고 그 메시지를 버린다.
    CHECK(wait_until(
        [&]
        {
            return downs() == 1;
        },
        TEST_DEAD + 300ms));
    first->drain();
    std::this_thread::sleep_for(100ms);
    first->drain();
    first->send(PING);
    first->send(data_batch());
    std::this_thread::sleep_for(300ms);
    CHECK(!first->receive(ZMQ_DONTWAIT).has_value());
    CHECK(ups() == 1 && downs() == 1 && batches() == 0);
    first.reset();

    // A new connection with the same routing id is a new peer: up, and its data is delivered.
    // 같은 routing id의 새 연결은 새 상대다: up, 그리고 그 데이터는 전달된다.
    auto second = std::make_unique<raw_dealer>(router.hub.bound_port());
    CHECK(wait_until(
        [&]
        {
            return ups() == 2;
        },
        2000ms));
    second->send(data_batch());
    CHECK(wait_until(
        [&]
        {
            return batches() == 1;
        },
        2000ms));

    // Another new connection while it is up: down, then up at once, well before dead_after.
    // 살아 있는 동안 또 새 연결: down 다음 곧바로 up. dead_after보다 훨씬 빠르다.
    const auto reconnected = clock_type::now();
    raw_dealer third(router.hub.bound_port());
    CHECK(wait_until(
        [&]
        {
            return ups() == 3;
        },
        2000ms));
    const auto events = router.handler.events();
    CHECK(events.size() == 5);
    CHECK(events[3].k == hub_event::kind::down && events[4].k == hub_event::kind::up);
    CHECK(events[4].at - reconnected < TEST_DEAD);
    third.send(data_batch());
    CHECK(wait_until(
        [&]
        {
            return batches() == 2;
        },
        2000ms));
    CHECK(router.handler.batches()[1].bytes == data_batch());
}

void test_hub_malformed()
{
    running_hub router(router_options());
    router.start();
    raw_dealer raw(router.hub.bound_port());
    auto ups = [&]
    {
        return router.handler.ups().size();
    };
    auto downs = [&]
    {
        return router.handler.downs().size();
    };
    CHECK(wait_until(
        [&]
        {
            return ups() == 1;
        },
        2000ms));

    // Each of these is logged and dropped, and the peer stays up: 2 and 4 bytes, a 1-byte value that is neither
    // PING nor PONG, a length past the end (the handler's parse throws), a message of two frames.
    //
    // 다음은 모두 로그를 남기고 버려지며 상대는 살아 있다: 2바이트와 4바이트, PING도 PONG도 아닌 1바이트 값,
    // 끝을 넘는 길이(handler의 파싱이 던진다), 프레임이 둘인 메시지.
    raw.send(bytes({0x00, 0x00}));
    raw.send(bytes({0x00, 0x00, 0x00, 0x06}));
    raw.send(bytes({0x02}));
    raw.send(bytes({0x00, 0x00, 0x00, 0x07, 0x03, 0x0B, 0x00, 0x00, 0x00, 0x07}));
    raw.send(data_batch(), ZMQ_SNDMORE);
    raw.send(data_batch());

    // A DEALER whose routing id is not a sid is ignored, notice and data alike.
    // routing id가 sid가 아닌 DEALER는 무시한다. 연결 알림도 데이터도.
    raw_dealer anonymous(router.hub.bound_port(), 1000, false);
    anonymous.send(data_batch());

    // A valid message after them is delivered: they were all handled before it, in order.
    // 그 뒤의 올바른 메시지는 전달된다. 앞의 것은 모두 순서대로 먼저 처리되었다.
    raw.send(data_batch());
    CHECK(wait_until(
        [&]
        {
            return router.handler.batches().size() == 1;
        },
        2000ms));
    std::this_thread::sleep_for(100ms);
    CHECK(router.handler.batches().size() == 1);
    CHECK(router.handler.batches()[0].bytes == data_batch());
    CHECK(ups() == 1 && downs() == 0);
}

void test_hub_overflow()
{
    link_options o = router_options();
    o.sndhwm = 1;
    running_hub router(std::move(o));
    const std::vector<char> filler(64 * 1024, 'x');
    std::vector<char> big;
    slink::append_client(big, slink::control::data, 11, 7, filler);
    std::atomic<bool> refused{false};
    std::atomic<int> sent{0};
    // In one tick, until a send is refused: no PING can be refused first. Bounded at 8192 sends.
    // 한 tick 안에서 송신이 거부될 때까지 보낸다. 그래서 PING이 먼저 거부될 수 없다. 8192번까지다.
    router.handler.tick_hook = [&](link_hub& hub)
    {
        if (refused || sent >= 8192 || !hub.peer_alive(GATEWAY_SID))
        {
            return;
        }
        while (sent < 8192)
        {
            if (!hub.send_now(GATEWAY_SID, big))
            {
                refused = true;
                return;
            }
            ++sent;
        }
    };
    router.start();

    // It connects and never reads.
    // 연결하고 아무것도 읽지 않는다.
    raw_dealer raw(router.hub.bound_port(), 1);
    CHECK(wait_until(
        [&]
        {
            return !router.handler.downs().empty();
        },
        3000ms));
    CHECK(refused);
    CHECK(router.handler.ups().size() == 1 && router.handler.downs().size() == 1);
}

// A ROUTER the test drives by hand, as a backend would. With `probe` it sends a connection notice to each new
// connection, as link_hub's ROUTER does.
//
// 뒷단처럼 테스트가 손으로 다루는 ROUTER. `probe`가 있으면 link_hub의 ROUTER처럼 새 연결마다 연결 알림을
// 보낸다.
struct raw_router
{
    void* context = zmq_ctx_new();
    void* socket = nullptr;
    std::uint16_t port = 0;
    std::vector<char> gateway_id;

    explicit raw_router(bool probe)
    {
        socket = zmq_socket(context, ZMQ_ROUTER);
        CHECK(socket != nullptr);
        const int one = 1;
        CHECK(zmq_setsockopt(socket, ZMQ_ROUTER_HANDOVER, &one, sizeof(one)) == 0);
        if (probe)
        {
            CHECK(zmq_setsockopt(socket, ZMQ_PROBE_ROUTER, &one, sizeof(one)) == 0);
        }
        const int zero = 0;
        CHECK(zmq_setsockopt(socket, ZMQ_LINGER, &zero, sizeof(zero)) == 0);
        const int timeout_ms = 2000;
        CHECK(zmq_setsockopt(socket, ZMQ_RCVTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);
        CHECK(zmq_bind(socket, "tcp://127.0.0.1:0") == 0);
        char endpoint[64] = {};
        std::size_t size = sizeof(endpoint);
        CHECK(zmq_getsockopt(socket, ZMQ_LAST_ENDPOINT, endpoint, &size) == 0);
        const std::string text(endpoint);
        port = static_cast<std::uint16_t>(std::stoi(text.substr(text.rfind(':') + 1)));
    }

    // The next message from the gateway; its routing id goes to gateway_id. Fails the test after 2 seconds.
    // gateway의 다음 메시지. 그 routing id는 gateway_id에 둔다. 2초가 지나면 테스트가 실패한다.
    std::vector<char> next_message()
    {
        char id[16] = {};
        const int id_size = zmq_recv(socket, id, sizeof(id), 0);
        CHECK(id_size == 8);
        std::vector<char> body(1024);
        const int size = zmq_recv(socket, body.data(), body.size(), 0);
        CHECK(size >= 0);
        body.resize(static_cast<std::size_t>(size));
        gateway_id.assign(id, id + id_size);
        return body;
    }

    // Reads until a connection notice, skipping PINGs. Fails the test after `limit`.
    // 연결 알림이 올 때까지 읽고 PING은 건너뛴다. `limit`이 지나면 테스트가 실패한다.
    void next_notice(std::chrono::milliseconds limit = 2000ms)
    {
        const auto deadline = clock_type::now() + limit;
        while (!next_message().empty())
        {
            CHECK(clock_type::now() < deadline);
        }
    }

    void send(const std::vector<char>& message)
    {
        CHECK(zmq_send(socket, gateway_id.data(), gateway_id.size(), ZMQ_SNDMORE) ==
              static_cast<int>(gateway_id.size()));
        CHECK(zmq_send(socket, message.data(), message.size(), 0) == static_cast<int>(message.size()));
    }

    ~raw_router()
    {
        zmq_close(socket);
        zmq_ctx_term(context);
    }
};

void test_hub_dealer_reconnect()
{
    raw_router backend(true);
    running_hub gateway(dealer_options(backend.port));
    gateway.start();
    auto ups = [&]
    {
        return gateway.handler.ups().size();
    };
    auto downs = [&]
    {
        return gateway.handler.downs().size();
    };

    // The gateway's DEALER sends a connection notice under its sid, and comes up from the backend's.
    // gateway의 DEALER는 자기 sid로 연결 알림을 보내고, 뒷단의 연결 알림으로 살아난다.
    CHECK(backend.next_message().empty());
    CHECK(slink::routing_id_sid(backend.gateway_id) == GATEWAY_SID);
    CHECK(wait_until(
        [&]
        {
            return ups() == 1;
        },
        2000ms));
    CHECK(gateway.handler.ups()[0].sid == ROUTER_SID);

    // It answers a PING with a PONG, and PINGs on its own.
    // PING에는 PONG으로 답하고, 스스로도 PING을 한다.
    backend.send(PING);
    bool ping_seen = false;
    bool pong_seen = false;
    const auto until = clock_type::now() + 2000ms;
    while (!(ping_seen && pong_seen) && clock_type::now() < until)
    {
        const auto m = backend.next_message();
        ping_seen = ping_seen || m == PING;
        pong_seen = pong_seen || m == PONG;
    }
    CHECK(ping_seen && pong_seen);

    // A connection notice while up (ZeroMQ reconnected the same DEALER): down, then up.
    // 살아 있는 동안의 연결 알림(ZeroMQ가 같은 DEALER를 다시 연결했다): down 다음 up.
    backend.send({});
    CHECK(wait_until(
        [&]
        {
            return ups() == 2;
        },
        2000ms));
    CHECK(downs() == 1);

    // The backend falls silent: the gateway takes it down and opens a new DEALER, a new connection that both
    // sides see as a new peer.
    //
    // 뒷단이 조용해진다. gateway는 그것을 내리고 새 DEALER를 연다. 양쪽이 새 상대로 보는 새 연결이다.
    CHECK(wait_until(
        [&]
        {
            return downs() == 2;
        },
        TEST_DEAD + 300ms));
    backend.next_notice();
    CHECK(slink::routing_id_sid(backend.gateway_id) == GATEWAY_SID);
    CHECK(wait_until(
        [&]
        {
            return ups() == 3;
        },
        2000ms));
}

// A batch stamped with an older connection's generation is dropped on the link thread; one with the current
// generation is sent. On both roles.
//
// 앞선 연결의 generation이 찍힌 묶음은 link 스레드에서 버려지고, 지금의 generation이 찍힌 묶음은 나간다. 두 역할
// 모두에서.
void test_hub_generation()
{
    // Router: a gateway's first connection is generation 1; 0 names none.
    // router: gateway의 첫 연결은 generation 1이다. 0은 어느 연결도 아니다.
    {
        running_hub router(router_options());
        router.hub.init_instance();
        link_sender sender = router.hub.make_sender();
        router.hub.start();
        running_hub dealer(dealer_options(router.hub.bound_port()));
        dealer.start();
        CHECK(both_up(router, dealer));
        CHECK(router.handler.generation() == 1);
        std::vector<char> stale;
        slink::append_client(stale, slink::control::keepalive, 11, 9);
        sender.send(GATEWAY_SID, 0, std::move(stale));
        sender.send(GATEWAY_SID, 1, data_batch());
        CHECK(wait_until(
            [&]
            {
                return !dealer.handler.batches().empty();
            },
            2000ms));
        std::this_thread::sleep_for(100ms);
        const auto at_dealer = dealer.handler.batches();
        CHECK(at_dealer.size() == 1 && at_dealer[0].bytes == data_batch());
    }

    // Dealer: a connection notice while up is a new connection, generation 2. A batch made for generation 1 after
    // that does not reach the backend; the one behind it does.
    //
    // dealer: 살아 있는 동안의 연결 알림은 새 연결, generation 2다. 그 뒤 generation 1용으로 만든 묶음은 뒷단에
    // 닿지 않고, 그 뒤의 묶음은 닿는다.
    raw_router backend(true);
    running_hub gateway(dealer_options(backend.port));
    gateway.hub.init_instance();
    link_sender sender = gateway.hub.make_sender();
    gateway.hub.start();
    CHECK(backend.next_message().empty());
    CHECK(wait_until(
        [&]
        {
            return gateway.handler.ups().size() == 1;
        },
        2000ms));
    CHECK(gateway.handler.generation() == 1);
    // The next batch from the gateway, skipping PINGs.
    // gateway의 다음 묶음. PING은 건너뛴다.
    auto next_batch = [&]
    {
        std::vector<char> m;
        do
        {
            m = backend.next_message();
        }
        while (m.size() < slink::MIN_BATCH_MESSAGE_SIZE);
        return m;
    };
    sender.send(ROUTER_SID, 1, data_batch());
    CHECK(next_batch() == data_batch());

    backend.send({});
    CHECK(wait_until(
        [&]
        {
            return gateway.handler.ups().size() == 2;
        },
        2000ms));
    CHECK(gateway.handler.generation() == 2);
    std::vector<char> current;
    slink::append_client(current, slink::control::keepalive, 11, 9);
    sender.send(ROUTER_SID, 1, data_batch());
    sender.send(ROUTER_SID, 2, std::vector<char>(current));
    CHECK(next_batch() == current);
}

// The counters of both ends agree on what crossed the link. A batch stamped with a generation that is not current is
// read from inproc and dropped, so it is counted as dropped and never as sent.
//
// 양 끝의 카운터는 link를 건넌 것에 대해 일치한다. 지금 것이 아닌 generation이 찍힌 묶음은 inproc에서 읽고 버린다.
// 그래서 버린 것으로 세고 보낸 것으로는 세지 않는다.
void test_link_stats_counts()
{
    constexpr std::size_t BATCHES = 50;

    running_hub router(router_options());
    router.start();
    running_hub dealer(dealer_options(router.hub.bound_port()));
    dealer.hub.init_instance();
    link_sender sender = dealer.hub.make_sender();
    dealer.hub.start();
    CHECK(both_up(router, dealer));
    const std::uint32_t generation = dealer.handler.generation();

    // Each batch has its own size.
    // 묶음마다 크기가 다르다.
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < BATCHES; ++i)
    {
        std::vector<char> batch;
        const std::vector<char> payload(i + 1, 'x');
        slink::append_client(batch, slink::control::data, 11, 7, payload);
        total += batch.size();
        sender.send(ROUTER_SID, generation, std::move(batch));
    }
    CHECK(wait_until(
        [&]
        {
            std::uint64_t seen = 0;
            for (const received_batch& b : router.handler.batches())
            {
                seen += b.bytes.size();
            }
            return seen == total;
        },
        2000ms));
    sender.send(ROUTER_SID, generation + 1, data_batch());

    // stop() drains what was handed over, the stale batch included, and joins the link thread.
    // stop()은 넘겨받은 것을 낡은 묶음까지 비우고 link 스레드를 join한다.
    dealer.hub.stop();
    router.hub.stop();

    const link_stats sent = dealer.hub.stats();
    const link_stats got = router.hub.stats();
    CHECK(sent.inproc_batches == BATCHES + 1);
    CHECK(sent.dropped_batches == 1);
    CHECK(sent.sent_messages >= 1 && sent.sent_messages <= BATCHES);
    CHECK(sent.sent_messages == got.received_messages);
    CHECK(got.received_messages == router.handler.batches().size());
    CHECK(sent.sent_bytes == total);
    CHECK(got.received_bytes == total);
    // PING and PONG are not batch messages.
    // PING과 PONG은 묶음 메시지가 아니다.
    CHECK(sent.received_messages == 0 && got.sent_messages == 0);
    CHECK(sent.wakes > 0 && got.wakes > 0);
}

// The link thread joins the batches of one drain per peer, and the records still arrive in the order they were
// handed over. The dealer's link thread is held in on_tick while the batches are queued, so one drain finds many.
//
// link 스레드는 한 번 비울 때의 묶음을 상대마다 합친다. 그래도 레코드는 넘긴 순서대로 도착한다. 묶음을 넣는 동안
// dealer의 link 스레드를 on_tick에 잡아 둔다. 그래서 한 번 비울 때 많은 묶음을 만난다.
void test_link_coalesced_order()
{
    constexpr std::uint32_t BATCHES = 2000;

    running_hub router(router_options());
    std::atomic<std::uint32_t> next{0};
    std::atomic<bool> in_order{true};
    router.handler.batch_hook = [&](link_hub&, std::uint64_t, std::span<const char> batch)
    {
        slink::for_each_record(batch,
                               [&](const slink::record& r)
                               {
                                   const bool ok = r.c == slink::control::data && r.payload.size() == 4 &&
                                                   lpn::get_u32(r.payload.data()) == next;
                                   in_order = in_order && ok;
                                   ++next;
                               });
    };
    router.start();
    running_hub dealer(dealer_options(router.hub.bound_port()));
    std::atomic<bool> hold{false};
    std::atomic<bool> held{false};
    dealer.handler.tick_hook = [&](link_hub&)
    {
        while (hold)
        {
            held = true;
            std::this_thread::sleep_for(1ms);
        }
    };
    dealer.hub.init_instance();
    link_sender sender = dealer.hub.make_sender();
    dealer.hub.start();
    CHECK(both_up(router, dealer));
    const std::uint32_t generation = dealer.handler.generation();

    auto send = [&](std::uint32_t seq)
    {
        std::vector<char> payload(4);
        lpn::put_u32(payload.data(), seq);
        std::vector<char> batch;
        slink::append_client(batch, slink::control::data, 11, 7, payload);
        sender.send(ROUTER_SID, generation, std::move(batch));
    };
    hold = true;
    send(0); // wakes the link thread / link 스레드를 깨운다
    CHECK(wait_until(
        [&]
        {
            return held.load();
        },
        2000ms));
    for (std::uint32_t seq = 1; seq < BATCHES; ++seq)
    {
        send(seq);
    }
    hold = false;
    CHECK(wait_until(
        [&]
        {
            return next == BATCHES;
        },
        2000ms));
    dealer.hub.stop();
    router.hub.stop();

    CHECK(in_order && next == BATCHES);
    const link_stats sent = dealer.hub.stats();
    CHECK(sent.inproc_batches == BATCHES && sent.dropped_batches == 0);
    CHECK(sent.sent_messages <= BATCHES);
    // 1999 batches waited in the queue: each drain of up to 256 sends them as one message.
    // 묶음 1999개가 큐에서 기다렸다. 많아야 256개를 읽는 비우기마다 그것을 메시지 하나로 보낸다.
    CHECK(sent.sent_messages < BATCHES / 10);
    CHECK(sent.sent_messages == router.hub.stats().received_messages);
}

void test_hub_handshake_timeout()
{
    // A backend that sends no connection notice and never answers.
    // 연결 알림을 보내지 않고 답하지도 않는 뒷단.
    raw_router backend(false);
    running_hub gateway(dealer_options(backend.port));
    gateway.start();
    CHECK(backend.next_message().empty());
    const auto seen = clock_type::now();
    const std::vector<char> id = backend.gateway_id;

    // Within dead_after the gateway opens a new DEALER: a second connection with the same routing id. A DEALER
    // that is not up sends no PING, so the next message is that connection's notice.
    //
    // gateway는 dead_after 안에 새 DEALER를 연다. 같은 routing id의 두 번째 연결이다. 살아 있지 않은 DEALER는
    // PING을 하지 않으므로 다음 메시지는 그 연결의 연결 알림이다.
    CHECK(backend.next_message().empty());
    CHECK(clock_type::now() - seen < TEST_DEAD + 500ms);
    CHECK(backend.gateway_id == id);
    CHECK(gateway.handler.events().empty());
}

void test_hub_lifecycle()
{
    // stop() and exit_instance() are safe before start() and twice.
    // stop()과 exit_instance()는 start() 전에도, 두 번 불러도 안전하다.
    recording_handler handler;
    {
        link_hub hub(router_options(), handler);
        hub.stop();
        hub.exit_instance();
    }
    {
        link_hub hub(router_options(), handler);
        hub.init_instance();
        hub.stop();
        hub.exit_instance();
        hub.exit_instance();
    }
    {
        link_hub hub(router_options(), handler);
        hub.init_instance();
        hub.start();
        hub.stop();
        hub.stop();
        hub.exit_instance();
    }
    CHECK(handler.events().empty());

    // start() after stop() works in full: a peer comes up and its death is reported.
    // stop() 뒤의 start()도 온전히 동작한다. 상대가 살아나고 그 죽음이 알려진다.
    {
        running_hub router(router_options());
        router.start();
        router.hub.stop();
        router.hub.start();
        raw_dealer raw(router.hub.bound_port());
        CHECK(wait_until(
            [&]
            {
                return router.handler.downs().size() == 1;
            },
            2000ms + TEST_DEAD));
        CHECK(router.handler.ups().size() == 1);
    }

    // Bad options fail init_instance.
    // 잘못된 옵션은 init_instance를 실패시킨다.
    auto fails = [&](link_options o)
    {
        link_hub hub(std::move(o), handler);
        try
        {
            hub.init_instance();
        }
        catch (const std::runtime_error&)
        {
            hub.exit_instance();
            return true;
        }
        hub.exit_instance();
        return false;
    };
    link_options no_bind = router_options();
    no_bind.bind_endpoint = "tcp://not-an-address:0";
    CHECK(fails(no_bind));
    // Connecting does not wait for the other side.
    // 연결은 상대를 기다리지 않는다.
    CHECK(!fails(dealer_options(1)));
    link_options no_peers = dealer_options(1);
    no_peers.peers.clear();
    CHECK(fails(no_peers));
    link_options same_peer_twice = dealer_options(1);
    same_peer_twice.peers.push_back(same_peer_twice.peers[0]);
    CHECK(fails(same_peer_twice));
    link_options dead_too_soon = router_options();
    dead_too_soon.dead_after = dead_too_soon.ping_interval;
    CHECK(fails(dead_too_soon));
    // 0 would be ZeroMQ's "no limit".
    // 0은 ZeroMQ에서 "한도 없음"이 된다.
    link_options no_hwm = router_options();
    no_hwm.sndhwm = 0;
    CHECK(fails(no_hwm));
    CHECK(handler.events().empty());
}

// A TCP listener in a backend's place: it only sees whether anything connects, and when that connection ends.
// 뒷단 자리의 TCP listener. 무언가 연결하는지, 그 연결이 언제 끝나는지만 본다.
struct watched_endpoint
{
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor{io, {asio::ip::make_address("127.0.0.1"), 0}};
    asio::ip::tcp::socket socket{io};
    char buffer[256];
    bool connected = false;
    bool closed = false;

    watched_endpoint()
    {
        acceptor.async_accept(socket,
                              [this](const std::error_code& ec)
                              {
                                  if (!ec)
                                  {
                                      connected = true;
                                      read();
                                  }
                              });
    }

    void read()
    {
        socket.async_read_some(asio::buffer(buffer),
                               [this](const std::error_code& ec, std::size_t)
                               {
                                   if (ec)
                                   {
                                       closed = true;
                                       return;
                                   }
                                   read();
                               });
    }

    std::uint16_t port() const
    {
        return acceptor.local_endpoint().port();
    }
};

void test_hub_connects_at_start()
{
    watched_endpoint backend;
    recording_handler handler;
    link_hub hub(dealer_options(backend.port()), handler);
    hub.init_instance();
    backend.io.run_for(2 * TEST_PING);
    CHECK(!backend.connected);
    hub.start();
    backend.io.run_for(2 * TEST_PING);
    CHECK(backend.connected);
    hub.exit_instance();
}

// A start() that fails on the second backend leaves no connection to the first.
// 두 번째 뒷단에서 실패한 start()는 첫 번째 뒷단으로의 연결을 남기지 않는다.
void test_hub_failed_start_leaves_no_connection()
{
    watched_endpoint backend;
    recording_handler handler;
    link_options o = dealer_options(backend.port());
    o.peers.push_back({lpn::sid::from_value(ROUTER_SID + 1), "tcp://not-an-endpoint"});
    link_hub hub(std::move(o), handler);
    hub.init_instance();
    bool failed = false;
    try
    {
        hub.start();
    }
    catch (const std::runtime_error&)
    {
        failed = true;
    }
    CHECK(failed);
    // The hub is still alive here: what is closed was closed by the failed start().
    // 여기서 hub는 아직 살아 있다. 닫힌 것은 실패한 start()가 닫은 것이다.
    backend.io.run_for(2 * TEST_PING);
    CHECK(!backend.connected || backend.closed);
    hub.exit_instance();
}

// stop() ends what start() began: the DEALER's connection closes, and the next start() connects again. The handler
// hears that the old peer went down before the new one comes up.
//
// stop()은 start()가 시작한 것을 끝낸다. DEALER의 연결이 닫히고 다음 start()가 다시 연결한다. handler는 새 상대가
// 살아나기 전에 옛 상대가 내려갔다는 것을 듣는다.
void test_hub_stop_closes_dealers()
{
    watched_endpoint backend;
    recording_handler handler;
    link_hub hub(dealer_options(backend.port()), handler);
    hub.init_instance();
    hub.start();
    backend.io.run_for(2 * TEST_PING);
    CHECK(backend.connected && !backend.closed);
    hub.stop();
    backend.io.restart();
    backend.io.run_for(2 * TEST_PING);
    CHECK(backend.closed);
    hub.exit_instance();

    running_hub router(router_options());
    router.start();
    running_hub dealer(dealer_options(router.hub.bound_port()));
    dealer.start();
    CHECK(both_up(router, dealer));
    dealer.hub.stop();
    dealer.hub.start();
    CHECK(wait_until(
        [&]
        {
            return dealer.handler.ups().size() == 2;
        },
        2000ms));
    const auto events = dealer.handler.events();
    CHECK(events.size() == 3);
    CHECK(events[0].k == hub_event::kind::up && events[1].k == hub_event::kind::down &&
          events[2].k == hub_event::kind::up);
    CHECK(events[2].generation == events[0].generation + 1);
}

// A send refused while stop() drains marks the peer down without a handler call. The next start() reports that
// down before anything else, so every up after the first follows a down. The link thread is held in on_tick while
// stop() queues its message, so the batches behind it go past what one wake reads and reach the final drain.
//
// stop()이 비우는 동안 거부된 송신은 handler 호출 없이 상대를 내린다. 다음 start()가 그 down을 무엇보다 먼저
// 알린다. 그래서 첫 up 뒤의 모든 up은 down 뒤에 온다. stop()이 메시지를 넣는 동안 link 스레드를 on_tick에 잡아 둔다.
// 그래서 그 뒤의 묶음은 한 번 깰 때 읽는 양을 넘어 마지막 비우기에 닿는다.
void test_hub_refused_during_drain()
{
    const std::uint64_t other_sid = ROUTER_SID + 1;
    running_hub a(router_options());
    a.start();
    running_hub b(router_options());
    b.start();
    // No PING and no silence within the test: only its own sends find B gone.
    // 테스트 동안 PING도 조용함도 없다. B가 사라진 것은 테스트 자신의 송신만이 알아챈다.
    link_options o = dealer_options(a.hub.bound_port());
    o.peers.push_back({lpn::sid::from_value(other_sid), local_endpoint(b.hub.bound_port())});
    o.ping_interval = 3000ms;
    o.dead_after = 10000ms;
    running_hub d(std::move(o));
    std::atomic<bool> hold{false};
    std::atomic<bool> held{false};
    d.handler.tick_hook = [&](link_hub&)
    {
        while (hold)
        {
            held = true;
            std::this_thread::sleep_for(1ms);
        }
    };
    d.hub.init_instance();
    link_sender sender = d.hub.make_sender();
    d.hub.start();
    CHECK(wait_until(
        [&]
        {
            return d.handler.ups().size() == 2;
        },
        2000ms));
    std::uint32_t generation_a = 0;
    std::uint32_t generation_b = 0;
    for (const hub_event& e : d.handler.ups())
    {
        (e.sid == ROUTER_SID ? generation_a : generation_b) = e.generation;
    }
    CHECK(generation_a == 1 && generation_b == 1);

    // B goes away. With ZMQ_IMMEDIATE a send to it fails once its connection is gone.
    // B가 사라진다. ZMQ_IMMEDIATE가 있으므로 연결이 사라지면 그쪽 송신은 실패한다.
    b.hub.exit_instance();
    std::this_thread::sleep_for(300ms);

    // Hold the link thread, let stop() queue its message, then queue more than one wake reads (READS_PER_WAKE, 256,
    // wirecore/link/link_hub.cpp), B's last.
    //
    // link 스레드를 잡고, stop()이 메시지를 넣게 한 뒤, 한 번 깰 때 읽는 것(READS_PER_WAKE, 256,
    // wirecore/link/link_hub.cpp)보다 많이 넣는다. B의 것이 마지막이다.
    hold = true;
    sender.send(ROUTER_SID, generation_a, data_batch()); // wakes the link thread / link 스레드를 깨운다
    CHECK(wait_until(
        [&]
        {
            return held.load();
        },
        2000ms));
    std::thread stopper(
        [&]
        {
            d.hub.stop();
        });
    std::this_thread::sleep_for(500ms);
    for (int i = 0; i < 300; ++i)
    {
        sender.send(ROUTER_SID, generation_a, data_batch());
    }
    sender.send(other_sid, generation_b, data_batch());
    hold = false;
    stopper.join();
    CHECK(d.handler.downs().empty());

    // At the next start both downs come first: B's from the drain, A's since stop() closed its connection.
    // 다음 start에서 down 둘이 먼저 온다. B의 것은 비우기에서, A의 것은 stop()이 그 연결을 닫았기 때문이다.
    d.hub.start();
    CHECK(wait_until(
        [&]
        {
            return d.handler.ups().size() == 3;
        },
        2000ms));
    const auto events = d.handler.events();
    CHECK(events.size() == 5);
    CHECK(events[2].k == hub_event::kind::down && events[3].k == hub_event::kind::down);
    CHECK(events[2].sid != events[3].sid);
    CHECK(events[4].k == hub_event::kind::up && events[4].sid == ROUTER_SID && events[4].generation == 2);
}

// The ROUTER is made by init_instance(), so stop() leaves it and exit_instance() closes it.
// ROUTER는 init_instance()가 만든다. 그래서 stop()은 그것을 두고 exit_instance()가 닫는다.
void test_hub_router_listens_until_exit()
{
    recording_handler handler;
    link_hub hub(router_options(), handler);
    hub.init_instance();
    hub.start();
    hub.stop();
    auto connects = [&]
    {
        asio::io_context io;
        asio::ip::tcp::socket socket(io);
        std::error_code ec;
        socket.connect({asio::ip::make_address("127.0.0.1"), hub.bound_port()}, ec);
        return !ec;
    };
    CHECK(connects());
    hub.exit_instance();
    CHECK(!connects());
}

} // namespace

int main(int argc, char** argv)
{
    test_support::init();
    const bool verbose = argc > 1 && std::string(argv[1]) == "--verbose";
    if (verbose)
    {
        nslog::configuration conf;
        conf.log_level = nslog::level::debug;
        conf.module_name = "link_test";
        server_log.start(conf);
    }

    test_zmq_version();
    test_inproc_roundtrip();
    test_record_bytes();
    test_record_roundtrip();
    test_record_errors();
    test_routing_id();
    test_classify_message();

    test_coalescer_joins_in_order();
    test_coalescer_splits_at_limit();
    test_coalescer_large_batch_alone();
    test_coalescer_two_peers();
    test_coalescer_drop_peer();

    test_hub_connect();
    test_hub_batch();
    test_hub_restart();
    test_hub_silence();
    test_hub_dead_gateway();
    test_hub_malformed();
    test_hub_overflow();
    test_hub_dealer_reconnect();
    test_hub_generation();
    test_link_stats_counts();
    test_link_coalesced_order();
    test_hub_handshake_timeout();
    test_hub_lifecycle();
    test_hub_connects_at_start();
    test_hub_failed_start_leaves_no_connection();
    test_hub_stop_closes_dealers();
    test_hub_refused_during_drain();
    test_hub_router_listens_until_exit();

    if (verbose)
    {
        server_log.stop();
    }
    std::cout << "link_test OK\n";
    return 0;
}
