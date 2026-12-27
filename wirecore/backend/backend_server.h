#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include <asio.hpp>

#include "wirecore/backend/backend_sessions.h"
#include "wirecore/backend/backend_shard.h"
#include "wirecore/backend/shard_service.h"
#include "wirecore/link/link_hub.h"

namespace wirecore
{

struct backend_server_options
{
    // shards, one thread each, 1..256
    // 샤드 수, 샤드마다 스레드 하나, 1..256
    std::size_t threads = 1;
    std::chrono::milliseconds session_timeout{15000};
    shard_hash hash = shard_hash::mixed; // how a session picks its shard / 세션이 샤드를 고르는 방법
    // how long a session stays after DISCONNECT; 0 closes it at once / DISCONNECT 뒤 세션이 남는 시간. 0은 바로 닫는다
    std::chrono::milliseconds linger{0};
};

// What the link thread handed to the shards, counted since the server was constructed.
// link 스레드가 샤드에 넘긴 것. server가 생성된 뒤로 센다.
struct backend_link_stats
{
    std::uint64_t records_in = 0;  // records routed to shards by on_batch / on_batch가 샤드로 나눈 레코드
    std::uint64_t shard_posts = 0; // asio::post of a record batch to a shard / 샤드로 레코드 묶음을 asio::post한 횟수
};

// The shards of a backend: N threads, each with its own io_context, sessions, shard_service and batch per gateway.
// It is also the link_handler of the process's link_hub (role router). The link thread touches no session: it
// splits each gateway batch by the shard of each session key (shard_index), holds the records until the end of the
// wake and then posts one batch per gateway and shard, and posts every up and down of a gateway to every shard.
// Design: docs/architecture.md, "backend".
//
//   construct -> init_instance(hub) -> start -> stop -> link_hub::stop -> log_stats
//
// Call these from one thread, not a shard thread or the link thread. The hub must not call the handler once this
// is destroyed: stop the hub first.
//
// 뒷단의 샤드: 스레드 N개, 각각 자기 io_context, 세션, shard_service, gateway마다의 묶음을 가진다.
// 프로세스의 link_hub(role router)의 link_handler이기도 하다. link 스레드는 세션을 만지지 않는다. gateway 묶음을
// 세션 키의 샤드(shard_index)별로 나누고, 레코드를 깬 것이 끝날 때까지 쥐고 있다가 gateway와 샤드마다 묶음 하나를
// post한다.
// gateway의 up과 down은 모든 샤드에 post한다.
// 설계: docs/architecture.md, "backend".
//
//   생성 -> init_instance(hub) -> start -> stop -> link_hub::stop -> log_stats
//
// 이것들은 스레드 하나에서 부르고, 샤드 스레드나 link 스레드에서는 부르지 않는다. 이것이 파괴된 뒤에 hub가
// handler를 부르면 안 된다. hub를 먼저 멈춘다.
class backend_server : private link_handler
{
public:
    static constexpr std::size_t MAX_SHARDS = 256;

    // Called once per shard, in the constructor, on the constructing thread. Must not return nullptr.
    // 생성자에서 샤드마다 한 번, 생성하는 스레드에서 부른다. nullptr을 반환하면 안 된다.
    using service_factory = std::function<std::unique_ptr<shard_service>(std::size_t shard_index)>;

    // Makes the shards and their services; opens nothing. Throws std::invalid_argument for threads 0 or above
    // MAX_SHARDS, a session_timeout of 0 or less, a negative linger, or a factory that returns nullptr.
    //
    // 샤드와 그 서비스를 만든다. 아무것도 열지 않는다. threads가 0이거나 MAX_SHARDS보다 크거나, session_timeout이 0
    // 이하이거나, linger가 음수이거나, 팩토리가 nullptr을 반환하면 std::invalid_argument를 던진다.
    backend_server(backend_server_options options, service_factory make_service);
    // stop(); the services are destroyed on this thread.
    // stop()을 한다. 서비스는 이 스레드에서 파괴된다.
    ~backend_server() override;

    backend_server(const backend_server&) = delete;
    backend_server& operator=(const backend_server&) = delete;

    // Give this to link_hub's constructor.
    // link_hub의 생성자에 준다.
    link_handler& handler() noexcept
    {
        return *this;
    }
    // After link_hub::init_instance() and before link_hub::start(): one make_sender per shard.
    // link_hub::init_instance() 뒤, link_hub::start() 전에: 샤드마다 make_sender 한 번.
    void init_instance(link_hub& hub);
    // Starts the expiry timers and the shard threads. Before link_hub::start(), so the shards are running when the
    // first gateway comes up. Once; a failure stops what started and throws.
    //
    // 만료 타이머와 샤드 스레드를 시작한다. link_hub::start() 전에 부른다. 그래서 첫 gateway가 올라올 때 샤드가 돌고
    // 있다. 한 번만 부른다. 실패하면 시작한 것을 멈추고 throw한다.
    void start();
    // Blocking. Every shard closes its sessions (on_close(gateway_down)), hands its batches to its sender and stops;
    // then the shard threads are joined. Then call link_hub::stop(), which sends what the shards handed over. The
    // link thread may still post meanwhile; what it posts to a stopped shard never runs and goes with the
    // io_context. Safe without start() and twice.
    //
    // 블로킹. 모든 샤드가 세션을 닫고(on_close(gateway_down)), 묶음을 sender에 넘기고 멈춘다. 그다음 샤드 스레드를
    // join한다. 그 뒤에 link_hub::stop()을 부른다. 그것이 샤드가 넘긴 것을 보낸다. 그 사이에도 link 스레드는 post할
    // 수 있다. 멈춘 샤드에 post한 것은 실행되지 않고 io_context와 함께 사라진다. start() 없이도, 두 번 불러도
    // 안전하다.
    void stop();

    // Both only after link_hub::stop() joined the link thread, which owns link_stats(). log_stats() also needs
    // stop() first: it writes the line of link_stats() and then one line per shard.
    //
    // 둘 다 link_hub::stop()이 link 스레드를 join한 뒤에만 부른다. link_stats()는 그 스레드가 가진다. log_stats()는
    // stop()도 먼저 필요하다. link_stats()의 줄을 쓰고, 이어서 샤드마다 한 줄을 쓴다.
    backend_link_stats link_stats() const;
    void log_stats() const;

    std::size_t shard_count() const noexcept
    {
        return shards_.size();
    }
    backend_shard& shard(std::size_t i)
    {
        return *shards_.at(i);
    }

private:
    using work_guard = asio::executor_work_guard<asio::io_context::executor_type>;

    // Link thread. Up and down first post the records held, so they come after every record of that gateway.
    // link 스레드. up과 down은 쥔 레코드를 먼저 post한다. 그래서 그 gateway의 모든 레코드 뒤에 온다.
    void on_peer_up(std::uint64_t sid, std::uint32_t generation) override;
    void on_peer_down(std::uint64_t sid) override;
    // Client records are held as they are, per gateway and per shard of their key; nothing is posted here. A record
    // with a tunnel id of lpn::TUNNEL_COUNT or more is ignored (warn), one with a control a gateway does not send
    // (FAILED, CLOSE, MULTICAST) too (debug). On link::protocol_error the records before the bad one stay held, then
    // the error goes on to the hub.
    //
    // 클라이언트 레코드는 그대로, gateway마다 그리고 키의 샤드마다 쥔다. 여기서는 아무것도 post하지 않는다. tunnel
    // id가 lpn::TUNNEL_COUNT 이상인 레코드는 무시하고(warn), gateway가 보내지 않는 control(FAILED, CLOSE,
    // MULTICAST)의 레코드도 무시한다(debug). link::protocol_error가 나면 잘못된 레코드 앞의 레코드는 그대로 쥐고,
    // 오류는 hub로 넘긴다.
    void on_batch(std::uint64_t sid, std::span<const char> batch) override;
    // The end of every wake: posts the records held.
    // 깰 때마다 그 끝에: 쥔 레코드를 post한다.
    void on_tick(std::chrono::steady_clock::time_point now) override;

    // One post per (gateway, shard) that holds records, each with its gateway's sid. So a wake makes at most
    // gateways x shards posts, unless an up or down in that wake calls this early.
    //
    // 레코드를 쥔 (gateway, 샤드)마다 post 하나. 각각 자기 gateway의 sid를 단다. 그래서 한 번 깬 동안의 post는
    // 많아야 gateway 수 x 샤드 수다. 단 그 깸에서 up이나 down이 이것을 일찍 부르면 그렇지 않다.
    void post_held();

    // The records of one gateway held since the last post_held, in arrival order per shard.
    // 마지막 post_held 뒤로 쥔 gateway 하나의 레코드. 샤드마다 도착 순서다.
    struct held_records
    {
        std::uint64_t sid = 0;
        std::vector<std::vector<char>> per_shard; // shard index -> records / 샤드 번호 -> 레코드
    };

    std::vector<std::unique_ptr<backend_shard>> shards_;
    std::vector<held_records> held_; // one per gateway, link thread only / gateway마다 하나, link 스레드 전용
    shard_hash hash_;
    backend_link_stats link_stats_; // link thread only while it runs / 도는 동안은 link 스레드 전용
    std::vector<work_guard> guards_;
    std::vector<std::thread> threads_;
    bool started_ = false;
    bool stopped_ = false;
};

} // namespace wirecore
