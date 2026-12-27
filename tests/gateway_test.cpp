// Tests of the gateway's normal path: a real gateway_server on 127.0.0.1, scripted backends (a ROUTER link_hub that
// records what it receives and sends what the test tells it to), and raw clients that write and read LPN frames.
// `gateway_test --verbose` prints the server log at debug level; without it the log is dropped.
//
// gateway 정상 경로의 테스트: 127.0.0.1 위의 실제 gateway_server, 대본대로 움직이는 뒷단(받은 것을 기록하고 테스트가
// 시키는 것을 보내는 ROUTER link_hub), 그리고 LPN 프레임을 직접 쓰고 읽는 클라이언트.
// `gateway_test --verbose`는 서버 로그를 debug 수준으로 찍는다. 없으면 로그는 버려진다.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <asio.hpp>

#include "wirecore/backend/backend_app.h"
#include "wirecore/echo/echo_service.h"
#include "wirecore/gateway/backend_table.h"
#include "wirecore/gateway/gateway_app.h"
#include "wirecore/gateway/gateway_server.h"
#include "wirecore/gateway/gateway_shard.h"
#include "wirecore/link/link_hub.h"
#include "wirecore/link/link_sender.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/link/record.h"
#include "wirecore/lpn/frame.h"
#include "wirecore/lpn/frame_io.h"
#include "wirecore/lpn/sid.h"
#include "wirecore/lpn/wire.h"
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

using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

const std::uint64_t GATEWAY_SID = lpn::sid::parse("0.0.2.1").value().value();
const std::uint64_t LOBBY_SID = lpn::sid::parse("0.0.11.1").value().value();
const std::uint64_t ITEM_SID = lpn::sid::parse("0.0.10.1").value().value();
constexpr std::uint8_t LOBBY = static_cast<std::uint8_t>(lpn::tunnel::lobby);
constexpr std::uint8_t ITEM = static_cast<std::uint8_t>(lpn::tunnel::item);
constexpr std::uint8_t QUEST = static_cast<std::uint8_t>(lpn::tunnel::quest);

constexpr auto TEST_PING = 100ms;
constexpr auto TEST_DEAD = 500ms;
// how long a test waits for something to arrive / 테스트가 무언가 도착하기를 기다리는 시간
constexpr auto ARRIVE = 2000ms;
// how long a test waits to see that nothing arrives / 아무것도 오지 않음을 보려고 기다리는 시간
constexpr auto QUIET = 200ms;

const std::vector<char> PAYLOAD = {'\x87', '\x29', '\x27', '\xDF', '\x0A', '\x00'};
const std::vector<char> REPLY = {'\x01', '\x02', '\x03', '\x04', '\x05'};

// --verbose: a backend_app the test starts logs at debug level too.
// --verbose: 테스트가 시작한 backend_app도 debug 수준으로 로그한다.
bool verbose_log = false;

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

// ---- backend_table ----

void test_backend_table()
{
    const std::uint64_t lobby2 = lpn::sid::parse("0.0.11.2").value().value();
    backend_table t({{lpn::sid::from_value(LOBBY_SID), "a"},
                     {lpn::sid::from_value(lobby2), "b"},
                     {lpn::sid::from_value(ITEM_SID), "c"}});
    const std::uint64_t any_lobby = lpn::sid::parse("0.0.11.0").value().value();

    // Nothing is up yet.
    // 아직 아무것도 살아 있지 않다.
    CHECK(t.pick(LOBBY, 0) == 0);
    CHECK(t.pick(LOBBY, LOBBY_SID) == 0);

    t.set_alive(LOBBY_SID, true);
    t.set_alive(lobby2, true);
    t.set_alive(ITEM_SID, true);
    CHECK(t.alive(LOBBY_SID) && !t.alive(GATEWAY_SID));

    // Anycast (0, or id 0 of the tunnel's type) goes round the live backends of that type.
    // anycast(0, 또는 그 터널 type의 id 0)는 그 type의 살아 있는 뒷단을 돌아가며 고른다.
    const std::uint64_t first = t.pick(LOBBY, 0);
    const std::uint64_t second = t.pick(LOBBY, any_lobby);
    CHECK((first == LOBBY_SID && second == lobby2) || (first == lobby2 && second == LOBBY_SID));
    CHECK(t.pick(LOBBY, 0) == first);
    CHECK(t.pick(ITEM, 0) == ITEM_SID);
    CHECK(t.pick(QUEST, 0) == 0);
    // An anycast of another type is not this tunnel's.
    // 다른 type의 anycast는 이 터널의 것이 아니다.
    CHECK(t.pick(ITEM, any_lobby) == 0);

    // A named backend only if it is configured, up and of the tunnel's type.
    // 지목한 뒷단은 설정에 있고, 살아 있고, 터널의 type일 때만.
    CHECK(t.pick(LOBBY, lobby2) == lobby2);
    CHECK(t.pick(ITEM, LOBBY_SID) == 0);
    CHECK(t.pick(LOBBY, lpn::sid::parse("0.0.11.9").value().value()) == 0);
    t.set_alive(lobby2, false);
    CHECK(t.pick(LOBBY, lobby2) == 0);
    CHECK(t.pick(LOBBY, 0) == LOBBY_SID);
    CHECK(t.pick(LOBBY, 0) == LOBBY_SID);
    CHECK(t.pick(32, 0) == 0);
}

// ---- gateway_options ----

bool rejected(const gateway_options& o)
{
    try
    {
        gateway_server server(o);
        return false;
    }
    catch (const std::invalid_argument&)
    {
        return true;
    }
}

void test_options()
{
    gateway_options o;
    o.ip = "127.0.0.1";
    o.port = 0;
    o.link.peers = {{lpn::sid::from_value(LOBBY_SID), "tcp://127.0.0.1:1"}};
    o.threads = 256;
    CHECK(!rejected(o));
    o.threads = 257;
    CHECK(rejected(o));
    o.threads = 1;
    o.max_sessions = gateway_shard::CTX_SLOT_MASK + 1;
    CHECK(rejected(o));
    o.max_sessions = test_support::TEST_MAX_SESSIONS;
    o.link.role = link_role::router;
    CHECK(rejected(o));
    o.link.role = link_role::dealer;
    o.link.peers = {{lpn::sid::parse("0.0.11.0").value(), "tcp://127.0.0.1:1"}}; // id 0 / id가 0
    CHECK(rejected(o));
    o.link.peers = {{lpn::sid::parse("0.0.32.1").value(), "tcp://127.0.0.1:1"}}; // type 32
    CHECK(rejected(o));
}

// ---- scripted backend ----

struct record_seen
{
    slink::control c{};
    std::uint8_t tunnel = 0;
    std::uint32_t ctx = 0;
    std::vector<char> payload;
    int batch = 0; // which message it came in / 몇 번째 메시지에 왔는지
};

// Keeps every record a backend receives.
// 뒷단이 받은 레코드를 모두 보관한다.
class recording_backend : public link_handler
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
        records_at_down_ = records_.size();
    }

    void on_batch(std::uint64_t, std::span<const char> batch) override
    {
        const std::scoped_lock lock(mutex_);
        const int n = batches_++;
        slink::for_each_record(batch,
                               [&](const slink::record& r)
                               {
                                   records_.push_back({r.c, r.tunnel, r.ctx, {r.payload.begin(), r.payload.end()}, n});
                               });
    }

    bool up()
    {
        const std::scoped_lock lock(mutex_);
        return up_;
    }

    // The generation of the gateway's connection, for link_sender::send.
    // link_sender::send에 쓸 gateway 연결의 generation.
    std::uint32_t generation()
    {
        const std::scoped_lock lock(mutex_);
        return generation_;
    }

    // How many records had arrived when the peer was last reported down.
    // 상대가 마지막으로 down으로 알려졌을 때까지 도착해 있던 레코드 수.
    std::size_t records_at_down()
    {
        const std::scoped_lock lock(mutex_);
        return records_at_down_;
    }

    std::size_t count()
    {
        const std::scoped_lock lock(mutex_);
        return records_.size();
    }

    std::vector<record_seen> records()
    {
        const std::scoped_lock lock(mutex_);
        return records_;
    }

private:
    std::mutex mutex_;
    std::vector<record_seen> records_;
    int batches_ = 0;
    std::size_t records_at_down_ = 0;
    bool up_ = false;
    std::uint32_t generation_ = 0;
};

// A backend on an ephemeral port that answers only what the test sends. The test thread is the one thread that uses
// its sender. kill() ends its process as far as the gateway can tell (every socket closed); revive() starts a new
// one with the same sid on the same port.
//
// 임시 포트의 뒷단. 테스트가 보내는 것만 답한다. sender를 쓰는 스레드는 테스트 스레드 하나다. kill()은 gateway가
// 알 수 있는 한 그 프로세스를 끝낸다(모든 소켓을 닫는다). revive()는 같은 sid, 같은 포트로 새 프로세스를 띄운다.
struct script_backend
{
    explicit script_backend(std::uint64_t sid)
        : sid(sid)
    {
        launch("tcp://127.0.0.1:0");
        port = hub->bound_port();
    }

    ~script_backend()
    {
        kill();
    }

    void launch(const std::string& endpoint)
    {
        hub = std::make_unique<link_hub>(options(sid, endpoint), handler);
        hub->init_instance();
        sender = hub->make_sender();
        hub->start();
    }

    void kill()
    {
        if (hub)
        {
            sender = {};
            hub->exit_instance();
            hub.reset();
        }
    }

    void revive()
    {
        CHECK(!hub);
        launch("tcp://127.0.0.1:" + std::to_string(port));
    }

    static link_options options(std::uint64_t sid, const std::string& endpoint)
    {
        link_options o;
        o.self = lpn::sid::from_value(sid);
        o.role = link_role::router;
        o.bind_endpoint = endpoint;
        o.ping_interval = TEST_PING;
        o.dead_after = TEST_DEAD;
        return o;
    }

    link_peer peer() const
    {
        return {lpn::sid::from_value(sid), "tcp://127.0.0.1:" + std::to_string(port)};
    }

    void send(slink::control c, std::uint8_t tunnel, std::uint32_t ctx, std::span<const char> payload = {})
    {
        std::vector<char> batch;
        slink::append_client(batch, c, tunnel, ctx, payload);
        send_batch(std::move(batch));
    }

    void send_batch(std::vector<char>&& batch)
    {
        sender.send(GATEWAY_SID, handler.generation(), std::move(batch));
    }

    // Waits for `n` records in all, checks that no more came, and returns them.
    // 모두 `n`개의 레코드를 기다리고, 더 오지 않았는지 확인한 뒤 돌려준다.
    std::vector<record_seen> wait_records(std::size_t n)
    {
        CHECK(wait_until(
            [&]
            {
                return handler.count() >= n;
            },
            ARRIVE));
        CHECK(handler.count() == n);
        return handler.records();
    }

    // Checks that the count stays `n` for QUIET.
    // QUIET 동안 수가 `n`으로 머무는지 확인한다.
    void expect_no_more(std::size_t n)
    {
        std::this_thread::sleep_for(QUIET);
        CHECK(handler.count() == n);
    }

    std::uint64_t sid;
    recording_backend handler;
    // null while killed / kill된 동안 null
    std::unique_ptr<link_hub> hub;
    link_sender sender;
    std::uint16_t port = 0;
};

bool is(const record_seen& r, slink::control c, std::uint8_t tunnel, std::uint32_t ctx)
{
    return r.c == c && r.tunnel == tunnel && r.ctx == ctx;
}

// ---- gateway ----

// A started gateway whose backends are all up on both sides.
// 시작된 gateway. 모든 뒷단이 양쪽에서 살아 있다.
struct test_gateway
{
    explicit test_gateway(const std::vector<script_backend*>& backends, unsigned threads = 1,
                          std::chrono::milliseconds session_timeout = lpn::SESSION_TIMEOUT)
        : server(options(backends, threads, session_timeout))
    {
        server.init_instance();
        server.start();
        CHECK(wait_until(
            [&]
            {
                if (server.backends_up() != backends.size())
                {
                    return false;
                }
                for (script_backend* b : backends)
                {
                    if (!b->handler.up())
                    {
                        return false;
                    }
                }
                return true;
            },
            ARRIVE));
    }

    ~test_gateway()
    {
        server.stop();
        server.exit_instance();
    }

    static gateway_options options(const std::vector<script_backend*>& backends, unsigned threads,
                                   std::chrono::milliseconds session_timeout = lpn::SESSION_TIMEOUT)
    {
        gateway_options o;
        o.ip = "127.0.0.1";
        o.port = 0;
        o.threads = threads;
        o.session_timeout = session_timeout;
        o.backlog = test_support::TEST_BACKLOG;
        o.max_sessions = test_support::TEST_MAX_SESSIONS;
        o.sid = lpn::sid::from_value(GATEWAY_SID);
        for (script_backend* b : backends)
        {
            o.link.peers.push_back(b->peer());
        }
        o.link.ping_interval = TEST_PING;
        o.link.dead_after = TEST_DEAD;
        return o;
    }

    gateway_server server;
};

// ---- raw client ----

// A client that writes LPN frames and reads them with a time limit. One thread.
// LPN 프레임을 쓰고 시간 한도를 두고 읽는 클라이언트. 스레드 하나.
class raw_client
{
public:
    enum class status
    {
        frame,
        closed, // EOF or reset / EOF 또는 reset
        timeout,
    };

    struct result
    {
        status st = status::timeout;
        lpn::frame f;
    };

    explicit raw_client(std::uint16_t port)
        : socket_(io_)
    {
        socket_.connect({asio::ip::make_address("127.0.0.1"), port});
    }

    void send(const lpn::frame& f)
    {
        lpn::write_frame(socket_, f);
    }

    // Every frame in one write: the gateway sees them in one segment (loopback).
    // 모든 프레임을 쓰기 한 번에: gateway는 그것을 세그먼트 하나로 본다(loopback).
    void send_together(const std::vector<lpn::frame>& frames)
    {
        std::vector<char> bytes;
        for (const lpn::frame& f : frames)
        {
            const std::vector<char> one = lpn::encode(f);
            bytes.insert(bytes.end(), one.begin(), one.end());
        }
        asio::write(socket_, asio::buffer(bytes));
    }

    // Writes raw bytes; false once the connection is gone (no exception).
    // 바이트를 그대로 쓴다. 연결이 없어지면 false(예외 없음).
    bool send_bytes(std::span<const char> bytes)
    {
        std::error_code ec;
        asio::write(socket_, asio::buffer(bytes.data(), bytes.size()), ec);
        return !ec;
    }

    void connect(std::uint8_t tunnel, std::uint64_t sid)
    {
        send(lpn::make_tunnel(tunnel, lpn::packet_type::connect, sid));
    }

    void disconnect(std::uint8_t tunnel, std::uint64_t sid)
    {
        send(lpn::make_tunnel(tunnel, lpn::packet_type::disconnect, sid));
    }

    void data(std::uint8_t tunnel, std::uint64_t sid, std::span<const char> payload)
    {
        send(lpn::make_tunnel(tunnel, lpn::packet_type::data, sid, payload));
    }

    void heartbeat()
    {
        send(lpn::make_heartbeat(lpn::heartbeat_command::noop_req));
    }

    // Reads one frame and checks that it is the answer to heartbeat().
    // 프레임 하나를 읽고 heartbeat()의 답인지 확인한다.
    void expect_heartbeat_reply()
    {
        const result r = read();
        CHECK(r.st == status::frame);
        CHECK(r.f.type == lpn::packet_type::heartbeat);
        CHECK(r.f.param == static_cast<std::uint8_t>(lpn::heartbeat_command::noop_res));
    }

    result read(std::chrono::milliseconds limit = ARRIVE)
    {
        result out;
        char len[lpn::FRAME_LEN_SIZE];
        out.st = read_exact(asio::buffer(len), limit);
        if (out.st != status::frame)
        {
            return out;
        }
        std::vector<char> body(lpn::get_u32(len));
        out.st = read_exact(asio::buffer(body), limit);
        if (out.st == status::frame)
        {
            out.f = lpn::decode_body(body);
        }
        return out;
    }

    // Reads one frame and checks its type, tunnel and sid.
    // 프레임 하나를 읽고 type, 터널, sid를 확인한다.
    lpn::frame expect(lpn::packet_type type, std::uint8_t tunnel, std::uint64_t sid)
    {
        const result r = read();
        CHECK(r.st == status::frame);
        CHECK(r.f.type == type);
        CHECK(r.f.tunnel_id() == tunnel);
        CHECK(r.f.server_sid == sid);
        return r.f;
    }

    void expect_quiet()
    {
        CHECK(read(QUIET).st == status::timeout);
    }

    void close()
    {
        std::error_code ec;
        socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        socket_.close(ec);
    }

private:
    status read_exact(asio::mutable_buffer buf, std::chrono::milliseconds limit)
    {
        bool done = false;
        std::error_code ec;
        asio::async_read(socket_, buf,
                         [&](std::error_code e, std::size_t)
                         {
                             ec = e;
                             done = true;
                         });
        io_.restart();
        io_.run_for(limit);
        if (!done)
        {
            socket_.cancel();
            io_.restart();
            io_.run();
            return status::timeout;
        }
        return ec ? status::closed : status::frame;
    }

    asio::io_context io_;
    asio::ip::tcp::socket socket_;
};

// Opens `tunnel` from `client` with `sid` (anycast by default) and has `backend` accept it. Returns the ctx the
// backend saw.
//
// `client`에서 `sid`(기본은 anycast)로 `tunnel`을 열고 `backend`가 받아들이게 한다. 뒷단이 본 ctx를 돌려준다.
std::uint32_t open_tunnel(raw_client& client, script_backend& backend, std::uint8_t tunnel, std::uint64_t sid = 0)
{
    const std::size_t before = backend.handler.count();
    client.connect(tunnel, sid);
    const record_seen r = backend.wait_records(before + 1).back();
    CHECK(r.c == slink::control::connect && r.tunnel == tunnel && r.payload.empty());
    backend.send(slink::control::connect, tunnel, r.ctx);
    client.expect(lpn::packet_type::connect, tunnel, backend.sid);
    return r.ctx;
}

void test_connect_then_data()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());

    client.connect(LOBBY, 0);
    std::vector<record_seen> seen = backend.wait_records(1);
    CHECK(seen[0].c == slink::control::connect && seen[0].tunnel == LOBBY && seen[0].payload.empty());
    const std::uint32_t ctx = seen[0].ctx;
    // No answer before the backend's.
    // 뒷단의 답 전에는 답이 없다.
    client.expect_quiet();
    backend.send(slink::control::connect, LOBBY, ctx);
    client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);

    client.data(LOBBY, LOBBY_SID, PAYLOAD);
    seen = backend.wait_records(2);
    CHECK(is(seen[1], slink::control::data, LOBBY, ctx) && seen[1].payload == PAYLOAD);

    backend.send(slink::control::data, LOBBY, ctx, REPLY);
    const lpn::frame f = client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID);
    CHECK(f.payload == REPLY);
    CHECK(gateway.server.session_count() == 1);
}

void test_first_data_opens_tunnel()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());

    client.data(LOBBY, 0, PAYLOAD);
    const std::vector<record_seen> seen = backend.wait_records(2);
    CHECK(seen[0].c == slink::control::connect && seen[0].tunnel == LOBBY);
    CHECK(is(seen[1], slink::control::data, LOBBY, seen[0].ctx) && seen[1].payload == PAYLOAD);
    // CONNECT and DATA in the same batch, in that order.
    // CONNECT와 DATA가 같은 묶음에 그 순서로.
    CHECK(seen[0].batch == seen[1].batch);

    backend.send(slink::control::connect, LOBBY, seen[0].ctx);
    client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
}

void test_client_disconnect_tunnel()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);

    client.disconnect(LOBBY, LOBBY_SID);
    std::vector<record_seen> seen = backend.wait_records(2);
    CHECK(is(seen[1], slink::control::disconnect, LOBBY, ctx));
    client.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);

    // The connection stays; the next DATA opens a new tunnel.
    // 연결은 남는다. 다음 DATA가 새 터널을 연다.
    client.data(LOBBY, 0, PAYLOAD);
    seen = backend.wait_records(4);
    CHECK(is(seen[2], slink::control::connect, LOBBY, ctx));
    CHECK(is(seen[3], slink::control::data, LOBBY, ctx) && seen[3].payload == PAYLOAD);
    CHECK(gateway.server.session_count() == 1);
}

void test_client_close_sends_disconnects()
{
    script_backend lobby(LOBBY_SID);
    script_backend item(ITEM_SID);
    test_gateway gateway({&lobby, &item});
    raw_client client(gateway.server.port());
    const std::uint32_t lobby_ctx = open_tunnel(client, lobby, LOBBY);
    const std::uint32_t item_ctx = open_tunnel(client, item, ITEM);
    CHECK(lobby_ctx == item_ctx);

    client.close();
    CHECK(is(lobby.wait_records(2)[1], slink::control::disconnect, LOBBY, lobby_ctx));
    CHECK(is(item.wait_records(2)[1], slink::control::disconnect, ITEM, item_ctx));
    CHECK(wait_until(
        [&]
        {
            return gateway.server.session_count() == 0;
        },
        ARRIVE));
}

void test_no_backend_fails()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());

    client.connect(QUEST, 0);
    client.expect(lpn::packet_type::failed, QUEST, 0);
    backend.expect_no_more(0);
}

void test_short_payload_closes()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());

    const std::vector<char> two = {'\x87', '\x29'};
    client.data(LOBBY, 0, two);
    CHECK(client.read().st == raw_client::status::closed);
    backend.expect_no_more(0);
}

// N DATA frames in one segment are all read in one go, so they reach the backend in order and in one batch.
// 세그먼트 하나에 든 DATA 프레임 N개는 한 번에 읽힌다. 그래서 순서대로, 묶음 하나로 뒷단에 닿는다.
void test_gateway_several_frames_one_segment()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);

    constexpr std::size_t N = 8;
    std::vector<lpn::frame> frames;
    for (std::size_t i = 0; i < N; ++i)
    {
        std::vector<char> payload = PAYLOAD;
        payload.push_back(static_cast<char>(i));
        frames.push_back(lpn::make_tunnel(LOBBY, lpn::packet_type::data, LOBBY_SID, payload));
    }
    client.send_together(frames);
    const std::vector<record_seen> seen = backend.wait_records(1 + N);
    for (std::size_t i = 0; i < N; ++i)
    {
        const record_seen& r = seen[1 + i];
        CHECK(is(r, slink::control::data, LOBBY, ctx) && r.payload == frames[i].payload);
        CHECK(r.batch == seen[1].batch);
    }
}

// A frame that closes the session, then a valid DATA in the same segment: the DATA is never handled.
// 세션을 닫는 프레임, 그리고 같은 세그먼트의 올바른 DATA: 그 DATA는 처리되지 않는다.
void test_gateway_close_mid_read()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());

    const std::vector<char> two = {'\x87', '\x29'};
    client.send_together({lpn::make_tunnel(LOBBY, lpn::packet_type::data, 0, two),
                          lpn::make_tunnel(LOBBY, lpn::packet_type::data, 0, PAYLOAD)});
    CHECK(client.read().st == raw_client::status::closed);
    backend.expect_no_more(0);
}

// Only a completed frame refreshes the timeout. With session_timeout 300 ms: heartbeats every 100 ms keep the session
// for two timeouts, then a frame trickled one byte every 50 ms, never completed, does not, so the gateway closes the
// connection about one timeout (plus the watchdog's 75 ms period) after the last heartbeat. A refresh per read would
// keep it open for the whole 1.5 s trickle.
//
// 완성된 프레임만 timeout을 갱신한다. session_timeout 300 ms에서: 100 ms마다의 하트비트는 timeout의 두 배 동안 세션을
// 살려 둔다. 그다음 50 ms마다 한 바이트씩 흘려 보내고 끝내 완성하지 않는 프레임은 살려 두지 않는다. 그래서 gateway는
// 마지막 하트비트에서 대략 timeout 하나(와 워치독 주기 75 ms) 뒤에 연결을 닫는다. 읽기마다 갱신한다면 1.5초 동안
// 흘려 보내는 내내 열려 있을 것이다.
void test_gateway_partial_frame_does_not_refresh_timeout()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend}, 1, 300ms);
    raw_client client(gateway.server.port());

    for (int i = 0; i < 6; ++i)
    {
        client.heartbeat();
        client.expect_heartbeat_reply();
        std::this_thread::sleep_for(100ms);
    }
    client.heartbeat();
    client.expect_heartbeat_reply();
    const auto last_frame = clock_type::now();

    const std::vector<char> partial =
        lpn::encode(lpn::make_tunnel(LOBBY, lpn::packet_type::data, 0, std::vector<char>(1000, 'x')));
    bool closed = false;
    for (std::size_t i = 0; i < partial.size() - 1 && clock_type::now() - last_frame < 1500ms; ++i)
    {
        if (!client.send_bytes(std::span<const char>(partial).subspan(i, 1)))
        {
            closed = true;
            break;
        }
        const raw_client::status st = client.read(50ms).st;
        CHECK(st != raw_client::status::frame);
        if (st == raw_client::status::closed)
        {
            closed = true;
            break;
        }
    }
    const auto after = clock_type::now() - last_frame;
    CHECK(closed);
    CHECK(after >= 200ms);
    CHECK(after < 1000ms);
    CHECK(wait_until(
        [&]
        {
            return gateway.server.session_count() == 0;
        },
        ARRIVE));
    backend.expect_no_more(0);
}

// The shard counters for an exchange whose segments the test controls: a CONNECT (one segment) answered in one write,
// then N DATA in one segment answered by one link batch of N replies, so in one write.
//
// 테스트가 세그먼트를 정하는 주고받기의 샤드 카운터: CONNECT(세그먼트 하나)에 쓰기 하나로 답하고, 이어서 세그먼트
// 하나에 든 DATA N개에 답장 N개가 든 link 묶음 하나로, 그래서 쓰기 하나로 답한다.
void test_gateway_shard_counters()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);

    constexpr std::size_t N = 5;
    const std::vector<lpn::frame> frames(N, lpn::make_tunnel(LOBBY, lpn::packet_type::data, LOBBY_SID, PAYLOAD));
    client.send_together(frames);
    backend.wait_records(1 + N);
    std::vector<char> batch;
    for (std::size_t i = 0; i < N; ++i)
    {
        slink::append_client(batch, slink::control::data, LOBBY, ctx, REPLY);
    }
    backend.send_batch(std::move(batch));
    for (std::size_t i = 0; i < N; ++i)
    {
        CHECK(client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == REPLY);
    }

    gateway.server.stop();
    const std::vector<gateway_shard_stats> stats = gateway.server.shard_stats();
    CHECK(stats.size() == 1);
    CHECK(stats[0].reads == 2);
    CHECK(stats[0].frames_in == 1 + N);
    CHECK(stats[0].writes == 2);
    CHECK(stats[0].frames_out == 1 + N);
}

void test_multicast_across_shards()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend}, 4);

    std::vector<std::unique_ptr<raw_client>> clients;
    std::vector<std::uint32_t> ctxs;
    std::set<std::size_t> shards;
    for (int i = 0; i < 8; ++i)
    {
        clients.push_back(std::make_unique<raw_client>(gateway.server.port()));
        ctxs.push_back(open_tunnel(*clients.back(), backend, LOBBY));
        shards.insert(gateway_shard::shard_of(ctxs.back()));
    }
    CHECK(shards.size() == 4);

    std::vector<char> batch;
    slink::append_multicast(batch, LOBBY, ctxs, PAYLOAD);
    backend.send_batch(std::move(batch));
    for (auto& c : clients)
    {
        CHECK(c->expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == PAYLOAD);
    }
    // Exactly once each.
    // 각각 정확히 한 번.
    for (auto& c : clients)
    {
        c->expect_quiet();
    }
}

void test_stale_ctx_is_ignored()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client a(gateway.server.port());
    raw_client b(gateway.server.port());
    const std::uint32_t ctx_a = open_tunnel(a, backend, LOBBY);
    const std::uint32_t ctx_b = open_tunnel(b, backend, LOBBY);
    CHECK(ctx_a != ctx_b);

    a.close();
    CHECK(is(backend.wait_records(3)[2], slink::control::disconnect, LOBBY, ctx_a));

    std::vector<char> batch;
    const std::vector<std::uint32_t> both = {ctx_a, ctx_b};
    slink::append_multicast(batch, LOBBY, both, PAYLOAD);
    slink::append_client(batch, slink::control::data, LOBBY, ctx_a, REPLY);
    // A record of a ctx that was never handed out, and of a tunnel B never opened.
    // 한 번도 준 적 없는 ctx의 레코드, 그리고 B가 연 적 없는 터널의 레코드.
    slink::append_client(batch, slink::control::data, LOBBY, ctx_b + 1000, REPLY);
    slink::append_client(batch, slink::control::data, ITEM, ctx_b, REPLY);
    backend.send_batch(std::move(batch));

    CHECK(b.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == PAYLOAD);
    b.expect_quiet();

    // The gateway still works.
    // gateway는 여전히 동작한다.
    raw_client c(gateway.server.port());
    const std::uint32_t ctx_c = open_tunnel(c, backend, LOBBY);
    CHECK(ctx_c != ctx_a && ctx_c != ctx_b);
    backend.send(slink::control::data, LOBBY, ctx_c, REPLY);
    CHECK(c.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == REPLY);
}

void test_rebind_same_backend()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());
    open_tunnel(client, backend, LOBBY);

    client.connect(LOBBY, 0);
    client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
    client.connect(LOBBY, LOBBY_SID);
    client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
    backend.expect_no_more(1);
}

// stop() closes the sessions while the link still runs, so their DISCONNECT records reach the backends.
// stop()은 link가 아직 도는 동안 세션을 닫는다. 그래서 그 DISCONNECT 레코드가 뒷단에 닿는다.
void test_stop_sends_disconnects()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend}, 2);
    raw_client a(gateway.server.port());
    raw_client b(gateway.server.port());
    const std::uint32_t ctx_a = open_tunnel(a, backend, LOBBY);
    const std::uint32_t ctx_b = open_tunnel(b, backend, LOBBY);
    CHECK(gateway_shard::shard_of(ctx_a) != gateway_shard::shard_of(ctx_b));

    gateway.server.stop();
    const std::vector<record_seen> seen = backend.wait_records(4);
    CHECK((is(seen[2], slink::control::disconnect, LOBBY, ctx_a) &&
           is(seen[3], slink::control::disconnect, LOBBY, ctx_b)) ||
          (is(seen[2], slink::control::disconnect, LOBBY, ctx_b) &&
           is(seen[3], slink::control::disconnect, LOBBY, ctx_a)));
    CHECK(a.read().st == raw_client::status::closed);
    CHECK(b.read().st == raw_client::status::closed);
    CHECK(gateway.server.session_count() == 0);
}

// ---- failure paths and KEEPALIVE ----

// Waits until the gateway counts `n` backends up.
// gateway가 살아 있는 뒷단을 `n`개로 셀 때까지 기다린다.
void wait_backends_up(test_gateway& gateway, std::size_t n, std::chrono::milliseconds limit = ARRIVE)
{
    CHECK(wait_until(
        [&]
        {
            return gateway.server.backends_up() == n;
        },
        limit));
}

void test_heartbeat_sends_keepalive()
{
    script_backend lobby(LOBBY_SID);
    script_backend item(ITEM_SID);
    test_gateway gateway({&lobby, &item});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, lobby, LOBBY);
    open_tunnel(client, item, ITEM);

    client.heartbeat();
    client.expect_heartbeat_reply();
    CHECK(is(lobby.wait_records(2)[1], slink::control::keepalive, LOBBY, ctx));
    CHECK(is(item.wait_records(2)[1], slink::control::keepalive, ITEM, ctx));
    CHECK(lobby.handler.records()[1].payload.empty());

    // A tunnel still opening gets no KEEPALIVE: only open tunnels do (design 6.5).
    // 아직 열리는 중인 터널은 KEEPALIVE를 받지 않는다. 열린 터널만 받는다(설계 6.5).
    raw_client opening(gateway.server.port());
    opening.connect(LOBBY, 0);
    CHECK(lobby.wait_records(3)[2].c == slink::control::connect);
    opening.heartbeat();
    opening.expect_heartbeat_reply();

    // A client with no tunnel: the backends get nothing.
    // 터널이 없는 클라이언트: 뒷단은 아무것도 받지 않는다.
    raw_client bare(gateway.server.port());
    bare.heartbeat();
    bare.expect_heartbeat_reply();
    lobby.expect_no_more(3);
    item.expect_no_more(2);
}

void test_backend_disconnect()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);

    backend.send(slink::control::disconnect, LOBBY, ctx);
    client.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);
    // Nothing goes back to the backend that closed it.
    // 닫은 뒷단에는 아무것도 돌아가지 않는다.
    backend.expect_no_more(1);

    // The connection stays; the next DATA opens a new tunnel.
    // 연결은 남는다. 다음 DATA가 새 터널을 연다.
    client.data(LOBBY, LOBBY_SID, PAYLOAD);
    const std::vector<record_seen> seen = backend.wait_records(3);
    CHECK(is(seen[1], slink::control::connect, LOBBY, ctx));
    CHECK(is(seen[2], slink::control::data, LOBBY, ctx) && seen[2].payload == PAYLOAD);
    CHECK(gateway.server.session_count() == 1);
}

void test_backend_failed()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());

    // The first DATA opens the tunnel; the backend refuses it.
    // 첫 DATA가 터널을 연다. 뒷단이 거부한다.
    client.data(LOBBY, 0, PAYLOAD);
    std::vector<record_seen> seen = backend.wait_records(2);
    const std::uint32_t ctx = seen[0].ctx;
    backend.send(slink::control::failed, LOBBY, ctx);
    client.expect(lpn::packet_type::failed, LOBBY, LOBBY_SID);
    backend.expect_no_more(2);

    // The tunnel is closed: a late CONNECT is ignored and the next DATA opens it again.
    // 터널은 닫혔다. 늦게 온 CONNECT는 무시되고 다음 DATA가 터널을 다시 연다.
    backend.send(slink::control::connect, LOBBY, ctx);
    client.expect_quiet();
    client.data(LOBBY, 0, PAYLOAD);
    seen = backend.wait_records(4);
    CHECK(is(seen[2], slink::control::connect, LOBBY, ctx));
    CHECK(is(seen[3], slink::control::data, LOBBY, ctx));

    // FAILED on an open tunnel closes it like DISCONNECT.
    // 열린 터널의 FAILED는 DISCONNECT처럼 터널을 닫는다.
    backend.send(slink::control::connect, LOBBY, ctx);
    client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
    backend.send(slink::control::failed, LOBBY, ctx);
    client.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);
    backend.expect_no_more(4);
    CHECK(gateway.server.session_count() == 1);
}

void test_backend_close()
{
    script_backend lobby(LOBBY_SID);
    script_backend item(ITEM_SID);
    test_gateway gateway({&lobby, &item});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, lobby, LOBBY);
    open_tunnel(client, item, ITEM);

    lobby.send(slink::control::close, LOBBY, ctx);
    CHECK(client.read().st == raw_client::status::closed);
    // The other tunnel's backend is told; the one that sent CLOSE is not.
    // 다른 터널의 뒷단은 듣는다. CLOSE를 보낸 뒷단은 듣지 않는다.
    CHECK(is(item.wait_records(2)[1], slink::control::disconnect, ITEM, ctx));
    lobby.expect_no_more(1);
    CHECK(wait_until(
        [&]
        {
            return gateway.server.session_count() == 0;
        },
        ARRIVE));
}

// Records about a tunnel from a backend it is not bound to change nothing, and a backend's KEEPALIVE is ignored.
// 터널이 바인딩되지 않은 뒷단이 보낸 그 터널의 레코드는 아무것도 바꾸지 않고, 뒷단의 KEEPALIVE는 무시한다.
void test_records_from_another_backend()
{
    script_backend lobby(LOBBY_SID);
    script_backend item(ITEM_SID);
    test_gateway gateway({&lobby, &item});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, lobby, LOBBY);

    std::vector<char> batch;
    slink::append_client(batch, slink::control::data, LOBBY, ctx, REPLY);
    slink::append_client(batch, slink::control::disconnect, LOBBY, ctx);
    slink::append_client(batch, slink::control::failed, LOBBY, ctx);
    slink::append_client(batch, slink::control::close, LOBBY, ctx);
    item.send_batch(std::move(batch));
    lobby.send(slink::control::keepalive, LOBBY, ctx);
    client.expect_quiet();

    // The tunnel still works.
    // 터널은 여전히 동작한다.
    lobby.send(slink::control::data, LOBBY, ctx, REPLY);
    CHECK(client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == REPLY);
    lobby.expect_no_more(1);
    item.expect_no_more(0);
}

// CONNECT naming another backend of the tunnel's type moves the tunnel; the old backend's late records are stale.
// 터널 type의 다른 뒷단을 지목한 CONNECT는 터널을 옮긴다. 예전 뒷단의 늦은 레코드는 오래된 것이다.
void test_rebind_other_backend()
{
    const std::uint64_t lobby2_sid = lpn::sid::parse("0.0.11.2").value().value();
    script_backend lobby1(LOBBY_SID);
    script_backend lobby2(lobby2_sid);
    test_gateway gateway({&lobby1, &lobby2});
    raw_client client(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(client, lobby1, LOBBY, LOBBY_SID);

    client.connect(LOBBY, lobby2_sid);
    CHECK(is(lobby1.wait_records(2)[1], slink::control::disconnect, LOBBY, ctx));
    CHECK(is(lobby2.wait_records(1)[0], slink::control::connect, LOBBY, ctx));

    lobby1.send(slink::control::connect, LOBBY, ctx);
    lobby1.send(slink::control::data, LOBBY, ctx, REPLY);
    client.expect_quiet();

    lobby2.send(slink::control::connect, LOBBY, ctx);
    client.expect(lpn::packet_type::connect, LOBBY, lobby2_sid);
    client.data(LOBBY, lobby2_sid, PAYLOAD);
    CHECK(is(lobby2.wait_records(2)[1], slink::control::data, LOBBY, ctx));
    lobby1.expect_no_more(2);
}

// A backend that goes away closes its tunnels: open ones with LPN DISCONNECT, opening ones with LPN FAILED. The
// client's other tunnels stay, and a new tunnel to it fails until it is back.
//
// 사라진 뒷단은 자기 터널을 닫는다. 열린 것은 LPN DISCONNECT, 열리는 중인 것은 LPN FAILED. 클라이언트의 다른 터널은
// 남고, 그 뒷단이 돌아올 때까지 새 터널은 실패한다.
void test_backend_dies()
{
    script_backend lobby(LOBBY_SID);
    script_backend item(ITEM_SID);
    test_gateway gateway({&lobby, &item});
    raw_client open(gateway.server.port());
    raw_client opening(gateway.server.port());
    const std::uint32_t ctx = open_tunnel(open, lobby, LOBBY);
    open_tunnel(open, item, ITEM);
    // The backend does not answer this one.
    // 뒷단은 이것에 답하지 않는다.
    opening.connect(LOBBY, 0);
    CHECK(lobby.wait_records(2)[1].c == slink::control::connect);

    const auto killed = clock_type::now();
    lobby.kill();
    open.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);
    opening.expect(lpn::packet_type::failed, LOBBY, LOBBY_SID);
    // Found by the silence: dead_after plus a ping period and some slack.
    // 조용함으로 찾는다. dead_after에 ping 주기 하나와 약간의 여유.
    CHECK(clock_type::now() - killed < TEST_DEAD + TEST_PING + 1000ms);
    wait_backends_up(gateway, 1);

    open.connect(LOBBY, 0);
    open.expect(lpn::packet_type::failed, LOBBY, 0);
    opening.data(LOBBY, LOBBY_SID, PAYLOAD);
    opening.expect(lpn::packet_type::failed, LOBBY, LOBBY_SID);

    // The item tunnel is still open.
    // item 터널은 아직 열려 있다.
    item.send(slink::control::data, ITEM, ctx, REPLY);
    CHECK(open.expect(lpn::packet_type::data, ITEM, ITEM_SID).payload == REPLY);
    item.expect_no_more(1);
    CHECK(gateway.server.session_count() == 2);
}

// The same sid back on the same endpoint: after on_peer_up the same client connection opens the tunnel again.
// 같은 sid가 같은 endpoint로 돌아온다. on_peer_up 뒤 같은 클라이언트 연결이 터널을 다시 연다.
void test_backend_restart_then_reopen()
{
    script_backend backend(LOBBY_SID);
    test_gateway gateway({&backend});
    raw_client client(gateway.server.port());
    open_tunnel(client, backend, LOBBY);

    backend.kill();
    client.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);
    wait_backends_up(gateway, 0);

    backend.revive();
    // The gateway reconnects with backoff, so allow more than ARRIVE.
    // gateway는 간격을 두고 다시 연결하므로 ARRIVE보다 넉넉히 둔다.
    wait_backends_up(gateway, 1, 3 * ARRIVE);
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);
    client.data(LOBBY, LOBBY_SID, PAYLOAD);
    CHECK(is(backend.wait_records(3)[2], slink::control::data, LOBBY, ctx));
    backend.send(slink::control::data, LOBBY, ctx, REPLY);
    CHECK(client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == REPLY);
}

// A batch a shard queued or handed over before it heard that a backend went down never reaches that backend's next
// connection: there it would make sessions for tunnels the gateway has already closed. The test thread runs the
// shard's io_context itself, so it decides when the posted down and up are handled.
//
// 샤드가 뒷단이 내려갔다는 것을 듣기 전에 쌓거나 넘긴 묶음은 그 뒷단의 다음 연결에 닿지 않는다. 닿으면 gateway가
// 이미 닫은 터널의 세션이 거기 생긴다. 테스트 스레드가 샤드의 io_context를 직접 돌리므로, post된 down과 up을 언제
// 처리할지 테스트가 정한다.
void test_stale_batch_after_reconnect()
{
    script_backend backend(LOBBY_SID);
    std::atomic<std::size_t> live{0};
    gateway_shard shard(live, 0, {backend.peer()});
    gateway_link link({&shard});
    link_options o = test_gateway::options({&backend}, 1).link;
    o.self = lpn::sid::from_value(GATEWAY_SID);
    link_hub hub(o, link);
    hub.init_instance();
    shard.set_sender(hub.make_sender());
    hub.start();
    // Runs what was posted to the shard.
    // 샤드에 post된 것을 실행한다.
    auto run_shard = [&]
    {
        shard.io().restart();
        shard.io().poll();
    };
    CHECK(wait_until(
        [&]
        {
            run_shard();
            return shard.backends().alive(LOBBY_SID);
        },
        ARRIVE));

    // The backend restarts. The link sees it go and come back; the shard has handled neither yet.
    // 뒷단이 재시작한다. link는 그것이 사라졌다 돌아오는 것을 본다. 샤드는 아직 어느 것도 처리하지 않았다.
    backend.kill();
    CHECK(wait_until(
        [&]
        {
            return link.backends_up() == 0;
        },
        ARRIVE));
    backend.revive();
    CHECK(wait_until(
        [&]
        {
            return link.backends_up() == 1;
        },
        3 * ARRIVE));

    // Still the old connection's view: a CONNECT and a DATA large enough to be handed over at once, then a CONNECT
    // left in the shard's batch.
    //
    // 아직 옛 연결의 시각이다. CONNECT와 바로 넘겨질 만큼 큰 DATA, 그다음 샤드의 묶음에 남는 CONNECT.
    const std::vector<char> big(slink::MAX_BATCH_BYTES, 'x');
    shard.to_backend(LOBBY_SID, slink::control::connect, LOBBY, 1);
    shard.to_backend(LOBBY_SID, slink::control::data, LOBBY, 1, big);
    shard.to_backend(LOBBY_SID, slink::control::connect, LOBBY, 2);
    // The down, the up, then the flush.
    // down, up, 그다음 flush.
    run_shard();
    CHECK(shard.backends().alive(LOBBY_SID));
    backend.expect_no_more(0);

    // A record from the new connection's view arrives.
    // 새 연결의 시각에서 나온 레코드는 도착한다.
    shard.to_backend(LOBBY_SID, slink::control::connect, LOBBY, 3);
    run_shard();
    CHECK(is(backend.wait_records(1)[0], slink::control::connect, LOBBY, 3));

    hub.exit_instance();
}

void test_anycast_round_robin()
{
    const std::uint64_t lobby2_sid = lpn::sid::parse("0.0.11.2").value().value();
    script_backend lobby1(LOBBY_SID);
    script_backend lobby2(lobby2_sid);
    test_gateway gateway({&lobby1, &lobby2});

    // Four anycast opens, one at a time, go two to each.
    // anycast 열기 넷은 하나씩 차례로 각각 둘씩 간다.
    std::vector<std::unique_ptr<raw_client>> clients;
    for (std::size_t i = 0; i < 4; ++i)
    {
        clients.push_back(std::make_unique<raw_client>(gateway.server.port()));
        clients.back()->connect(LOBBY, 0);
        CHECK(wait_until(
            [&]
            {
                return lobby1.handler.count() + lobby2.handler.count() == i + 1;
            },
            ARRIVE));
    }
    CHECK(lobby1.handler.count() == 2 && lobby2.handler.count() == 2);

    // With one of them gone, new opens go to the other only.
    // 하나가 사라지면 새 열기는 남은 하나로만 간다.
    lobby2.kill();
    wait_backends_up(gateway, 1);
    for (std::size_t i = 0; i < 2; ++i)
    {
        clients.push_back(std::make_unique<raw_client>(gateway.server.port()));
        clients.back()->connect(LOBBY, 0);
        CHECK(lobby1.wait_records(3 + i).back().c == slink::control::connect);
    }
    lobby1.expect_no_more(4);
}

// ---- gateway_app ----

// The arguments as the argv of main().
// 인자를 main()의 argv 꼴로 담는다.
struct arguments
{
    explicit arguments(std::vector<std::string> given)
        : text(std::move(given))
    {
        for (std::string& s : text)
        {
            argv.push_back(s.data());
        }
    }

    int argc() const
    {
        return static_cast<int>(argv.size());
    }

    std::vector<std::string> text;
    std::vector<char*> argv;
};

// A config file in the temp folder, removed at the end of the scope.
// 임시 폴더의 설정 파일. scope가 끝나면 지운다.
struct temp_config
{
    explicit temp_config(const std::string& json)
        : path(std::filesystem::temp_directory_path() /
               ("gateway_test_" + std::to_string(clock_type::now().time_since_epoch().count()) + ".json"))
    {
        std::ofstream(path, std::ios::binary) << json;
    }

    ~temp_config()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    std::string utf8() const
    {
        const std::u8string s = path.u8string();
        return {s.begin(), s.end()};
    }

    std::filesystem::path path;
};

// The message of the config_error that loading `json` throws; empty when it loads.
// `json`을 읽을 때 던지는 config_error의 메시지. 읽히면 빈 문자열.
std::string config_problems(const std::string& json)
{
    const temp_config file(json);
    arguments args({"gateway_test", "--config", file.utf8()});
    try
    {
        load_gateway_config(args.argc(), args.argv.data());
        return {};
    }
    catch (const config_error& e)
    {
        return e.what();
    }
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

void test_app_config()
{
    const temp_config file(R"({"listen": {"port": 19100, "threads": 2, "backlog": 64, "max_sessions": 50},
        "session_timeout_ms": 7000, "link": {"ping_interval_ms": 200, "dead_after_ms": 900},
        "backends": [{"sid": "0.0.11.1", "endpoint": "tcp://127.0.0.1:19101"}]})");
    arguments args({"gateway_test", "--ip", "127.0.0.1", "--sid", "0.0.2.7", "--config", file.utf8()});
    const gateway_app_config c = load_gateway_config(args.argc(), args.argv.data());
    CHECK(c.server.ip == "127.0.0.1" && c.server.port == 19100 && c.server.threads == 2);
    CHECK(c.server.backlog == 64 && c.server.max_sessions == 50 && c.server.session_timeout == 7000ms);
    CHECK(c.server.sid.to_string() == "0.0.2.7");
    CHECK(c.server.link.ping_interval == 200ms && c.server.link.dead_after == 900ms);
    CHECK(c.server.link.peers.size() == 1 && c.server.link.peers[0].sid.value() == LOBBY_SID);
    CHECK(c.server.link.peers[0].endpoint == "tcp://127.0.0.1:19101");

    // Every problem is reported at once.
    // 문제는 모두 한 번에 알린다.
    const std::string problems = config_problems(R"({"listen": {"port": 70000, "threads": 257, "backlog": -1},
        "backends": [{"sid": "0.0.11.1", "endpoint": "tcp://127.0.0.1:1"},
                     {"sid": "0.0.11.1", "endpoint": "tcp://127.0.0.1:2"},
                     {"sid": "lobby", "endpoint": "tcp://127.0.0.1:3"},
                     {"sid": "0.0.11.0", "endpoint": "127.0.0.1:4"},
                     {"sid": "0.0.11.2", "endpoint": "tcp://127.0.0.1:0"}]})");
    CHECK(contains(problems, "listen.port") && contains(problems, "listen.threads"));
    CHECK(contains(problems, "listen.backlog"));
    CHECK(contains(problems, "backends[1].sid: 0.0.11.1 is listed twice"));
    CHECK(contains(problems, "backends[2].sid") && contains(problems, "backends[3].sid"));
    CHECK(contains(problems, "backends[3].endpoint") && contains(problems, "backends[4].endpoint"));
    CHECK(!contains(problems, "backends[0]"));

    CHECK(contains(config_problems("{}"), "backends"));
    CHECK(contains(config_problems(R"({"unknown_key": 1})"), "unknown_key"));
}

// main() returns 1 when pre_init_instance fails.
// pre_init_instance가 실패하면 main()은 1을 반환한다.
void test_app_bad_config_exit_code()
{
    gateway_app app;
    arguments args({"gateway_test", "--config", "no_such_gateway_config.json"});
    CHECK(!app.pre_init_instance(args.argc(), args.argv.data()));
    app.exit_instance();
}

// A gateway that cannot have its listen port must not reach a backend. A second instance with the same sid would
// take the running one's route at the backend with the ZeroMQ handshake alone, before any connection notice.
//
// listen 포트를 가질 수 없는 gateway는 뒷단에 닿으면 안 된다. sid가 같은 두 번째 인스턴스는 연결 알림이 가기 전에
// ZeroMQ 핸드셰이크만으로 뒷단에서 돌고 있는 것의 route를 빼앗는다.
void test_app_port_in_use_leaves_backends_alone()
{
    script_backend backend(LOBBY_SID);
    test_gateway running({&backend});
    raw_client client(running.server.port());
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);

    // No reuse_address, so the bind fails on every OS.
    // reuse_address를 켜지 않는다. 그래서 모든 OS에서 bind가 실패한다.
    asio::io_context io;
    asio::ip::tcp::acceptor taken(io);
    taken.open(asio::ip::tcp::v4());
    taken.bind({asio::ip::make_address("127.0.0.1"), 0});
    taken.listen();
    // A second backend endpoint that only sees whether anything connects.
    // 무언가 연결하는지만 보는 두 번째 뒷단 endpoint.
    asio::ip::tcp::acceptor watched(io, {asio::ip::make_address("127.0.0.1"), 0});
    bool reached = false;
    watched.async_accept(
        [&](const std::error_code& ec, asio::ip::tcp::socket)
        {
            reached = !ec;
        });

    // The running gateway's sid.
    // 돌고 있는 gateway의 sid.
    gateway_app_config config;
    config.log.log_level = nslog::level::off;
    config.log.console = false;
    config.server = test_gateway::options({&backend}, 1);
    config.server.port = taken.local_endpoint().port();
    config.server.link.peers.push_back(
        {lpn::sid::from_value(ITEM_SID), "tcp://127.0.0.1:" + std::to_string(watched.local_endpoint().port())});
    gateway_app second;
    CHECK(second.pre_init_instance(config));
    // main() returns 2 for this.
    // main()은 이 경우 2를 반환한다.
    CHECK(!second.init_instance());
    // And the reason is the bind. Windows reports a port held by another socket as access_denied.
    // 그리고 그 이유는 bind다. Windows는 다른 소켓이 쥔 포트를 access_denied로 알린다.
    std::error_code reason;
    try
    {
        gateway_server same(config.server);
        same.init_instance();
    }
    catch (const std::system_error& e)
    {
        reason = e.code();
    }
    CHECK(reason == asio::error::address_in_use || reason == asio::error::access_denied);

    // Checked while the second still holds what init_instance() made.
    // 두 번째가 init_instance()가 만든 것을 아직 쥐고 있는 동안 확인한다.
    io.run_for(2 * TEST_PING);
    client.data(LOBBY, LOBBY_SID, PAYLOAD);
    CHECK(is(backend.wait_records(2)[1], slink::control::data, LOBBY, ctx));
    backend.send(slink::control::data, LOBBY, ctx, REPLY);
    CHECK(client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == REPLY);
    CHECK(!reached);
    second.exit_instance();
}

// A second gateway cannot bind the port a running one holds, on any OS, and the running one keeps serving. Both
// acceptors are set up by gateway_server itself.
//
// 두 번째 gateway는 돌고 있는 gateway가 쥔 포트에 어떤 OS에서도 bind할 수 없고, 돌고 있던 것은 계속 서비스한다.
// 두 acceptor 모두 gateway_server가 직접 설정한다.
void test_second_gateway_cannot_take_port()
{
    script_backend backend(LOBBY_SID);
    test_gateway running({&backend});

    gateway_options options = test_gateway::options({&backend}, 1);
    options.port = running.server.port();
    std::error_code reason;
    try
    {
        gateway_server second(options);
        second.init_instance();
    }
    catch (const std::system_error& e)
    {
        reason = e.code();
    }
    CHECK(reason == asio::error::address_in_use || reason == asio::error::access_denied);

    raw_client client(running.server.port());
    const std::uint32_t ctx = open_tunnel(client, backend, LOBBY);
    CHECK(ctx != 0);
}

// init_instance() holds the port and connects to no backend; start() connects.
// init_instance()는 포트를 쥐고 어떤 뒷단에도 연결하지 않는다. 연결은 start()가 한다.
void test_init_does_not_connect()
{
    asio::io_context io;
    asio::ip::tcp::acceptor watched(io, {asio::ip::make_address("127.0.0.1"), 0});
    bool reached = false;
    watched.async_accept(
        [&](const std::error_code& ec, asio::ip::tcp::socket)
        {
            reached = !ec;
        });

    gateway_options options = test_gateway::options({}, 1);
    options.link.peers.push_back(
        {lpn::sid::from_value(LOBBY_SID), "tcp://127.0.0.1:" + std::to_string(watched.local_endpoint().port())});
    gateway_server server(options);
    server.init_instance();
    io.run_for(2 * TEST_PING);
    CHECK(!reached);
    server.start();
    io.restart();
    io.run_for(2 * TEST_PING);
    CHECK(reached);
    server.stop();
    server.exit_instance();
}

// A start() that fails after the link started leaves no connection to a backend.
// link가 시작한 뒤에 실패한 start()는 뒷단으로의 연결을 남기지 않는다.
void test_failed_start_leaves_no_connection()
{
    asio::io_context io;
    asio::ip::tcp::acceptor watched(io, {asio::ip::make_address("127.0.0.1"), 0});
    asio::ip::tcp::socket accepted(io);
    char buffer[256];
    bool connected = false;
    bool closed = false;
    std::function<void()> read = [&]
    {
        accepted.async_read_some(asio::buffer(buffer),
                                 [&](const std::error_code& ec, std::size_t)
                                 {
                                     if (ec)
                                     {
                                         closed = true;
                                         return;
                                     }
                                     read();
                                 });
    };
    watched.async_accept(accepted,
                         [&](const std::error_code& ec)
                         {
                             if (!ec)
                             {
                                 connected = true;
                                 read();
                             }
                         });

    gateway_options options = test_gateway::options({}, 2);
    options.link.peers.push_back(
        {lpn::sid::from_value(LOBBY_SID), "tcp://127.0.0.1:" + std::to_string(watched.local_endpoint().port())});
    // Fails once the backend has the connection, so there is one to close.
    // 뒷단이 연결을 받은 뒤에 실패한다. 그래서 닫을 연결이 있다.
    options.fail_start_for_test = [&]
    {
        io.run_for(2 * TEST_PING);
        throw std::runtime_error("injected");
    };
    gateway_server server(options);
    server.init_instance();
    bool failed = false;
    try
    {
        server.start();
    }
    catch (const std::runtime_error&)
    {
        failed = true;
    }
    CHECK(failed && connected);
    // Before exit_instance(): what is closed was closed by the failed start().
    // exit_instance() 전이다. 닫힌 것은 실패한 start()가 닫은 것이다.
    io.restart();
    io.run_for(2 * TEST_PING);
    CHECK(closed);
    server.exit_instance();
}

// The app's stop() hands every DISCONNECT to the link before the link closes: the backend has all of them before it
// sees the gateway go.
//
// app의 stop()은 link가 닫히기 전에 모든 DISCONNECT를 link에 넘긴다. 뒷단은 gateway가 사라진 것을 보기 전에
// 전부 받는다.
void test_app_stop_sends_disconnects()
{
    script_backend backend(LOBBY_SID);
    gateway_app_config config;
    config.log.log_level = nslog::level::off;
    config.log.console = false;
    config.server = test_gateway::options({&backend}, 2);
    gateway_app app;
    CHECK(app.pre_init_instance(config));
    CHECK(app.init_instance());
    CHECK(app.start());
    CHECK(wait_until(
        [&]
        {
            return app.server()->backends_up() == 1 && backend.handler.up();
        },
        ARRIVE));

    std::vector<std::unique_ptr<raw_client>> clients;
    std::set<std::uint32_t> open;
    for (int i = 0; i < 3; ++i)
    {
        clients.push_back(std::make_unique<raw_client>(app.server()->port()));
        open.insert(open_tunnel(*clients.back(), backend, LOBBY));
    }

    app.stop();
    app.exit_instance();
    CHECK(wait_until(
        [&]
        {
            return !backend.handler.up();
        },
        ARRIVE));
    CHECK(backend.handler.records_at_down() == 6);
    const std::vector<record_seen> seen = backend.wait_records(6);
    std::set<std::uint32_t> closed;
    for (std::size_t i = 3; i < 6; ++i)
    {
        CHECK(seen[i].c == slink::control::disconnect && seen[i].tunnel == LOBBY);
        closed.insert(seen[i].ctx);
    }
    CHECK(closed == open);
    for (auto& c : clients)
    {
        CHECK(c->read().st == raw_client::status::closed);
    }
}

// echo_service as EchoServer runs it, with a record of the sessions it sees open and close (on its shard thread).
// EchoServer가 돌리는 그대로의 echo_service. 보는 세션의 열림과 닫힘을 기록한다(그 샤드 스레드에서).
class watched_echo : public shard_service
{
public:
    std::unique_ptr<service_session> on_open(backend_shard& shard, const session_key& k) override
    {
        {
            const std::scoped_lock lock(mutex_);
            opened_.push_back(k.ctx);
        }
        return echo_.on_open(shard, k);
    }

    void on_data(backend_shard& shard, const session_key& k, service_session* s, std::span<const char> payload) override
    {
        echo_.on_data(shard, k, s, payload);
    }

    void on_close(backend_shard& shard, const session_key& k, service_session* s, close_reason why) override
    {
        {
            const std::scoped_lock lock(mutex_);
            closed_.push_back({k.ctx, why});
        }
        echo_.on_close(shard, k, s, why);
    }

    // How many sessions of `ctx` closed for `why`.
    // `ctx`의 세션이 `why`로 몇 번 닫혔는지.
    std::size_t closes(std::uint32_t ctx, close_reason why)
    {
        const std::scoped_lock lock(mutex_);
        return static_cast<std::size_t>(std::count_if(closed_.begin(), closed_.end(),
                                                      [&](const std::pair<std::uint32_t, close_reason>& c)
                                                      {
                                                          return c.first == ctx && c.second == why;
                                                      }));
    }

    std::size_t opens()
    {
        const std::scoped_lock lock(mutex_);
        return opened_.size();
    }

    // The ctx of the last session opened, 0 before one.
    // 마지막으로 열린 세션의 ctx. 그 전에는 0.
    std::uint32_t last_connect()
    {
        const std::scoped_lock lock(mutex_);
        return opened_.empty() ? 0 : opened_.back();
    }

private:
    echo_service echo_{echo_mode::echo, 100};
    std::mutex mutex_;
    std::vector<std::uint32_t> opened_;
    std::vector<std::pair<std::uint32_t, close_reason>> closed_;
};

// The gateway against the real backend code: backend_app, as EchoServer runs it, with echo_service and a 300 ms
// session timeout from its file. The cases are the ones only the two together can show:
// - the timeout in the file reaches the shards;
// - anycast CONNECT and DATA echo;
// - client heartbeats every 100 ms keep the backend session through KEEPALIVE for more than three timeouts;
// - silence ends it at the backend (on_close(timeout)), and the client gets LPN DISCONNECT;
// - a client's LPN DISCONNECT, and a client closing its socket, reach the backend as a DISCONNECT record
//   (on_close(disconnect)): the backend always knows the client's connection is gone.
//
// 실제 뒷단 코드를 상대로 한 gateway: EchoServer가 돌리는 그대로의 backend_app, echo_service, 파일에서 온 300 ms
// 세션 timeout. 둘이 함께여야 보이는 경우들이다:
// - 파일의 timeout이 샤드에 닿는다;
// - 애니캐스트 CONNECT와 DATA echo;
// - 100 ms마다의 클라이언트 하트비트가 KEEPALIVE로 뒷단 세션을 timeout의 세 배 넘게 살려 둔다;
// - 조용함이 뒷단에서 세션을 끝내고(on_close(timeout)), 클라이언트는 LPN DISCONNECT를 받는다;
// - 클라이언트의 LPN DISCONNECT와 소켓을 닫는 것이 뒷단에 DISCONNECT 레코드로 닿는다(on_close(disconnect)).
//   뒷단은 클라이언트의 연결이 사라진 것을 언제나 안다.
void test_real_backend()
{
    // bind_port has no ephemeral 0, so take a free port first.
    // bind_port에는 임시 포트 0이 없으므로 먼저 빈 포트를 얻는다.
    std::uint16_t port = 0;
    {
        asio::io_context io;
        const asio::ip::tcp::acceptor probe(io, {asio::ip::make_address("127.0.0.1"), 0});
        port = probe.local_endpoint().port();
    }
    backend_file file;
    file.bind_port = port;
    file.session_timeout_ms = 300;
    file.link.set_ping_interval_ms(static_cast<std::int32_t>(TEST_PING.count()));
    file.link.set_dead_after_ms(static_cast<std::int32_t>(TEST_DEAD.count()));
    file.log.set_level(verbose_log ? "debug" : "off");
    file.log.set_console(verbose_log);
    std::chrono::milliseconds timeout_given{0};
    watched_echo* service = nullptr;
    backend_app backend(
        "gateway_test",
        [&](const std::string&)
        {
            return file;
        },
        [&](std::size_t, const backend_config& c)
        {
            timeout_given = c.session_timeout;
            auto made = std::make_unique<watched_echo>();
            service = made.get();
            return made;
        });
    arguments args({"gateway_test", "--ip", "127.0.0.1", "--sid", "0.0.11.1", "--config", "unused"});
    CHECK(backend.pre_init_instance(args.argc(), args.argv.data()));
    CHECK(backend.init_instance());
    CHECK(timeout_given == 300ms);
    CHECK(service != nullptr);
    CHECK(backend.server() != nullptr && backend.server()->shard_count() == 1);
    CHECK(backend.start());

    {
        gateway_options o = test_gateway::options({}, 1);
        o.link.peers.push_back({lpn::sid::from_value(LOBBY_SID), "tcp://127.0.0.1:" + std::to_string(port)});
        gateway_server server(o);
        server.init_instance();
        server.start();
        CHECK(wait_until(
            [&]
            {
                return server.backends_up() == 1;
            },
            ARRIVE));

        raw_client client(server.port());
        client.connect(LOBBY, 0);
        client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
        const std::uint32_t ctx = service->last_connect();
        CHECK(ctx != 0);
        client.data(LOBBY, LOBBY_SID, PAYLOAD);
        CHECK(client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == PAYLOAD);

        // Heartbeats for more than three timeouts. Each one is a KEEPALIVE at the backend, so the session stays the
        // one that opened.
        //
        // timeout의 세 배 넘게 하트비트를 보낸다. 하나하나가 뒷단에서 KEEPALIVE다. 그래서 세션은 처음 열린 그대로다.
        for (int i = 0; i < 10; ++i)
        {
            std::this_thread::sleep_for(TEST_PING);
            client.heartbeat();
            client.expect_heartbeat_reply();
        }
        client.data(LOBBY, LOBBY_SID, PAYLOAD);
        CHECK(client.expect(lpn::packet_type::data, LOBBY, LOBBY_SID).payload == PAYLOAD);
        CHECK(service->opens() == 1);
        CHECK(service->closes(ctx, close_reason::timeout) == 0);

        // The DATA was the session's last record, so the timeout counts from about now.
        // DATA가 세션의 마지막 레코드였으므로 timeout은 대략 지금부터 센다.
        const auto silent_from = clock_type::now();
        client.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);
        CHECK(clock_type::now() - silent_from >= 200ms);
        CHECK(service->closes(ctx, close_reason::timeout) == 1);
        // The backend ended the session by timeout, not by a DISCONNECT from the gateway. That the gateway sends no
        // DISCONNECT record for a tunnel the backend closed is checked on the wire by test_backend_disconnect.
        //
        // 뒷단은 gateway의 DISCONNECT가 아니라 timeout으로 세션을 끝냈다. 뒷단이 닫은 터널에 gateway가 DISCONNECT
        // 레코드를 보내지 않는다는 것은 test_backend_disconnect가 와이어에서 확인한다.
        CHECK(service->closes(ctx, close_reason::disconnect) == 0);

        // The client ends the tunnel: the backend hears it, and the gateway confirms it to the client.
        // 클라이언트가 터널을 끝낸다. 뒷단은 그것을 듣고, gateway는 클라이언트에게 그것을 확인해 준다.
        client.connect(LOBBY, 0);
        client.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
        CHECK(service->last_connect() == ctx);
        CHECK(service->opens() == 2);
        client.disconnect(LOBBY, LOBBY_SID);
        CHECK(wait_until(
            [&]
            {
                return service->closes(ctx, close_reason::disconnect) == 1;
            },
            ARRIVE));
        client.expect(lpn::packet_type::disconnect, LOBBY, LOBBY_SID);
        client.expect_quiet();
        // Still one close of each kind, and no other session.
        // 닫힘은 여전히 종류마다 하나이고, 다른 세션은 없다.
        CHECK(service->closes(ctx, close_reason::disconnect) == 1);
        CHECK(service->closes(ctx, close_reason::timeout) == 1);
        CHECK(service->opens() == 2);

        // A second client closes its socket with the tunnel open: the backend hears that too.
        // 두 번째 클라이언트가 터널이 열린 채 소켓을 닫는다. 뒷단은 그것도 듣는다.
        raw_client other(server.port());
        other.connect(LOBBY, 0);
        other.expect(lpn::packet_type::connect, LOBBY, LOBBY_SID);
        const std::uint32_t other_ctx = service->last_connect();
        CHECK(other_ctx != ctx);
        other.close();
        CHECK(wait_until(
            [&]
            {
                return service->closes(other_ctx, close_reason::disconnect) == 1;
            },
            ARRIVE));

        server.stop();
        server.exit_instance();
    }
    backend.stop();
    backend.exit_instance();
}

} // namespace

int main(int argc, char* argv[])
{
    test_support::init();
    const bool verbose = argc > 1 && std::strcmp(argv[1], "--verbose") == 0;
    verbose_log = verbose;
    if (verbose)
    {
        nslog::configuration log;
        log.log_level = nslog::level::debug;
        log.module_name = "gateway_test";
        CHECK(server_log.start(log));
    }

    test_backend_table();
    test_options();
    test_connect_then_data();
    test_first_data_opens_tunnel();
    test_client_disconnect_tunnel();
    test_client_close_sends_disconnects();
    test_no_backend_fails();
    test_short_payload_closes();
    test_gateway_several_frames_one_segment();
    test_gateway_close_mid_read();
    test_gateway_shard_counters();
    test_gateway_partial_frame_does_not_refresh_timeout();
    test_multicast_across_shards();
    test_stale_ctx_is_ignored();
    test_rebind_same_backend();
    test_stop_sends_disconnects();
    test_heartbeat_sends_keepalive();
    test_backend_disconnect();
    test_backend_failed();
    test_backend_close();
    test_records_from_another_backend();
    test_rebind_other_backend();
    test_backend_dies();
    test_backend_restart_then_reopen();
    test_stale_batch_after_reconnect();
    test_anycast_round_robin();
    test_init_does_not_connect();
    test_failed_start_leaves_no_connection();
    test_app_config();
    test_app_bad_config_exit_code();
    test_second_gateway_cannot_take_port();
    // Last: the app starts and stops the logger itself.
    // 마지막에 둔다. app이 로거를 직접 시작하고 멈춘다.
    test_app_port_in_use_leaves_backends_alone();
    test_app_stop_sends_disconnects();
    test_real_backend();

    if (verbose)
    {
        server_log.stop();
    }
    std::cout << "gateway_test OK\n";
    return 0;
}
