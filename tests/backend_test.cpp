// Tests of the backend side: the session table, the shards (backend_server) and the echo service over a real link
// between a ROUTER hub and a DEALER hub on 127.0.0.1, and the configuration checks of backend_app.
// `backend_test --verbose` prints the server log at debug level; without it the log is dropped.
//
// 뒷단 쪽 테스트: 세션 표, 127.0.0.1 위의 ROUTER hub와 DEALER hub 사이의 실제 link를 거치는 샤드(backend_server)와
// echo 서비스, 그리고 backend_app의 설정 검사.
// `backend_test --verbose`는 서버 로그를 debug 수준으로 찍는다. 없으면 로그는 버려진다.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <asio.hpp>
#include <zmq.h>

#include "wirecore/backend/backend_app.h"
#include "wirecore/backend/backend_server.h"
#include "wirecore/backend/backend_sessions.h"
#include "wirecore/backend/backend_shard.h"
#include "wirecore/backend/shard_service.h"
#include "wirecore/echo/echo_service.h"
#include "wirecore/link/link_hub.h"
#include "wirecore/link/link_sender.h"
#include "wirecore/link/record.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/lpn/sid.h"
#include "wirecore/testing/test_support.h"
#include "echo_config.pb.h"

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

using namespace wirecore;

namespace
{

using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

// ---- backend_sessions ----

int session_serial = 0;

struct counted_session
{
    int serial = ++session_serial; // tells one object from the next / 객체를 구별한다
};

const session_key KEY_A{1, 11, 7};
const session_key KEY_B{1, 11, 8};
const session_key KEY_C{2, 11, 7};

void test_sessions_basic()
{
    backend_sessions<counted_session> sessions(100ms);
    CHECK(sessions.size() == 0);
    CHECK(sessions.find(KEY_A) == nullptr);
    CHECK(!sessions.close(KEY_A));

    counted_session* first = sessions.open(KEY_A);
    CHECK(first != nullptr);
    CHECK(sessions.find(KEY_A) == first);
    CHECK(sessions.size() == 1);
    const int serial = first->serial;

    // The same key again is a new session.
    // 같은 키를 다시 열면 새 세션이다.
    counted_session* second = sessions.open(KEY_A);
    CHECK(sessions.size() == 1);
    CHECK(second->serial != serial);

    // Every part of the key counts.
    // 키의 모든 부분이 구별한다.
    CHECK(sessions.find(KEY_B) == nullptr);
    CHECK(sessions.find(KEY_C) == nullptr);
    CHECK(sessions.find(session_key{1, 10, 7}) == nullptr);

    CHECK(sessions.close(KEY_A));
    CHECK(!sessions.close(KEY_A));
    CHECK(sessions.size() == 0);
}

void test_sessions_expire()
{
    backend_sessions<counted_session> sessions(100ms);
    sessions.open(KEY_A);
    sessions.open(KEY_B);
    sessions.open(KEY_C);
    const auto opened = clock_type::now();
    std::this_thread::sleep_for(50ms);
    CHECK(sessions.find(KEY_B) != nullptr);

    const std::vector<session_key> expired = sessions.expire(opened + 120ms);
    CHECK(expired.size() == 2);
    CHECK((expired[0] == KEY_A && expired[1] == KEY_C) || (expired[0] == KEY_C && expired[1] == KEY_A));
    CHECK(sessions.size() == 1);
    CHECK(sessions.find(KEY_B) != nullptr);
}

void test_sessions_drop_gateway()
{
    backend_sessions<counted_session> sessions(100ms);
    sessions.open(KEY_A);
    sessions.open(KEY_B);
    sessions.open(KEY_C);

    CHECK(sessions.drop_gateway(1) == 2);
    CHECK(sessions.size() == 1);
    CHECK(sessions.find(KEY_A) == nullptr);
    CHECK(sessions.find(KEY_C) != nullptr);
    CHECK(sessions.drop_gateway(1) == 0);
}

// ---- echo_service ----

const std::uint64_t BACKEND_SID = lpn::sid::parse("0.0.11.1").value().value();
const std::uint64_t GATEWAY_SID = lpn::sid::parse("0.0.2.1").value().value();

constexpr auto TEST_PING = 100ms;
constexpr auto TEST_DEAD = 500ms;
constexpr auto TEST_SESSION = 600ms;

// Every wait is bounded.
// 모든 대기에는 한도가 있다.
bool wait_until(const std::function<bool()>& done, std::chrono::milliseconds limit)
{
    const auto end = clock_type::now() + limit;
    while (!done())
    {
        if (clock_type::now() >= end)
        {
            return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

struct reply
{
    link::control c;
    std::uint8_t tunnel;
    std::uint32_t ctx;
    std::vector<char> payload;
    int batch;                       // which message it came in / 몇 번째 메시지에 왔는지
    std::vector<std::uint32_t> ctxs; // MULTICAST: its recipients / MULTICAST: 그 수신자
};

reply make_reply(const link::record& r, int batch)
{
    reply out{r.c, r.tunnel, r.ctx, {r.payload.begin(), r.payload.end()}, batch, {}};
    for (std::size_t i = 0; i < r.count; ++i)
    {
        out.ctxs.push_back(r.multicast_ctx(i));
    }
    return out;
}

// The gateway end of the test: keeps every record it receives.
// 테스트의 gateway 쪽. 받은 레코드를 모두 보관한다.
class recording_gateway : public link_handler
{
public:
    void on_peer_up(std::uint64_t, std::uint32_t generation) override
    {
        const std::scoped_lock lock(mutex_);
        up_ = true;
        generation_ = generation;
    }

    void on_peer_down(std::uint64_t) override
    {
        const std::scoped_lock lock(mutex_);
        up_ = false;
    }

    void on_batch(std::uint64_t, std::span<const char> batch) override
    {
        const std::scoped_lock lock(mutex_);
        const int n = batches_++;
        link::for_each_record(batch,
                              [&](const link::record& r)
                              {
                                  replies_.push_back(make_reply(r, n));
                              });
    }

    bool up()
    {
        const std::scoped_lock lock(mutex_);
        return up_;
    }

    // The generation of the backend's connection, for link_sender::send.
    // link_sender::send에 쓸 뒷단 연결의 generation.
    std::uint32_t generation()
    {
        const std::scoped_lock lock(mutex_);
        return generation_;
    }

    std::size_t count()
    {
        const std::scoped_lock lock(mutex_);
        return replies_.size();
    }

    std::vector<reply> replies()
    {
        const std::scoped_lock lock(mutex_);
        return replies_;
    }

private:
    std::mutex mutex_;
    std::vector<reply> replies_;
    int batches_ = 0;
    bool up_ = false;
    std::uint32_t generation_ = 0;
};

// A backend on an ephemeral port: backend_server with the given services, and a hub (role router) with the server as
// its handler. It starts and stops in backend_app's order.
//
// 임시 포트의 뒷단: 주어진 서비스를 쓰는 backend_server와, 그 server를 handler로 하는 hub(role router). backend_app의
// 순서로 시작하고 멈춘다.
struct running_backend
{
    running_backend(backend_server_options o, backend_server::service_factory make_service)
        : server(o, std::move(make_service)),
          hub(options(), server.handler())
    {
        hub.init_instance();
        server.init_instance(hub);
        server.start();
        hub.start();
    }

    ~running_backend()
    {
        stop();
        hub.exit_instance();
    }

    // The shards, then the link.
    // 샤드, 그다음 link.
    void stop()
    {
        server.stop();
        hub.stop();
    }

    static link_options options()
    {
        link_options o;
        o.self = lpn::sid::from_value(BACKEND_SID);
        o.role = link_role::router;
        o.bind_endpoint = "tcp://127.0.0.1:0";
        o.ping_interval = TEST_PING;
        o.dead_after = TEST_DEAD;
        return o;
    }

    backend_server server;
    link_hub hub;
};

// EchoServer's services, as EchoServer makes them.
// EchoServer가 만드는 그대로의 EchoServer 서비스.
struct echo_backend : running_backend
{
    echo_backend(echo_mode mode, std::size_t threads, std::size_t group_size = 100)
        : running_backend({threads, TEST_SESSION},
                          [mode, group_size](std::size_t shard_index)
                          {
                              return std::make_unique<echo_service>(mode, group_size, shard_index);
                          })
    {}

    // DATA records of all the shards' services. After stop().
    // 모든 샤드 서비스의 DATA 레코드 수. stop() 뒤에 부른다.
    std::uint64_t data_records()
    {
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < server.shard_count(); ++i)
        {
            total += dynamic_cast<echo_service&>(server.shard(i).service()).data_records();
        }
        return total;
    }
};

struct gateway_end
{
    explicit gateway_end(std::uint16_t port, std::uint64_t sid = GATEWAY_SID)
        : hub(options(port, sid), handler)
    {
        hub.init_instance();
        sender = hub.make_sender();
        hub.start();
        CHECK(wait_until(
            [&]
            {
                return handler.up();
            },
            2000ms));
    }

    ~gateway_end()
    {
        hub.exit_instance();
    }

    static link_options options(std::uint16_t port, std::uint64_t sid)
    {
        link_options o;
        o.self = lpn::sid::from_value(sid);
        o.peers = {{lpn::sid::from_value(BACKEND_SID), "tcp://127.0.0.1:" + std::to_string(port)}};
        o.ping_interval = TEST_PING;
        o.dead_after = TEST_DEAD;
        return o;
    }

    void send(link::control c, std::uint32_t ctx, std::span<const char> payload = {}, std::uint8_t tunnel = 11)
    {
        std::vector<char> batch;
        link::append_client(batch, c, tunnel, ctx, payload);
        send_batch(std::move(batch));
    }

    void send_batch(std::vector<char>&& batch)
    {
        sender.send(BACKEND_SID, handler.generation(), std::move(batch));
    }

    // Waits for `n` replies in all and returns the last one.
    // 모두 `n`개의 답을 기다리고 마지막 것을 반환한다.
    reply wait_reply(std::size_t n)
    {
        CHECK(wait_until(
            [&]
            {
                return handler.count() >= n;
            },
            2000ms));
        CHECK(handler.count() == n);
        return handler.replies().back();
    }

    recording_gateway handler;
    link_hub hub;
    link_sender sender;
};

bool is(const reply& r, link::control c, std::uint32_t ctx, std::uint8_t tunnel = 11)
{
    return r.c == c && r.ctx == ctx && r.tunnel == tunnel;
}

const std::vector<char> PAYLOAD = {'\x87', '\x29', '\x27', '\xDF', '\x0A', '\x00'};

// A DEALER the test drives by hand, as a gateway would. With ZMQ_PROBE_ROUTER it sends its connection notice on
// connecting, before anything the test sends.
//
// gateway처럼 테스트가 손으로 다루는 DEALER. ZMQ_PROBE_ROUTER가 있으면 연결할 때 연결 알림을 보낸다. 테스트가
// 보내는 어떤 것보다 먼저다.
struct raw_dealer
{
    void* context = zmq_ctx_new();
    void* socket = nullptr;

    explicit raw_dealer(std::uint16_t port)
    {
        socket = zmq_socket(context, ZMQ_DEALER);
        CHECK(socket != nullptr);
        const auto id = link::routing_id(GATEWAY_SID);
        CHECK(zmq_setsockopt(socket, ZMQ_ROUTING_ID, id.data(), id.size()) == 0);
        const int one = 1;
        CHECK(zmq_setsockopt(socket, ZMQ_PROBE_ROUTER, &one, sizeof(one)) == 0);
        const int zero = 0;
        CHECK(zmq_setsockopt(socket, ZMQ_LINGER, &zero, sizeof(zero)) == 0);
        const int timeout_ms = 2000;
        CHECK(zmq_setsockopt(socket, ZMQ_SNDTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);
        CHECK(zmq_setsockopt(socket, ZMQ_RCVTIMEO, &timeout_ms, sizeof(timeout_ms)) == 0);
        const std::string endpoint = "tcp://127.0.0.1:" + std::to_string(port);
        CHECK(zmq_connect(socket, endpoint.c_str()) == 0);
    }

    ~raw_dealer()
    {
        zmq_close(socket);
        zmq_ctx_term(context);
    }

    void send(const std::vector<char>& message)
    {
        CHECK(zmq_send(socket, message.data(), message.size(), 0) == static_cast<int>(message.size()));
    }

    // The records of the next `n` replies; PINGs are skipped. Each receive waits up to 2 seconds.
    // 다음 답 `n`개의 레코드. PING은 건너뛴다. 받기마다 2초까지 기다린다.
    std::vector<reply> receive(std::size_t n)
    {
        std::vector<reply> out;
        int batch = 0;
        while (out.size() < n)
        {
            std::vector<char> body(64 * 1024);
            const int size = zmq_recv(socket, body.data(), body.size(), 0);
            CHECK(size >= 0);
            body.resize(static_cast<std::size_t>(size));
            if (link::classify_message(body) != link::message_kind::batch)
            {
                continue;
            }
            link::for_each_record(body,
                                  [&](const link::record& r)
                                  {
                                      out.push_back(make_reply(r, batch));
                                  });
            ++batch;
        }
        return out;
    }
};

// ---- backend_server ----

// What the test services saw, on every shard. Each count is per close_reason or per call.
// 테스트 서비스가 모든 샤드에서 본 것. 수는 close_reason마다, 또는 호출마다다.
struct service_log
{
    std::mutex mutex;
    int opens = 0;
    int datas = 0;
    std::array<int, 6> closes{};
    // (shard index, key) of every on_open, in call order per shard
    // 모든 on_open의 (샤드 번호, 키). 샤드마다 호출 순서다
    std::vector<std::pair<std::size_t, session_key>> keys;
    // a call made on another thread than the shard's, or with another shard than the service's
    // 샤드의 스레드가 아닌 스레드에서, 또는 서비스의 샤드가 아닌 샤드로 온 호출
    bool misplaced = false;

    int closed(close_reason why)
    {
        const std::scoped_lock lock(mutex);
        return closes[static_cast<std::size_t>(why)];
    }

    int closed_total()
    {
        const std::scoped_lock lock(mutex);
        int total = 0;
        for (const int n : closes)
        {
            total += n;
        }
        return total;
    }

    int opened()
    {
        const std::scoped_lock lock(mutex);
        return opens;
    }

    int data_calls()
    {
        const std::scoped_lock lock(mutex);
        return datas;
    }

    bool any_misplaced()
    {
        const std::scoped_lock lock(mutex);
        return misplaced;
    }

    std::vector<std::pair<std::size_t, session_key>> opened_keys()
    {
        const std::scoped_lock lock(mutex);
        return keys;
    }
};

// Live test_session objects: each opened session has one until its on_close has returned.
// 살아 있는 test_session 객체 수. 열린 세션마다 on_close가 돌아올 때까지 하나 있다.
std::atomic<int> live_sessions{0};

struct test_session : service_session
{
    test_session()
    {
        ++live_sessions;
    }
    ~test_session() override
    {
        --live_sessions;
    }
};

// Echoes DATA like EchoServer and writes down every call in `log`.
// EchoServer처럼 DATA를 되돌리고 모든 호출을 `log`에 적는다.
class test_service : public shard_service
{
public:
    test_service(service_log& log, std::size_t index)
        : log_(log),
          index_(index)
    {}

    std::unique_ptr<service_session> on_open(backend_shard& shard, const session_key& k) override
    {
        const std::scoped_lock lock(log_.mutex);
        check_place(shard);
        ++log_.opens;
        log_.keys.emplace_back(index_, k);
        return std::make_unique<test_session>();
    }

    void on_data(backend_shard& shard, const session_key& k, service_session* s, std::span<const char> payload) override
    {
        {
            const std::scoped_lock lock(log_.mutex);
            check_place(shard);
            log_.misplaced = log_.misplaced || dynamic_cast<test_session*>(s) == nullptr;
            ++log_.datas;
        }
        shard.send_data(k, payload);
    }

    void on_close(backend_shard& shard, const session_key&, service_session* s, close_reason why) override
    {
        const std::scoped_lock lock(log_.mutex);
        check_place(shard);
        log_.misplaced = log_.misplaced || dynamic_cast<test_session*>(s) == nullptr;
        ++log_.closes[static_cast<std::size_t>(why)];
    }

private:
    // Under the log's lock.
    // log의 락 아래에서.
    void check_place(backend_shard& shard)
    {
        // target() points into the any_io_executor, so the object must outlive the pointer.
        // target()은 any_io_executor 안을 가리키므로 객체가 포인터보다 오래 살아야 한다.
        const auto executor = shard.executor();
        const auto* ex = executor.target<asio::io_context::executor_type>();
        if (shard.index() != index_ || ex == nullptr || !ex->running_in_this_thread())
        {
            log_.misplaced = true;
        }
    }

    service_log& log_;
    std::size_t index_;
};

backend_server::service_factory test_services(service_log& log)
{
    return [&log](std::size_t index)
    {
        return std::make_unique<test_service>(log, index);
    };
}

// A CONNECT is answered once and opens one session; its DATA reaches the service, which echoes it; DISCONNECT closes
// it; DATA after that gets DISCONNECT and does not reach the service.
//
// CONNECT에는 한 번 답하고 세션 하나를 연다. 그 DATA는 서비스에 닿고 서비스가 되돌린다. DISCONNECT가 세션을 닫는다.
// 그 뒤의 DATA는 DISCONNECT를 받고 서비스에 닿지 않는다.
void test_shard_connect_data_disconnect()
{
    service_log log;
    running_backend backend({2, TEST_SESSION}, test_services(log));
    gateway_end gateway(backend.hub.bound_port());

    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(1), link::control::connect, 7));
    CHECK(log.opened() == 1);

    gateway.send(link::control::data, 7, PAYLOAD);
    const reply r = gateway.wait_reply(2);
    CHECK(is(r, link::control::data, 7) && r.payload == PAYLOAD);
    CHECK(log.data_calls() == 1);

    gateway.send(link::control::disconnect, 7);
    CHECK(wait_until(
        [&]
        {
            return log.closed(close_reason::disconnect) == 1;
        },
        2000ms));

    gateway.send(link::control::data, 7, PAYLOAD);
    CHECK(is(gateway.wait_reply(3), link::control::disconnect, 7));
    CHECK(log.data_calls() == 1);
    CHECK(log.closed_total() == 1);
    CHECK(!log.any_misplaced());
}

// Records in the very first message after the connection notice: the shards hear the up before them, so the answers
// carry the new connection's generation and are not dropped.
//
// 연결 알림 바로 다음의 첫 메시지에 담긴 레코드. 샤드는 그보다 up을 먼저 듣는다. 그래서 답은 새 연결의 generation을
// 달고 버려지지 않는다.
void test_shard_up_before_records()
{
    service_log log;
    running_backend backend({2, TEST_SESSION}, test_services(log));
    raw_dealer dealer(backend.hub.bound_port());
    std::vector<char> batch;
    link::append_client(batch, link::control::connect, 11, 7);
    link::append_client(batch, link::control::data, 11, 7, PAYLOAD);
    dealer.send(batch);

    const std::vector<reply> replies = dealer.receive(2);
    CHECK(replies.size() == 2);
    CHECK(is(replies[0], link::control::connect, 7));
    CHECK(is(replies[1], link::control::data, 7) && replies[1].payload == PAYLOAD);
}

// The ctx values one backend gets from a gateway shard that hands out slots round-robin over `stride` backends: 100
// keys, ctx = (gateway shard << 24) | (offset + stride * i).
//
// slot을 뒷단 `stride`개에 round-robin으로 나눠 주는 gateway 샤드에서 뒷단 하나가 받는 ctx 값. 키 100개,
// ctx = (gateway 샤드 << 24) | (offset + stride * i).
std::vector<std::uint32_t> strided_ctxs(std::uint32_t gateway_shard, std::uint32_t stride, std::uint32_t offset)
{
    std::vector<std::uint32_t> out;
    for (std::uint32_t i = 0; i < 100; ++i)
    {
        out.push_back((gateway_shard << 24) | (offset + stride * i));
    }
    return out;
}

// Every strided pattern of ctx values uses every shard, and no shard gets more than twice its share.
// ctx 값의 모든 stride 패턴이 모든 샤드를 쓰고, 어떤 샤드도 제 몫의 두 배보다 많이 받지 않는다.
void test_session_hash_spreads_strides()
{
    for (const std::uint32_t stride : {1u, 2u, 4u, 8u})
    {
        for (std::uint32_t offset = 1; offset <= stride; ++offset)
        {
            for (const std::uint32_t gateway_shard : {0u, 1u})
            {
                const std::vector<std::uint32_t> ctxs = strided_ctxs(gateway_shard, stride, offset);
                for (const std::size_t threads : {std::size_t{4}, std::size_t{8}})
                {
                    std::vector<std::size_t> counts(threads, 0);
                    for (const std::uint32_t ctx : ctxs)
                    {
                        ++counts[session_key_hash{}(session_key{GATEWAY_SID, 11, ctx}) % threads];
                    }
                    const std::size_t most = *std::max_element(counts.begin(), counts.end());
                    CHECK(*std::min_element(counts.begin(), counts.end()) != 0);
                    CHECK(most * threads <= 2 * ctxs.size());
                }
            }
        }
    }
}

// The hash of one fixed key is a fixed number, so sessions land on the same shards on every platform.
// 고정된 키 하나의 해시는 고정된 수다. 그래서 세션은 모든 플랫폼에서 같은 샤드에 놓인다.
void test_session_hash_golden()
{
    CHECK(GATEWAY_SID == 0x20001);
    CHECK(session_key_hash{}(session_key{GATEWAY_SID, 11, 7}) == static_cast<std::size_t>(0x58328AB88E797921ull));
}

// The ctx values a gateway hands one of its 4 backends by anycast are all 0 modulo 4. The identity hash is std::hash
// of the key's word; where that returns its argument (libstdc++, libc++; MSVC's does not), it puts them on one of
// 4 shards. The mixed hash spreads them everywhere.
//
// gateway가 anycast로 뒷단 4개 중 하나에 주는 ctx 값은 4로 나눈 나머지가 모두 0이다. identity 해시는 키 워드의
// std::hash다. 그것이 인자를 그대로 돌려주는 곳(libstdc++, libc++. MSVC는 아니다)에서는 그것들을 샤드 4개 중 하나에
// 몰아넣는다. mixed 해시는 어디서나 흩는다.
void test_shard_hash_identity()
{
    std::vector<std::size_t> identity(4, 0);
    std::vector<std::size_t> mixed(4, 0);
    for (std::uint32_t i = 0; i < 100; ++i)
    {
        const session_key k{GATEWAY_SID, 11, 4 * i};
        const std::uint64_t word = ((std::uint64_t{k.tunnel} << 32) | k.ctx) ^ (k.gateway * 0x9E3779B97F4A7C15ull);
        CHECK(shard_index(k, 4, shard_hash::identity) == std::hash<std::uint64_t>{}(word) % 4);
        ++identity[shard_index(k, 4, shard_hash::identity)];
        ++mixed[shard_index(k, 4, shard_hash::mixed)];
    }
    if (std::hash<std::uint64_t>{}(12345) == 12345)
    {
        CHECK(*std::max_element(identity.begin(), identity.end()) == 100);
    }
    CHECK(*std::min_element(mixed.begin(), mixed.end()) != 0);
}

// The default shard of a key is its map hash modulo the thread count.
// 키의 기본 샤드는 map 해시를 스레드 수로 나눈 나머지다.
void test_shard_hash_matches_session_key_hash()
{
    for (std::uint32_t i = 0; i < 1000; ++i)
    {
        const session_key k{GATEWAY_SID + i % 3, static_cast<std::uint8_t>(i % 16), i * 7};
        for (const std::size_t shards : {std::size_t{1}, std::size_t{4}, std::size_t{7}})
        {
            CHECK(shard_index(k, shards, shard_hash::mixed) == session_key_hash{}(k) % shards);
        }
    }
}

// 100 sessions of one gateway and tunnel land on all 4 shards, also when the gateway gives this backend only every
// second or every fourth ctx.
//
// 한 gateway, 한 터널의 세션 100개가 샤드 4개 모두에 놓인다. gateway가 이 뒷단에 ctx를 둘에 하나, 넷에 하나만 줄
// 때도 그렇다.
void test_sessions_spread_over_shards()
{
    for (const std::uint32_t stride : {1u, 2u, 4u})
    {
        for (std::uint32_t offset = 1; offset <= stride; ++offset)
        {
            service_log log;
            running_backend backend({4, TEST_SESSION}, test_services(log));
            gateway_end gateway(backend.hub.bound_port());
            std::vector<char> batch;
            for (const std::uint32_t ctx : strided_ctxs(0, stride, offset))
            {
                link::append_client(batch, link::control::connect, 11, ctx);
            }
            gateway.send_batch(std::move(batch));
            gateway.wait_reply(100);

            CHECK(backend.server.shard_count() == 4);
            std::size_t total = 0;
            int used = 0;
            for (std::size_t i = 0; i < backend.server.shard_count(); ++i)
            {
                const std::size_t n = backend.server.shard(i).session_count();
                total += n;
                used += n != 0 ? 1 : 0;
            }
            CHECK(total == 100);
            CHECK(used == 4);
        }
    }
}

// KEEPALIVE keeps a session past its timeout; silence ends it with a DISCONNECT record and on_close(timeout).
// KEEPALIVE는 세션을 timeout 너머까지 유지한다. 조용하면 DISCONNECT 레코드와 on_close(timeout)로 끝난다.
void test_shard_timeout()
{
    service_log log;
    running_backend backend({2, 300ms}, test_services(log));
    gateway_end gateway(backend.hub.bound_port());
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(1), link::control::connect, 7));

    for (int i = 0; i < 10; ++i)
    {
        std::this_thread::sleep_for(100ms);
        gateway.send(link::control::keepalive, 7);
    }
    CHECK(gateway.handler.count() == 1);
    CHECK(log.closed_total() == 0);

    CHECK(wait_until(
        [&]
        {
            return gateway.handler.count() >= 2;
        },
        1000ms));
    CHECK(is(gateway.handler.replies().back(), link::control::disconnect, 7));
    CHECK(wait_until(
        [&]
        {
            return log.closed(close_reason::timeout) == 1;
        },
        1000ms));
    CHECK(log.closed_total() == 1);
}

// A new connection of the gateway: every session of the old one gets on_close(gateway_down), and none is left.
// gateway의 새 연결: 예전 연결의 모든 세션이 on_close(gateway_down)를 받고, 하나도 남지 않는다.
void test_shard_gateway_down()
{
    service_log log;
    running_backend backend({2, TEST_SESSION}, test_services(log));
    auto gateway = std::make_unique<gateway_end>(backend.hub.bound_port());
    std::vector<char> batch;
    for (std::uint32_t ctx = 1; ctx <= 3; ++ctx)
    {
        link::append_client(batch, link::control::connect, 11, ctx);
    }
    gateway->send_batch(std::move(batch));
    gateway->wait_reply(3);

    // The old one goes first, so that it cannot reconnect and take the routing id back.
    // 예전 것을 먼저 없앤다. 다시 연결해 routing id를 도로 가져가지 못하게 한다.
    gateway.reset();
    gateway = std::make_unique<gateway_end>(backend.hub.bound_port());
    CHECK(wait_until(
        [&]
        {
            return log.closed(close_reason::gateway_down) == 3;
        },
        2000ms));
    gateway->send(link::control::data, 1, PAYLOAD);
    CHECK(is(gateway->wait_reply(1), link::control::disconnect, 1));
    CHECK(log.closed_total() == 3);
    CHECK(live_sessions == 0);
    CHECK(!log.any_misplaced());
}

// A CONNECT for an open key replaces the session: on_close(replaced), then a new on_open.
// 열린 키의 CONNECT는 세션을 바꾼다. on_close(replaced), 그다음 새 on_open.
void test_shard_replaced()
{
    service_log log;
    running_backend backend({2, TEST_SESSION}, test_services(log));
    gateway_end gateway(backend.hub.bound_port());
    gateway.send(link::control::connect, 7);
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(2), link::control::connect, 7));
    CHECK(log.opened() == 2);
    CHECK(log.closed(close_reason::replaced) == 1);
    CHECK(log.closed_total() == 1);
    CHECK(live_sessions == 1);
}

// Calls a shard method on a marker DATA:
//   "close"      -> close_session(k)
//   "disconnect" -> disconnect_session(k)
//   "multicast"  -> send_multicast to every open ctx of the shard, ascending
//   "big"        -> send_multicast to ctx 1..65536, one more than one MULTICAST record holds
// Any other DATA is echoed. Opens and closes are written down in `log`.
//
// 표시 DATA를 받으면 샤드 메서드를 부른다:
//   "close"      -> close_session(k)
//   "disconnect" -> disconnect_session(k)
//   "multicast"  -> 샤드의 열린 모든 ctx에게 오름차순으로 send_multicast
//   "big"        -> ctx 1..65536에게 send_multicast. MULTICAST 레코드 하나가 담는 것보다 하나 많다
// 그 밖의 DATA는 되돌린다. 열림과 닫힘은 `log`에 적는다.
class marker_service : public shard_service
{
public:
    explicit marker_service(service_log& log)
        : log_(log)
    {}

    std::unique_ptr<service_session> on_open(backend_shard&, const session_key& k) override
    {
        open_.push_back(k.ctx);
        std::sort(open_.begin(), open_.end());
        const std::scoped_lock lock(log_.mutex);
        ++log_.opens;
        return nullptr;
    }

    void on_data(backend_shard& shard, const session_key& k, service_session*, std::span<const char> payload) override
    {
        const std::string text(payload.begin(), payload.end());
        if (text == "close")
        {
            shard.close_session(k);
        }
        else if (text == "disconnect")
        {
            shard.disconnect_session(k);
        }
        else if (text == "multicast")
        {
            shard.send_multicast(k.gateway, k.tunnel, open_, payload);
        }
        else if (text == "big")
        {
            std::vector<std::uint32_t> all(std::size_t{link::MAX_MULTICAST} + 1);
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                all[i] = static_cast<std::uint32_t>(i + 1);
            }
            shard.send_multicast(k.gateway, k.tunnel, all, payload);
        }
        else
        {
            shard.send_data(k, payload);
        }
    }

    void on_close(backend_shard&, const session_key& k, service_session*, close_reason why) override
    {
        std::erase(open_, k.ctx);
        const std::scoped_lock lock(log_.mutex);
        ++log_.closes[static_cast<std::size_t>(why)];
    }

private:
    service_log& log_;
    std::vector<std::uint32_t> open_; // shard thread only / 샤드 스레드 전용
};

backend_server::service_factory marker_services(service_log& log)
{
    return [&log](std::size_t)
    {
        return std::make_unique<marker_service>(log);
    };
}

std::span<const char> marker(const char* s)
{
    return {s, std::strlen(s)};
}

// close_session sends CLOSE, disconnect_session sends DISCONNECT; each then closes the session with
// on_close(closed_by_service), so a later DATA gets DISCONNECT.
//
// close_session은 CLOSE를, disconnect_session은 DISCONNECT를 보낸다. 둘 다 그다음 on_close(closed_by_service)로
// 세션을 닫는다. 그래서 그 뒤의 DATA는 DISCONNECT를 받는다.
void test_service_close_and_disconnect()
{
    service_log log;
    running_backend backend({2, TEST_SESSION}, marker_services(log));
    gateway_end gateway(backend.hub.bound_port());

    gateway.send(link::control::connect, 7);
    gateway.send(link::control::connect, 8);
    gateway.wait_reply(2);

    gateway.send(link::control::data, 7, marker("close"));
    const reply closed = gateway.wait_reply(3);
    CHECK(is(closed, link::control::close, 7) && closed.payload.empty());
    CHECK(log.closed(close_reason::closed_by_service) == 1);
    gateway.send(link::control::data, 7, PAYLOAD);
    CHECK(is(gateway.wait_reply(4), link::control::disconnect, 7));

    gateway.send(link::control::data, 8, marker("disconnect"));
    CHECK(is(gateway.wait_reply(5), link::control::disconnect, 8));
    CHECK(log.closed(close_reason::closed_by_service) == 2);
    gateway.send(link::control::data, 8, PAYLOAD);
    CHECK(is(gateway.wait_reply(6), link::control::disconnect, 8));
    CHECK(log.closed_total() == 2);
}

// send_multicast to two ctxs is one MULTICAST record, ctxs ascending, payload intact. 65536 ctxs are two records:
// the first, 65535 ctxs and past MAX_BATCH_BYTES, goes alone.
//
// ctx 둘에게 send_multicast하면 MULTICAST 레코드 하나다. ctx는 오름차순이고 페이로드는 그대로다. ctx 65536개는
// 레코드 둘이다. 첫째는 ctx 65535개로 MAX_BATCH_BYTES를 넘으며 혼자 간다.
void test_service_multicast()
{
    service_log log;
    running_backend backend({1, TEST_SESSION}, marker_services(log));
    gateway_end gateway(backend.hub.bound_port());

    gateway.send(link::control::connect, 5);
    gateway.send(link::control::connect, 3);
    gateway.wait_reply(2);

    gateway.send(link::control::data, 5, marker("multicast"));
    const reply m = gateway.wait_reply(3);
    CHECK(m.c == link::control::multicast && m.tunnel == 11);
    CHECK((m.ctxs == std::vector<std::uint32_t>{3, 5}));
    CHECK(std::string(m.payload.begin(), m.payload.end()) == "multicast");

    gateway.send(link::control::data, 3, marker("big"));
    gateway.wait_reply(5);
    const std::vector<reply> all = gateway.handler.replies();
    CHECK(all[3].c == link::control::multicast && all[4].c == link::control::multicast);
    CHECK(all[3].ctxs.size() == link::MAX_MULTICAST);
    CHECK(all[3].ctxs.front() == 1 && all[3].ctxs.back() == link::MAX_MULTICAST);
    CHECK((all[4].ctxs == std::vector<std::uint32_t>{std::uint32_t{link::MAX_MULTICAST} + 1}));
    CHECK(all[3].batch != all[4].batch);
    CHECK(std::string(all[3].payload.begin(), all[3].payload.end()) == "big");
    CHECK(std::string(all[4].payload.begin(), all[4].payload.end()) == "big");
}

// Stopping while DATA keeps coming: stop returns, and every open session gets exactly one on_close(gateway_down) on
// its shard thread. What the link thread posts to a stopped shard never runs.
//
// DATA가 계속 오는 동안 멈춘다. stop은 돌아오고, 열린 모든 세션은 자기 샤드 스레드에서 on_close(gateway_down)를
// 정확히 한 번 받는다. link 스레드가 멈춘 샤드에 post한 것은 실행되지 않는다.
void test_stop_under_load()
{
    service_log log;
    auto backend = std::make_unique<running_backend>(backend_server_options{4, TEST_SESSION}, test_services(log));
    gateway_end gateway(backend->hub.bound_port());
    std::vector<char> batch;
    for (std::uint32_t ctx = 1; ctx <= 50; ++ctx)
    {
        link::append_client(batch, link::control::connect, 11, ctx);
    }
    gateway.send_batch(std::move(batch));
    gateway.wait_reply(50);
    CHECK(log.opened() == 50);

    std::atomic<bool> done{false};
    // The only user of the gateway's sender from here on.
    // 여기부터 gateway의 sender를 쓰는 유일한 스레드.
    std::thread load(
        [&]
        {
            while (!done)
            {
                std::vector<char> data;
                for (std::uint32_t ctx = 1; ctx <= 50; ++ctx)
                {
                    link::append_client(data, link::control::data, 11, ctx, PAYLOAD);
                }
                gateway.send_batch(std::move(data));
                std::this_thread::sleep_for(1ms);
            }
        });
    CHECK(wait_until(
        [&]
        {
            return log.data_calls() >= 500;
        },
        3000ms));

    backend->server.stop();
    CHECK(log.closed(close_reason::gateway_down) == 50);
    // The link still runs and posts DATA to the stopped shards.
    // link는 아직 돌며 멈춘 샤드에 DATA를 post한다.
    const int datas = log.data_calls();
    std::this_thread::sleep_for(100ms);
    CHECK(log.data_calls() == datas);
    backend->hub.stop();
    backend->hub.exit_instance();
    backend.reset();
    done = true;
    load.join();

    CHECK(log.opened() == 50);
    CHECK(log.closed_total() == 50);
    CHECK(live_sessions == 0);
    CHECK(!log.any_misplaced());
}

// ---- session linger ----

constexpr auto TEST_LINGER = 200ms;
constexpr auto LONG_SESSION = 15000ms;

const char* reason_name(close_reason why)
{
    switch (why)
    {
    case close_reason::disconnect:
    {
        return "disconnect";
    }
    case close_reason::timeout:
    {
        return "timeout";
    }
    case close_reason::gateway_down:
    {
        return "gateway_down";
    }
    case close_reason::closed_by_service:
    {
        return "closed_by_service";
    }
    case close_reason::replaced:
    {
        return "replaced";
    }
    case close_reason::linger_ended:
    {
        return "linger_ended";
    }
    }
    return "?";
}

struct numbered_session : service_session
{
    explicit numbered_session(int n)
        : serial(n)
    {}
    int serial; // an address can be reused, a serial is not / 주소는 다시 쓰일 수 있지만 번호는 아니다
};

struct linger_event
{
    session_key key;
    // "open", "data", "detach", "reattach" or "close(<reason>)", then ":<serial>"
    // "open", "data", "detach", "reattach", "close(<reason>)" 중 하나, 그다음 ":<serial>"
    std::string what;
    const service_session* session;
};

// Every callback of the linger tests' services, in call order.
// linger 테스트 서비스의 모든 콜백, 호출 순서대로.
struct linger_log
{
    std::mutex mutex;
    std::vector<linger_event> events;
    int serials = 0;
    // Runs at the end of on_detach, on the shard thread. Set before the backend starts.
    // on_detach 끝에 샤드 스레드에서 돈다. 뒷단이 시작하기 전에 정한다.
    std::function<void(backend_shard&, const session_key&)> detached;

    void add(const session_key& k, const std::string& what, const service_session* s)
    {
        const auto* numbered = dynamic_cast<const numbered_session*>(s);
        const std::scoped_lock lock(mutex);
        events.push_back({k, what + ":" + std::to_string(numbered ? numbered->serial : 0), s});
    }

    // The events of one tunnel, separated by spaces.
    // 터널 하나의 사건들, 공백으로 나눈다.
    std::string trace(std::uint32_t ctx, std::uint8_t tunnel = 11)
    {
        const std::scoped_lock lock(mutex);
        std::string out;
        for (const linger_event& e : events)
        {
            if (e.key.ctx == ctx && e.key.tunnel == tunnel)
            {
                out += (out.empty() ? "" : " ") + e.what;
            }
        }
        return out;
    }

    bool becomes(const std::string& expected, std::uint32_t ctx, std::uint8_t tunnel = 11)
    {
        return wait_until(
            [&]
            {
                return trace(ctx, tunnel) == expected;
            },
            2000ms);
    }

    bool same_session_throughout()
    {
        const std::scoped_lock lock(mutex);
        return std::all_of(events.begin(), events.end(),
                           [&](const linger_event& e)
                           {
                               return e.session == events.front().session;
                           });
    }
};

class linger_service : public shard_service
{
public:
    explicit linger_service(linger_log& log)
        : log_(log)
    {}

    std::unique_ptr<service_session> on_open(backend_shard&, const session_key& k) override
    {
        int serial = 0;
        {
            const std::scoped_lock lock(log_.mutex);
            serial = ++log_.serials;
        }
        auto made = std::make_unique<numbered_session>(serial);
        log_.add(k, "open", made.get());
        return made;
    }

    void on_data(backend_shard& shard, const session_key& k, service_session* s, std::span<const char> payload) override
    {
        log_.add(k, "data", s);
        shard.send_data(k, payload);
    }

    void on_detach(backend_shard& shard, const session_key& k, service_session* s) override
    {
        log_.add(k, "detach", s);
        if (log_.detached)
        {
            log_.detached(shard, k);
        }
    }

    void on_reattach(backend_shard&, const session_key& k, service_session* s) override
    {
        log_.add(k, "reattach", s);
    }

    void on_close(backend_shard&, const session_key& k, service_session* s, close_reason why) override
    {
        log_.add(k, std::string("close(") + reason_name(why) + ")", s);
    }

private:
    linger_log& log_;
};

backend_server::service_factory linger_services(linger_log& log)
{
    return [&log](std::size_t)
    {
        return std::make_unique<linger_service>(log);
    };
}

backend_server_options linger_options(std::chrono::milliseconds linger,
                                      std::chrono::milliseconds session_timeout = LONG_SESSION)
{
    return {1, session_timeout, shard_hash::mixed, linger};
}

// CONNECT 7 and its answer, then DISCONNECT and the detach.
// CONNECT 7과 그 답, 그다음 DISCONNECT와 detach.
void open_and_detach(linger_log& log, gateway_end& gateway)
{
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(1), link::control::connect, 7));
    gateway.send(link::control::disconnect, 7);
    CHECK(log.becomes("open:1 detach:1", 7));
}

// A CONNECT within the linger time brings the same session back.
// linger 시간 안의 CONNECT는 같은 세션을 되돌린다.
void test_linger_reattach()
{
    // Long enough for a slow runner to send the CONNECT in time.
    // 느린 러너도 CONNECT를 제때 보낼 만큼 길게 둔다.
    constexpr auto linger = 1000ms;
    linger_log log;
    running_backend backend(linger_options(linger), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(1), link::control::connect, 7));
    gateway.send(link::control::data, 7, PAYLOAD);
    gateway.wait_reply(2);
    gateway.send(link::control::disconnect, 7);
    CHECK(log.becomes("open:1 data:1 detach:1", 7));
    CHECK(backend.server.shard(0).session_count() == 1);

    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(3), link::control::connect, 7));
    CHECK(log.becomes("open:1 data:1 detach:1 reattach:1", 7));
    CHECK(backend.server.shard(0).session_count() == 1);

    // It is a live session again, past the old deadline.
    // 다시 살아 있는 세션이다. 옛 마감이 지나도 그렇다.
    std::this_thread::sleep_for(linger + 500ms);
    gateway.send(link::control::data, 7, PAYLOAD);
    CHECK(is(gateway.wait_reply(4), link::control::data, 7));
    CHECK(log.becomes("open:1 data:1 detach:1 reattach:1 data:1", 7));
    CHECK(log.same_session_throughout());
}

// Without a CONNECT the session ends with linger_ended and no record; a later CONNECT opens a new one.
// CONNECT가 없으면 세션은 linger_ended로 끝나고 레코드는 없다. 그 뒤의 CONNECT는 새 세션을 연다.
void test_linger_ends_then_connect_is_new()
{
    linger_log log;
    running_backend backend(linger_options(TEST_LINGER), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());
    open_and_detach(log, gateway);

    CHECK(log.becomes("open:1 detach:1 close(linger_ended):1", 7));
    CHECK(gateway.handler.count() == 1);
    CHECK(backend.server.shard(0).session_count() == 0);

    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(2), link::control::connect, 7));
    CHECK(log.becomes("open:1 detach:1 close(linger_ended):1 open:2", 7));
}

// DATA and KEEPALIVE for a detached key get DISCONNECT, as for an unknown key, and leave it detached.
// detach된 키의 DATA와 KEEPALIVE는 모르는 키처럼 DISCONNECT를 받고, 세션은 detach된 채로 남는다.
void test_linger_data_while_detached()
{
    linger_log log;
    running_backend backend(linger_options(5000ms), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());
    open_and_detach(log, gateway);

    gateway.send(link::control::data, 7, PAYLOAD);
    CHECK(is(gateway.wait_reply(2), link::control::disconnect, 7));
    gateway.send(link::control::keepalive, 7);
    CHECK(is(gateway.wait_reply(3), link::control::disconnect, 7));
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(4), link::control::connect, 7));
    CHECK(log.becomes("open:1 detach:1 reattach:1", 7));
}

// No keepalive comes for a closed tunnel, so session_timeout does not end a detached session.
// 닫힌 터널에는 keepalive가 오지 않는다. 그래서 session_timeout은 detach된 세션을 끝내지 않는다.
void test_linger_outlives_session_timeout()
{
    linger_log log;
    running_backend backend(linger_options(5000ms, 200ms), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());
    open_and_detach(log, gateway);

    std::this_thread::sleep_for(500ms);
    CHECK(log.trace(7) == "open:1 detach:1");
    CHECK(gateway.handler.count() == 1);
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(2), link::control::connect, 7));
    CHECK(log.becomes("open:1 detach:1 reattach:1", 7));
}

// A gateway that goes down, and a server that stops, close detached sessions too. No record.
// gateway가 내려가거나 server가 멈추면 detach된 세션도 닫는다. 레코드는 없다.
void test_linger_gateway_down()
{
    linger_log log;
    running_backend backend(linger_options(5000ms), linger_services(log));
    auto gateway = std::make_unique<gateway_end>(backend.hub.bound_port());
    open_and_detach(log, *gateway);

    // The old one goes first, so that it cannot reconnect and take the routing id back.
    // 예전 것을 먼저 없앤다. 다시 연결해 routing id를 도로 가져가지 못하게 한다.
    gateway.reset();
    gateway = std::make_unique<gateway_end>(backend.hub.bound_port());
    CHECK(log.becomes("open:1 detach:1 close(gateway_down):1", 7));
    CHECK(backend.server.shard(0).session_count() == 0);

    // The first reply on the new connection answers this DATA: nothing else was sent.
    // 새 연결의 첫 답은 이 DATA의 답이다. 다른 것은 보내지 않았다.
    gateway->send(link::control::data, 7, PAYLOAD);
    CHECK(is(gateway->wait_reply(1), link::control::disconnect, 7));

    gateway->send(link::control::connect, 8);
    gateway->wait_reply(2);
    gateway->send(link::control::disconnect, 8);
    CHECK(log.becomes("open:2 detach:2", 8));
    backend.server.stop();
    CHECK(log.trace(8) == "open:2 detach:2 close(gateway_down):2");
    CHECK(backend.server.shard(0).session_count() == 0);
}

// For a detached key send_data sends nothing, and close_session and disconnect_session close it with no record.
// detach된 키에는 send_data가 아무것도 보내지 않고, close_session과 disconnect_session은 레코드 없이 닫는다.
void test_linger_send_and_close_while_detached()
{
    linger_log log;
    log.detached = [](backend_shard& shard, const session_key& k)
    {
        shard.send_data(k, PAYLOAD);
        if (k.ctx == 7)
        {
            shard.close_session(k);
        }
        else
        {
            shard.disconnect_session(k);
        }
    };
    running_backend backend(linger_options(5000ms), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());

    gateway.send(link::control::connect, 7);
    gateway.send(link::control::connect, 8);
    gateway.wait_reply(2);
    gateway.send(link::control::disconnect, 7);
    gateway.send(link::control::disconnect, 8);
    CHECK(log.becomes("open:1 detach:1 close(closed_by_service):1", 7));
    CHECK(log.becomes("open:2 detach:2 close(closed_by_service):2", 8));
    CHECK(backend.server.shard(0).session_count() == 0);

    // The next reply answers this CONNECT: nothing was sent in between.
    // 다음 답은 이 CONNECT의 답이다. 그 사이에 보낸 것은 없다.
    gateway.send(link::control::connect, 7);
    CHECK(is(gateway.wait_reply(3), link::control::connect, 7));
    CHECK(log.becomes("open:1 detach:1 close(closed_by_service):1 open:3", 7));
}

// linger 0: DISCONNECT closes at once.
// linger 0: DISCONNECT는 바로 닫는다.
void test_linger_zero_is_today()
{
    linger_log log;
    running_backend backend(linger_options(0ms), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());
    gateway.send(link::control::connect, 7);
    gateway.wait_reply(1);
    gateway.send(link::control::disconnect, 7);
    CHECK(log.becomes("open:1 close(disconnect):1", 7));
    CHECK(backend.server.shard(0).session_count() == 0);
}

// Each tunnel of a connection detaches on its own.
// 연결의 터널은 각각 따로 detach된다.
void test_linger_other_tunnel_independent()
{
    linger_log log;
    running_backend backend(linger_options(5000ms), linger_services(log));
    gateway_end gateway(backend.hub.bound_port());
    gateway.send(link::control::connect, 7, {}, 11);
    gateway.send(link::control::connect, 7, {}, 13);
    gateway.wait_reply(2);
    gateway.send(link::control::disconnect, 7, {}, 13);
    gateway.send(link::control::data, 7, PAYLOAD, 11);
    CHECK(is(gateway.wait_reply(3), link::control::data, 7, 11));
    CHECK(log.becomes("open:1 data:1", 7, 11));
    CHECK(log.becomes("open:2 detach:2", 7, 13));
}

void test_server_options()
{
    service_log log;
    auto throws = [&](std::size_t threads)
    {
        try
        {
            backend_server server({threads, TEST_SESSION}, test_services(log));
            return false;
        }
        catch (const std::invalid_argument&)
        {
            return true;
        }
    };
    // Checks the upper bound without building 256 shards: on macOS each shard's io_context holds a kqueue and a pipe
    // pair, so 256 of them pass the default `ulimit -n` of 256. The constructor checks the range before it calls the
    // factory for shard 0, so a factory that throws stops it before any shard exists.
    //
    // 샤드 256개를 만들지 않고 상한을 확인한다. macOS에서는 샤드마다 io_context가 kqueue와 파이프 한 쌍을 쥐므로 256개면
    // 기본 `ulimit -n` 256을 넘는다. 생성자는 샤드 0의 팩토리를 부르기 전에 범위를 검사한다. 그래서 던지는 팩토리는
    // 샤드가 생기기 전에 생성자를 멈춘다.
    struct factory_reached
    {};
    auto accepted = [](std::size_t threads)
    {
        try
        {
            backend_server server({threads, TEST_SESSION},
                                  [](std::size_t) -> std::unique_ptr<shard_service>
                                  {
                                      throw factory_reached{};
                                  });
        }
        catch (const factory_reached&)
        {
            return true;
        }
        catch (const std::invalid_argument&)
        {
            return false;
        }
        return true; // not reached: the factory always throws / 닿지 않는다. 팩토리는 항상 던진다
    };
    CHECK(throws(0));
    CHECK(throws(257));
    CHECK(!throws(1)); // one real shard is still built / 진짜 샤드 하나는 여전히 만든다
    CHECK(accepted(256));
    CHECK(!accepted(257)); // the sentinel tells the two apart / 센티널이 둘을 구별한다

    // A factory that makes no service.
    // 서비스를 만들지 않는 팩토리.
    bool threw = false;
    try
    {
        backend_server server({1, TEST_SESSION},
                              [](std::size_t)
                              {
                                  return std::unique_ptr<shard_service>();
                              });
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try
    {
        backend_server server({1, TEST_SESSION, shard_hash::mixed, -1ms}, test_services(log));
    }
    catch (const std::invalid_argument&)
    {
        threw = true;
    }
    CHECK(threw);
}

void test_echo_mode_echo()
{
    echo_backend backend(echo_mode::echo, 2);
    auto gateway = std::make_unique<gateway_end>(backend.hub.bound_port());

    gateway->send(link::control::connect, 7);
    CHECK(is(gateway->wait_reply(1), link::control::connect, 7));

    gateway->send(link::control::data, 7, PAYLOAD);
    reply r = gateway->wait_reply(2);
    CHECK(is(r, link::control::data, 7) && r.payload == PAYLOAD);

    // A ctx the backend does not know.
    // 뒷단이 모르는 ctx.
    gateway->send(link::control::data, 9, PAYLOAD);
    r = gateway->wait_reply(3);
    CHECK(is(r, link::control::disconnect, 9) && r.payload.empty());
    gateway->send(link::control::keepalive, 9);
    CHECK(is(gateway->wait_reply(4), link::control::disconnect, 9));

    // A tunnel id out of range and a control a gateway does not send get no answer. The next one does.
    // 범위 밖의 tunnel id와 gateway가 보내지 않는 control에는 답이 없다. 그다음 것에는 있다.
    gateway->send(link::control::connect, 5, {}, 32);
    gateway->send(link::control::close, 7);
    gateway->send(link::control::connect, 7); // the same key again / 같은 키를 다시
    CHECK(is(gateway->wait_reply(5), link::control::connect, 7));

    // The replies to one batch come back in one batch.
    // 한 묶음의 답은 한 묶음으로 온다.
    std::vector<char> batch;
    link::append_client(batch, link::control::connect, 11, 8);
    link::append_client(batch, link::control::data, 11, 8, PAYLOAD);
    link::append_client(batch, link::control::disconnect, 11, 8);
    link::append_client(batch, link::control::data, 11, 8, PAYLOAD);
    gateway->send_batch(std::move(batch));
    gateway->wait_reply(8);
    auto all = gateway->handler.replies();
    CHECK(is(all[5], link::control::connect, 8));
    CHECK(is(all[6], link::control::data, 8));
    CHECK(is(all[7], link::control::disconnect, 8));
    CHECK(all[5].batch == all[6].batch && all[6].batch == all[7].batch);

    // Replies that would pass MAX_BATCH_BYTES are split.
    // MAX_BATCH_BYTES를 넘을 답은 나눠 보낸다.
    const std::vector<char> half(link::MAX_BATCH_BYTES * 3 / 4, 'x');
    batch.clear();
    link::append_client(batch, link::control::data, 11, 7, half);
    link::append_client(batch, link::control::data, 11, 7, half);
    gateway->send_batch(std::move(batch));
    gateway->wait_reply(10);
    all = gateway->handler.replies();
    CHECK(all[8].payload == half && all[9].payload == half);
    CHECK(all[8].batch != all[9].batch);

    // KEEPALIVE keeps the session past the timeout, without an answer.
    // KEEPALIVE는 답 없이 세션을 timeout 너머까지 유지한다.
    for (int i = 0; i < 6; ++i)
    {
        std::this_thread::sleep_for(200ms);
        gateway->send(link::control::keepalive, 7);
    }
    CHECK(gateway->handler.count() == 10);

    // Without it the session times out.
    // 없으면 세션이 시간 초과된다.
    const auto silent_from = clock_type::now();
    CHECK(wait_until(
        [&]
        {
            return gateway->handler.count() >= 11;
        },
        3000ms));
    CHECK(clock_type::now() - silent_from >= TEST_SESSION - 100ms);
    CHECK(is(gateway->handler.replies().back(), link::control::disconnect, 7));

    // A new connection of the gateway has none of the old sessions.
    // gateway의 새 연결에는 예전 세션이 없다.
    gateway->send(link::control::connect, 7);
    CHECK(is(gateway->wait_reply(12), link::control::connect, 7));
    // The old one goes first, so that it cannot reconnect and take the routing id back.
    // 예전 것을 먼저 없앤다. 다시 연결해 routing id를 도로 가져가지 못하게 한다.
    gateway.reset();
    gateway = std::make_unique<gateway_end>(backend.hub.bound_port());
    gateway->send(link::control::data, 7, PAYLOAD);
    CHECK(is(gateway->wait_reply(1), link::control::disconnect, 7));
}

// ---- echo_service modes ----

std::string utf8_path(const std::filesystem::path& path)
{
    const std::u8string u8 = path.u8string();
    return {u8.begin(), u8.end()};
}

// sink answers no DATA. Each shard's service logs what it counted when it is destroyed; the lines are read back from
// a log file, since a consumer's benchmark script reads them. It starts and stops the logger itself.
//
// sink는 DATA에 답하지 않는다. 각 샤드의 서비스는 파괴될 때 센 수를 로그한다. 사용처의 벤치마크 스크립트가 그 줄을 읽으므로
// 로그 파일에서 다시 읽는다. 로거를 스스로 시작하고 멈춘다.
void test_echo_mode_sink()
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "wirecore_backend_test_sink";
    std::filesystem::remove_all(folder);
    logging::configuration log;
    log.module_name = "backend_test";
    log.console = false;
    log.folder_name = utf8_path(folder);
    CHECK(server_log.start(log));
    {
        echo_backend backend(echo_mode::sink, 2);
        gateway_end gateway(backend.hub.bound_port());
        std::vector<char> batch;
        for (std::uint32_t ctx = 1; ctx <= 4; ++ctx)
        {
            link::append_client(batch, link::control::connect, 11, ctx);
        }
        gateway.send_batch(std::move(batch));
        gateway.wait_reply(4);

        batch.clear();
        for (std::uint32_t i = 0; i < 10; ++i)
        {
            link::append_client(batch, link::control::data, 11, 1 + i % 4, PAYLOAD);
        }
        // A DATA behind a DISCONNECT is answered by the framework: the answers show that each shard has handled
        // the DATA before them.
        //
        // DISCONNECT 뒤의 DATA에는 프레임워크가 답한다. 그 답은 각 샤드가 앞의 DATA를 처리했음을 보인다.
        for (std::uint32_t ctx = 1; ctx <= 4; ++ctx)
        {
            link::append_client(batch, link::control::disconnect, 11, ctx);
            link::append_client(batch, link::control::data, 11, ctx, PAYLOAD);
        }
        gateway.send_batch(std::move(batch));
        gateway.wait_reply(8);
        std::this_thread::sleep_for(200ms);
        const std::vector<reply> replies = gateway.handler.replies();
        CHECK(replies.size() == 8);
        CHECK(std::none_of(replies.begin(), replies.end(),
                           [](const reply& r)
                           {
                               return r.c == link::control::data;
                           }));
        backend.stop();
        CHECK(backend.data_records() == 10);
    }
    server_log.stop();

    std::string text;
    for (const auto& file : std::filesystem::directory_iterator(folder))
    {
        std::ifstream in(file.path(), std::ios::binary);
        text.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::uint64_t total = 0;
    for (const char* shard : {"0", "1"})
    {
        const std::string line = std::string("echo: shard ") + shard + " data records received=";
        const std::size_t at = text.find(line);
        CHECK(at != std::string::npos);
        CHECK(text.find(line, at + 1) == std::string::npos);
        total += std::stoull(text.substr(at + line.size()));
    }
    CHECK(total == 10);
    std::filesystem::remove_all(folder);
}

// The counters of the link thread and of the shards, and the log lines that carry them. The scripts that compare runs
// parse those lines, so their text is checked whole.
//
// link 스레드와 샤드의 카운터, 그리고 그것을 싣는 로그 줄. 실행을 비교하는 스크립트가 그 줄을 파싱하므로 글자 전체를
// 확인한다.
void test_backend_stats_counts()
{
    constexpr std::uint32_t SESSIONS = 8;
    constexpr int DATA_PER_SESSION = 10;

    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "wirecore_backend_test_stats";
    std::filesystem::remove_all(folder);
    logging::configuration log;
    log.module_name = "backend_test";
    log.console = false;
    log.folder_name = utf8_path(folder);
    CHECK(server_log.start(log));
    std::vector<std::string> expected;
    {
        echo_backend backend(echo_mode::echo, 4);
        gateway_end gateway(backend.hub.bound_port());
        for (std::uint32_t ctx = 1; ctx <= SESSIONS; ++ctx)
        {
            std::vector<char> batch;
            link::append_client(batch, link::control::connect, 11, ctx);
            for (int i = 0; i < DATA_PER_SESSION; ++i)
            {
                link::append_client(batch, link::control::data, 11, ctx, PAYLOAD);
            }
            gateway.send_batch(std::move(batch));
        }
        // One answer per CONNECT and one echo per DATA.
        // CONNECT마다 답 하나, DATA마다 echo 하나.
        gateway.wait_reply(SESSIONS * (1 + DATA_PER_SESSION));
        backend.stop();
        backend.server.log_stats();

        const backend_link_stats link = backend.server.link_stats();
        CHECK(link.records_in == 88);
        CHECK(link.shard_posts >= 1);
        expected.push_back("[backend] link stats records_in=88 shard_posts=" + std::to_string(link.shard_posts));

        shard_stats sum;
        for (std::size_t i = 0; i < backend.server.shard_count(); ++i)
        {
            const shard_stats s = backend.server.shard(i).stats();
            CHECK(s.flushes <= s.batches_out);
            sum.batches_in += s.batches_in;
            sum.records_in += s.records_in;
            sum.flushes += s.flushes;
            sum.batches_out += s.batches_out;
            sum.records_out += s.records_out;
            expected.push_back(
                "[backend] shard " + std::to_string(i) + " stats batches_in=" + std::to_string(s.batches_in) +
                " records_in=" + std::to_string(s.records_in) + " flushes=" + std::to_string(s.flushes) +
                " batches_out=" + std::to_string(s.batches_out) + " records_out=" + std::to_string(s.records_out));
        }
        CHECK(sum.records_in == 88);
        CHECK(sum.batches_in == link.shard_posts);
        // Every record appended for the gateway: 8 CONNECT answers and 80 echoes.
        // gateway에게 갈 묶음에 덧붙인 모든 레코드: CONNECT 답 8개와 echo 80개.
        CHECK(sum.records_out == 88);
        CHECK(sum.batches_out >= 1 && sum.batches_out <= 88);
        CHECK(sum.flushes >= 1);

        const link_stats hub = backend.hub.stats();
        expected.push_back("[link 0.0.11.1] stats wakes=" + std::to_string(hub.wakes) +
                           " inproc_batches=" + std::to_string(hub.inproc_batches) + " dropped_batches=" +
                           std::to_string(hub.dropped_batches) + " sent_messages=" + std::to_string(hub.sent_messages) +
                           " sent_bytes=" + std::to_string(hub.sent_bytes) +
                           " received_messages=" + std::to_string(hub.received_messages) +
                           " received_bytes=" + std::to_string(hub.received_bytes));
    }
    server_log.stop();

    std::string text;
    for (const auto& file : std::filesystem::directory_iterator(folder))
    {
        std::ifstream in(file.path(), std::ios::binary);
        text.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    for (const std::string& line : expected)
    {
        // The whole rest of a log line.
        // 로그 줄의 나머지 전체.
        CHECK(text.find(line + "\n") != std::string::npos || text.find(line + "\r\n") != std::string::npos);
    }
    std::filesystem::remove_all(folder);
}

// A backend whose link thread is the test's own thread. The hub is made and hands out the senders, but it never
// starts, so the test calls the server's link_handler itself, as the link thread would, one wake at a time.
//
// link 스레드가 테스트 자신의 스레드인 뒷단. hub를 만들어 sender를 나눠 주지만 시작하지 않는다. 그래서 테스트가
// link 스레드처럼 server의 link_handler를 직접, 한 번 깬 것씩 부른다.
struct driven_backend
{
    driven_backend(std::size_t threads, service_log& log)
        : server({threads, TEST_SESSION}, test_services(log)),
          hub(running_backend::options(), server.handler())
    {
        hub.init_instance();
        server.init_instance(hub);
        server.start();
    }

    ~driven_backend()
    {
        server.stop();
        hub.exit_instance();
    }

    link_handler& link()
    {
        return server.handler();
    }

    // Returns once every shard has run what was posted to it before this call.
    // 이 호출 전에 각 샤드에 post된 것을 모든 샤드가 실행한 뒤에 돌아온다.
    void drain_shards()
    {
        for (std::size_t i = 0; i < server.shard_count(); ++i)
        {
            std::promise<void> done;
            std::future<void> ran = done.get_future();
            asio::post(server.shard(i).io(),
                       [&done]
                       {
                           done.set_value();
                       });
            CHECK(ran.wait_for(2s) == std::future_status::ready);
        }
    }

    backend_server server;
    link_hub hub;
};

std::vector<char> connects(const std::vector<std::uint32_t>& ctxs)
{
    std::vector<char> batch;
    for (const std::uint32_t ctx : ctxs)
    {
        link::append_client(batch, link::control::connect, 11, ctx);
    }
    return batch;
}

// `per_shard` ctxs of `gateway` (tunnel 11) on each of `shards` shards, ascending, the first at `first` or above.
// `gateway`(터널 11)의 ctx를 `shards`개 샤드 각각에 `per_shard`개씩, 오름차순으로. 첫 것은 `first` 이상이다.
std::vector<std::uint32_t> spread_ctxs(std::uint64_t gateway, std::size_t shards, int per_shard, std::uint32_t first)
{
    std::vector<std::uint32_t> ctxs;
    std::vector<int> counts(shards, 0);
    for (std::uint32_t ctx = first; ctxs.size() < shards * static_cast<std::size_t>(per_shard); ++ctx)
    {
        const std::size_t s = shard_index(session_key{gateway, 11, ctx}, shards, shard_hash::mixed);
        if (counts[s] < per_shard)
        {
            ++counts[s];
            ctxs.push_back(ctx);
        }
    }
    return ctxs;
}

// Three messages of one wake, each with a CONNECT for the same 8 sessions, two on each of 4 shards: nothing is posted
// until on_tick, which posts one batch to each shard.
//
// 한 번 깬 동안의 메시지 셋. 각각 같은 세션 8개의 CONNECT를 담고, 세션은 샤드 4개에 둘씩 있다: on_tick 전에는
// 아무것도 post하지 않고, on_tick이 샤드마다 묶음 하나를 post한다.
void test_backend_posts_once_per_wake()
{
    constexpr std::size_t SHARDS = 4;
    service_log log;
    driven_backend backend(SHARDS, log);
    const std::vector<std::uint32_t> ctxs = spread_ctxs(GATEWAY_SID, SHARDS, 2, 1);

    backend.link().on_peer_up(GATEWAY_SID, 1);
    const backend_link_stats before = backend.server.link_stats();
    for (int i = 0; i < 3; ++i)
    {
        const std::vector<char> batch = connects(ctxs);
        backend.link().on_batch(GATEWAY_SID, batch);
    }
    CHECK(backend.server.link_stats().records_in == before.records_in + 24);
    CHECK(backend.server.link_stats().shard_posts == before.shard_posts);
    backend.link().on_tick(clock_type::now());
    CHECK(backend.server.link_stats().shard_posts == before.shard_posts + SHARDS);
    // Nothing is held any more.
    // 더 쥐고 있는 것이 없다.
    backend.link().on_tick(clock_type::now());
    CHECK(backend.server.link_stats().shard_posts == before.shard_posts + SHARDS);

    backend.drain_shards();
    CHECK(log.opened() == 24);
    CHECK(log.closed(close_reason::replaced) == 16);
    backend.server.stop();
    for (std::size_t i = 0; i < SHARDS; ++i)
    {
        CHECK(backend.server.shard(i).stats().batches_in == 1);
        CHECK(backend.server.shard(i).stats().records_in == 6);
    }
    CHECK(!log.any_misplaced());
}

// A gateway goes down in the wake its records came in, before on_tick: the shard handles the CONNECT and the DATA,
// then closes the session with gateway_down.
//
// gateway의 레코드가 온 그 깸에서, on_tick 전에 gateway가 내려간다: 샤드는 CONNECT와 DATA를 처리하고, 그다음 세션을
// gateway_down으로 닫는다.
void test_backend_deferred_posts_before_down()
{
    service_log log;
    driven_backend backend(2, log);
    backend.link().on_peer_up(GATEWAY_SID, 1);
    std::vector<char> batch;
    link::append_client(batch, link::control::connect, 11, 7);
    link::append_client(batch, link::control::data, 11, 7, PAYLOAD);
    backend.link().on_batch(GATEWAY_SID, batch);
    backend.link().on_peer_down(GATEWAY_SID);
    CHECK(backend.server.link_stats().shard_posts == 1);
    backend.link().on_tick(clock_type::now());
    CHECK(backend.server.link_stats().shard_posts == 1);

    backend.drain_shards();
    CHECK(log.opened() == 1);
    CHECK(log.data_calls() == 1);
    CHECK(log.closed(close_reason::gateway_down) == 1);
    CHECK(log.closed_total() == 1);
    CHECK(live_sessions == 0);
    CHECK(!log.any_misplaced());
}

// A message whose last record is cut short: on_batch throws link::protocol_error, and the records before the bad one
// are held and posted at on_tick.
//
// 마지막 레코드가 잘린 메시지: on_batch는 link::protocol_error를 던지고, 잘못된 레코드 앞의 레코드는 쥐고 있다가
// on_tick에 post한다.
void test_backend_deferred_protocol_error()
{
    service_log log;
    driven_backend backend(2, log);
    backend.link().on_peer_up(GATEWAY_SID, 1);
    std::vector<char> batch;
    link::append_client(batch, link::control::connect, 11, 7);
    link::append_client(batch, link::control::data, 11, 7, PAYLOAD);
    batch.insert(batch.end(), {'\x00', '\x00', '\x00'});
    bool threw = false;
    try
    {
        backend.link().on_batch(GATEWAY_SID, batch);
    }
    catch (const link::protocol_error&)
    {
        threw = true;
    }
    CHECK(threw);
    CHECK(backend.server.link_stats().records_in == 2);
    CHECK(backend.server.link_stats().shard_posts == 0);
    backend.link().on_tick(clock_type::now());
    CHECK(backend.server.link_stats().shard_posts == 1);

    backend.drain_shards();
    CHECK(log.opened() == 1);
    CHECK(log.data_calls() == 1);
}

// Messages from two gateways in one wake: each shard's sessions carry the gateway their CONNECT came from.
// 한 번 깬 동안 두 gateway에서 온 메시지: 각 샤드의 세션은 자기 CONNECT가 온 gateway를 단다.
void test_backend_deferred_two_gateways()
{
    constexpr std::size_t SHARDS = 4;
    const std::uint64_t second_sid = lpn::sid::parse("0.0.2.2").value().value();
    service_log log;
    driven_backend backend(SHARDS, log);
    backend.link().on_peer_up(GATEWAY_SID, 1);
    backend.link().on_peer_up(second_sid, 1);
    const std::vector<char> a = connects({1, 2, 3, 4, 5, 6, 7, 8});
    const std::vector<char> b = connects({101, 102, 103, 104, 105, 106, 107, 108});
    backend.link().on_batch(GATEWAY_SID, a);
    backend.link().on_batch(second_sid, b);
    backend.link().on_tick(clock_type::now());

    backend.drain_shards();
    const std::vector<std::pair<std::size_t, session_key>> keys = log.opened_keys();
    CHECK(keys.size() == 16);
    for (const auto& [shard, k] : keys)
    {
        CHECK(k.gateway == (k.ctx < 100 ? GATEWAY_SID : second_sid));
        CHECK(shard == shard_index(k, SHARDS, shard_hash::mixed));
    }
    CHECK(!log.any_misplaced());
}

// Messages of two gateways interleaved in one wake, A, B, A, B, as a ROUTER's fair queue gives them, each with records
// for all 4 shards: on_tick posts one batch per gateway and shard. Each gateway's records reach a shard in their
// order: the DATA of the second message finds the session its first message opened.
//
// 한 번 깬 동안 두 gateway의 메시지가 A, B, A, B로 섞여 온다. ROUTER의 공정 큐가 주는 대로다. 메시지마다 샤드 4개
// 모두로 갈 레코드가 있다: on_tick은 gateway와 샤드마다 묶음 하나를 post한다. 각 gateway의 레코드는 그 순서대로
// 샤드에 닿는다. 둘째 메시지의 DATA는 첫 메시지가 연 세션을 찾는다.
void test_backend_deferred_interleaved_gateways()
{
    constexpr std::size_t SHARDS = 4;
    constexpr std::uint32_t B_FIRST = 1000; // B's ctxs start here / B의 ctx는 여기서 시작한다
    const std::uint64_t second_sid = lpn::sid::parse("0.0.2.2").value().value();
    const std::vector<std::uint32_t> a1 = spread_ctxs(GATEWAY_SID, SHARDS, 2, 1);
    const std::vector<std::uint32_t> a2 = spread_ctxs(GATEWAY_SID, SHARDS, 2, a1.back() + 1);
    const std::vector<std::uint32_t> b1 = spread_ctxs(second_sid, SHARDS, 2, B_FIRST);
    const std::vector<std::uint32_t> b2 = spread_ctxs(second_sid, SHARDS, 2, b1.back() + 1);
    CHECK(a2.back() < B_FIRST);
    // DATA for the sessions of the first message, then CONNECTs for new ones.
    // 첫 메시지의 세션에 DATA, 그다음 새 세션의 CONNECT.
    auto second_message = [](const std::vector<std::uint32_t>& opened, const std::vector<std::uint32_t>& fresh)
    {
        std::vector<char> batch;
        for (const std::uint32_t ctx : opened)
        {
            link::append_client(batch, link::control::data, 11, ctx, PAYLOAD);
        }
        const std::vector<char> more = connects(fresh);
        batch.insert(batch.end(), more.begin(), more.end());
        return batch;
    };

    service_log log;
    driven_backend backend(SHARDS, log);
    backend.link().on_peer_up(GATEWAY_SID, 1);
    backend.link().on_peer_up(second_sid, 1);
    const backend_link_stats before = backend.server.link_stats();
    backend.link().on_batch(GATEWAY_SID, connects(a1));
    backend.link().on_batch(second_sid, connects(b1));
    backend.link().on_batch(GATEWAY_SID, second_message(a1, a2));
    backend.link().on_batch(second_sid, second_message(b1, b2));
    CHECK(backend.server.link_stats().shard_posts == before.shard_posts);
    backend.link().on_tick(clock_type::now());
    CHECK(backend.server.link_stats().records_in == before.records_in + 48);
    CHECK(backend.server.link_stats().shard_posts == before.shard_posts + 2 * SHARDS);

    backend.drain_shards();
    CHECK(log.opened() == 32);
    CHECK(log.data_calls() == 16);
    CHECK(log.closed_total() == 0);
    const std::vector<std::pair<std::size_t, session_key>> keys = log.opened_keys();
    CHECK(keys.size() == 32);
    std::vector<std::uint32_t> last_a(SHARDS, 0);
    for (const auto& [shard, k] : keys)
    {
        CHECK(k.gateway == (k.ctx < B_FIRST ? GATEWAY_SID : second_sid));
        CHECK(shard == shard_index(k, SHARDS, shard_hash::mixed));
        if (k.gateway == GATEWAY_SID)
        {
            // A's CONNECTs open on each shard in A's order: a1 ascending, then a2 ascending.
            // A의 CONNECT는 샤드마다 A의 순서로 연다: a1 오름차순, 그다음 a2 오름차순.
            CHECK(k.ctx > last_a[shard]);
            last_a[shard] = k.ctx;
        }
    }
    backend.server.stop();
    for (std::size_t i = 0; i < SHARDS; ++i)
    {
        CHECK(backend.server.shard(i).stats().batches_in == 2);
    }
    CHECK(!log.any_misplaced());
}

bool is_multicast(const reply& r, const std::vector<std::uint32_t>& ctxs, std::uint8_t tunnel = 11)
{
    return r.c == link::control::multicast && r.tunnel == tunnel && r.ctxs == ctxs && r.payload == PAYLOAD;
}

// One shard, groups of 3. DATA goes to the sender's group in one MULTICAST. A new session joins the last group while
// it has room, so the place a session leaves in an earlier group stays free. Members of another tunnel get their own
// record.
//
// 샤드 하나, 3명씩의 그룹. DATA는 보낸 쪽의 그룹에 MULTICAST 하나로 간다. 새 세션은 마지막 그룹에 자리가 있는 동안
// 거기에 들어간다. 그래서 앞선 그룹에서 세션이 나간 자리는 비어 있다. 다른 터널의 구성원은 레코드를 따로 받는다.
void test_multicast_group()
{
    echo_backend backend(echo_mode::multicast, 1, 3);
    gateway_end gateway(backend.hub.bound_port());
    for (std::uint32_t ctx = 1; ctx <= 4; ++ctx)
    {
        gateway.send(link::control::connect, ctx);
        gateway.wait_reply(ctx);
    }

    gateway.send(link::control::data, 1, PAYLOAD);
    CHECK(is_multicast(gateway.wait_reply(5), {1, 2, 3}));
    gateway.send(link::control::data, 4, PAYLOAD);
    CHECK(is_multicast(gateway.wait_reply(6), {4}));

    gateway.send(link::control::disconnect, 2);
    gateway.send(link::control::connect, 5);
    CHECK(is(gateway.wait_reply(7), link::control::connect, 5));
    gateway.send(link::control::data, 1, PAYLOAD);
    CHECK(is_multicast(gateway.wait_reply(8), {1, 3}));
    gateway.send(link::control::data, 5, PAYLOAD);
    CHECK(is_multicast(gateway.wait_reply(9), {4, 5}));

    gateway.send(link::control::connect, 6, {}, 12);
    gateway.wait_reply(10);
    gateway.send(link::control::data, 4, PAYLOAD);
    gateway.wait_reply(12);
    std::vector<reply> all = gateway.handler.replies();
    CHECK(is_multicast(all[10], {4, 5}));
    CHECK(is_multicast(all[11], {6}, 12));

    // A CONNECT for an open key: the old session leaves the group, the new one joins.
    // 열린 키의 CONNECT: 예전 세션은 그룹에서 나가고 새 세션이 들어온다.
    gateway.send(link::control::connect, 4);
    gateway.wait_reply(13);
    gateway.send(link::control::data, 5, PAYLOAD);
    gateway.wait_reply(15);
    all = gateway.handler.replies();
    CHECK(is_multicast(all[13], {4, 5}));
    CHECK(is_multicast(all[14], {6}, 12));

    backend.stop();
    CHECK(backend.data_records() == 6);
}

// A group with sessions of two gateways: one MULTICAST for each, its own ctxs ascending.
// 두 gateway의 세션이 섞인 그룹: gateway마다 MULTICAST 하나씩, 자기 ctx를 오름차순으로.
void test_multicast_two_gateways()
{
    const std::uint64_t second_sid = lpn::sid::parse("0.0.2.2").value().value();
    echo_backend backend(echo_mode::multicast, 1, 4);
    gateway_end a(backend.hub.bound_port());
    gateway_end b(backend.hub.bound_port(), second_sid);
    a.send(link::control::connect, 1);
    a.wait_reply(1);
    a.send(link::control::connect, 2);
    a.wait_reply(2);
    b.send(link::control::connect, 5);
    b.wait_reply(1);
    b.send(link::control::connect, 3);
    b.wait_reply(2);

    a.send(link::control::data, 1, PAYLOAD);
    CHECK(is_multicast(a.wait_reply(3), {1, 2}));
    CHECK(is_multicast(b.wait_reply(3), {3, 5}));
    b.send(link::control::data, 3, PAYLOAD);
    CHECK(is_multicast(a.wait_reply(4), {1, 2}));
    CHECK(is_multicast(b.wait_reply(4), {3, 5}));
}

// ---- backend_app ----

// pre_init_instance with these arguments and this file content. The logger it starts is stopped again.
// 이 인자와 이 파일 내용으로 pre_init_instance를 한다. 시작한 로거는 다시 멈춘다.
bool accepts(const std::vector<std::string>& args, const backend_file& file)
{
    backend_app app(
        "backend_test",
        [&](const std::string&)
        {
            return file;
        },
        [](std::size_t, const backend_config&)
        {
            return std::make_unique<echo_service>(echo_mode::echo, 100);
        });
    std::vector<std::string> text = {"backend_test"};
    text.insert(text.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (std::string& s : text)
    {
        argv.push_back(s.data());
    }
    return app.pre_init_instance(static_cast<int>(argv.size()), argv.data());
}

// The linger that backend_app takes from this file content.
// backend_app이 이 파일 내용에서 받은 linger.
std::chrono::milliseconds configured_linger(const backend_file& file)
{
    backend_app app(
        "backend_test",
        [&](const std::string&)
        {
            return file;
        },
        [](std::size_t, const backend_config&)
        {
            return std::make_unique<echo_service>(echo_mode::echo, 100);
        });
    std::vector<std::string> text = {"backend_test", "--ip", "127.0.0.1", "--config", "unused"};
    std::vector<char*> argv;
    for (std::string& s : text)
    {
        argv.push_back(s.data());
    }
    CHECK(app.pre_init_instance(static_cast<int>(argv.size()), argv.data()));
    return app.config().linger;
}

void test_backend_config()
{
    const std::vector<std::string> args = {"--ip", "127.0.0.1", "--sid", "0.0.11.1", "--config", "unused"};
    backend_file good;
    good.bind_port = 19101;
    good.log.set_level("off");
    CHECK(accepts(args, good));

    backend_file bad = good;
    bad.bind_port = 0; // required / 필수
    CHECK(!accepts(args, bad));
    bad.bind_port = 65536;
    CHECK(!accepts(args, bad));
    bad = good;
    bad.log.set_level("loud");
    CHECK(!accepts(args, bad));
    bad = good;
    bad.link.set_ping_interval_ms(-1);
    CHECK(!accepts(args, bad));
    bad = good;
    bad.link.set_ping_interval_ms(2000);
    bad.link.set_dead_after_ms(2000);
    CHECK(!accepts(args, bad));
    bad = good;
    bad.threads = 257;
    CHECK(!accepts(args, bad));
    backend_file most = good;
    most.threads = 256;
    CHECK(accepts(args, most));

    CHECK(configured_linger(good) == 0ms); // linger_ms 0 is off / linger_ms 0은 끈 것이다
    backend_file lingering = good;
    lingering.linger_ms = 500;
    CHECK(configured_linger(lingering) == 500ms);

    CHECK(!accepts({"--ip", "localhost"}, good));
    CHECK(!accepts({"--sid", "11"}, good));
    CHECK(!accepts({"--port", "1"}, good));
    CHECK(!accepts({"--ip"}, good));
    // No --config: the loader is not called, so there is no bind_port.
    // --config가 없다. loader를 부르지 않으므로 bind_port가 없다.
    CHECK(!accepts({}, good));
}

void test_config_file()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "wirecore_backend_test.json";
    // read_config_file takes UTF-8; path.string() is the ANSI code page on Windows.
    // read_config_file은 UTF-8을 받는다. Windows에서 path.string()은 ANSI 코드 페이지다.
    const std::u8string u8 = path.u8string();
    const std::string utf8(u8.begin(), u8.end());
    const auto write = [&](const char* text)
    {
        std::ofstream(path, std::ios::binary) << text;
    };
    const auto read = [&](wirecore::config::echo_config& c)
    {
        try
        {
            read_config_file(utf8, c);
            return true;
        }
        catch (const config_error&)
        {
            return false;
        }
    };

    wirecore::config::echo_config c;
    write(R"({"log": {"level": "warn"}, "link": {"dead_after_ms": 3000}, "bind_port": 19101, "threads": 4})");
    CHECK(read(c));
    CHECK(c.log().level() == "warn" && c.link().dead_after_ms() == 3000 && c.bind_port() == 19101);
    CHECK(c.threads() == 4);
    write(R"({"bind_prot": 19101})"); // a misspelt key / 잘못 쓴 키
    CHECK(!read(c));
    std::filesystem::remove(path);
    CHECK(!read(c)); // no such file / 파일이 없다
}

// mode and group_size from the file: the defaults, the ranges, and every problem reported together with the rest of
// the configuration's.
//
// 파일의 mode와 group_size: 기본값, 범위, 그리고 모든 문제를 설정의 다른 문제와 함께 알리는 것.
void test_echo_config_mode()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "wirecore_backend_test_mode.json";
    echo_options options;
    std::vector<std::string> problems;
    const auto read = [&](const char* text)
    {
        std::ofstream(path, std::ios::binary) << text;
        wirecore::config::echo_config c;
        read_config_file(utf8_path(path), c);
        problems.clear();
        options = read_echo_options(c, problems);
    };

    read("{}");
    CHECK(problems.empty() && options.mode == echo_mode::echo && options.group_size == 100);
    read(R"({"mode": "echo", "group_size": 0})");
    CHECK(problems.empty() && options.mode == echo_mode::echo && options.group_size == 100);
    read(R"({"mode": "sink", "group_size": 1})");
    CHECK(problems.empty() && options.mode == echo_mode::sink && options.group_size == 1);
    read(R"({"mode": "multicast", "group_size": 65535})");
    CHECK(problems.empty() && options.mode == echo_mode::multicast && options.group_size == 65535);
    read(R"({"mode": "loud"})");
    CHECK(problems.size() == 1);
    read(R"({"mode": ""})");
    CHECK(problems.size() == 1);
    read(R"({"group_size": 65536})");
    CHECK(problems.size() == 1);
    read(R"({"group_size": 70000})");
    CHECK(problems.size() == 1);
    read(R"({"mode": "loud", "group_size": 70000})");
    CHECK(problems.size() == 2);
    std::filesystem::remove(path);

    // backend_app reports them with its own.
    // backend_app은 이것을 자기 문제와 함께 알린다.
    backend_file file;
    file.log.set_level("off");
    file.problems = problems; // bind_port is missing too / bind_port도 없다
    std::ostringstream errors;
    std::streambuf* const old = std::cerr.rdbuf(errors.rdbuf());
    const bool accepted = accepts({"--ip", "127.0.0.1", "--config", "unused"}, file);
    std::cerr.rdbuf(old);
    CHECK(!accepted);
    CHECK(errors.str().find("mode:") != std::string::npos);
    CHECK(errors.str().find("group_size:") != std::string::npos);
    CHECK(errors.str().find("bind_port:") != std::string::npos);

    file.bind_port = 19101;
    CHECK(!accepts({"--ip", "127.0.0.1", "--config", "unused"}, file));
}

// The shard_hash that backend_app takes from this file content, or nullopt when it refuses it.
// backend_app이 이 파일 내용에서 받은 shard_hash. 거부하면 nullopt.
std::optional<shard_hash> configured_shard_hash(const backend_file& file)
{
    backend_app app(
        "backend_test",
        [&](const std::string&)
        {
            return file;
        },
        [](std::size_t, const backend_config&)
        {
            return std::make_unique<echo_service>(echo_mode::echo, 100);
        });
    std::vector<std::string> text = {"backend_test", "--ip", "127.0.0.1", "--config", "unused"};
    std::vector<char*> argv;
    for (std::string& s : text)
    {
        argv.push_back(s.data());
    }
    if (!app.pre_init_instance(static_cast<int>(argv.size()), argv.data()))
    {
        return std::nullopt;
    }
    return app.config().hash;
}

// read_shard_hash: nullopt when the key is absent or wrong; only a wrong value adds a problem.
// read_shard_hash: 키가 없거나 틀리면 nullopt. 틀린 값만 문제를 더한다.
void test_read_shard_hash()
{
    wirecore::config::echo_config c;
    std::vector<std::string> problems;
    CHECK(read_shard_hash(c, problems) == std::nullopt);
    CHECK(problems.empty());
    c.set_shard_hash("mixed");
    CHECK(read_shard_hash(c, problems) == shard_hash::mixed);
    CHECK(problems.empty());
    c.set_shard_hash("identity");
    CHECK(read_shard_hash(c, problems) == shard_hash::identity);
    CHECK(problems.empty());
    c.set_shard_hash("bogus");
    CHECK(read_shard_hash(c, problems) == std::nullopt);
    CHECK(problems == std::vector<std::string>{"shard_hash: expected mixed|identity, got 'bogus'"});
}

// shard_hash from a file through backend_app: mixed by default, identity accepted, and a wrong value reported with
// the rest of the problems.
//
// 파일의 shard_hash를 backend_app까지: 기본은 mixed, identity는 받고, 틀린 값은 다른 문제와 함께 알린다.
void test_echo_config_shard_hash()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "wirecore_backend_test_hash.json";
    // Fills backend_file the way EchoServer's loader does.
    // EchoServer의 loader처럼 backend_file을 채운다.
    const auto load = [&](const char* text)
    {
        std::ofstream(path, std::ios::binary) << text;
        wirecore::config::echo_config c;
        read_config_file(utf8_path(path), c);
        std::filesystem::remove(path);
        backend_file file;
        file.bind_port = 19101;
        file.log.set_level("off");
        file.shard_hash = read_shard_hash(c, file.problems);
        return file;
    };

    CHECK(configured_shard_hash(load("{}")) == shard_hash::mixed);
    CHECK(configured_shard_hash(load(R"({"shard_hash": "mixed"})")) == shard_hash::mixed);
    CHECK(configured_shard_hash(load(R"({"shard_hash": "identity"})")) == shard_hash::identity);

    backend_file file = load(R"({"shard_hash": "bogus"})");
    file.bind_port = 0;
    std::ostringstream errors;
    std::streambuf* const old = std::cerr.rdbuf(errors.rdbuf());
    const bool accepted = configured_shard_hash(file).has_value();
    std::cerr.rdbuf(old);
    CHECK(!accepted);
    CHECK(errors.str().find("shard_hash: expected mixed|identity, got 'bogus'") != std::string::npos);
    CHECK(errors.str().find("bind_port:") != std::string::npos);
}

} // namespace

int main(int argc, char* argv[])
{
    wirecore::testing::init();
    const bool verbose = argc > 1 && std::strcmp(argv[1], "--verbose") == 0;

    test_sessions_basic();
    test_sessions_expire();
    test_sessions_drop_gateway();
    test_session_hash_spreads_strides();
    test_session_hash_golden();
    test_shard_hash_identity();
    test_shard_hash_matches_session_key_hash();

    test_backend_config(); // starts and stops the logger itself / 로거를 스스로 시작하고 멈춘다
    test_config_file();
    test_echo_config_mode();
    test_read_shard_hash();
    test_echo_config_shard_hash();
    test_server_options();
    test_echo_mode_sink();       // starts and stops the logger itself / 로거를 스스로 시작하고 멈춘다
    test_backend_stats_counts(); // starts and stops the logger itself / 로거를 스스로 시작하고 멈춘다

    if (verbose)
    {
        logging::configuration log;
        log.log_level = logging::level::debug;
        log.module_name = "backend_test";
        CHECK(server_log.start(log));
    }
    test_shard_connect_data_disconnect();
    test_shard_up_before_records();
    test_backend_posts_once_per_wake();
    test_backend_deferred_posts_before_down();
    test_backend_deferred_protocol_error();
    test_backend_deferred_two_gateways();
    test_backend_deferred_interleaved_gateways();
    test_sessions_spread_over_shards();
    test_shard_timeout();
    test_shard_gateway_down();
    test_shard_replaced();
    test_linger_reattach();
    test_linger_ends_then_connect_is_new();
    test_linger_data_while_detached();
    test_linger_outlives_session_timeout();
    test_linger_gateway_down();
    test_linger_send_and_close_while_detached();
    test_linger_zero_is_today();
    test_linger_other_tunnel_independent();
    test_service_close_and_disconnect();
    test_service_multicast();
    test_stop_under_load();
    test_echo_mode_echo();
    test_multicast_group();
    test_multicast_two_gateways();
    if (verbose)
    {
        server_log.stop();
    }
    std::cout << "backend_test OK\n";
    return 0;
}
