#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <asio.hpp>

#include "wirecore/common/server_define.h"
#include "wirecore/gateway/gateway_link.h"
#include "wirecore/gateway/gateway_session.h"
#include "wirecore/gateway/gateway_shard.h"
#include "wirecore/link/link_hub.h"
#include "wirecore/lpn/sid.h"
#include "wirecore/lpn/wire.h"

namespace wirecore
{

struct gateway_options
{
    // address to listen on for clients; 0.0.0.0 = every interface
    // 클라이언트를 listen할 주소. 0.0.0.0 = 모든 인터페이스
    std::string ip = "0.0.0.0";
    // 0 picks an ephemeral port (see gateway_server::port())
    // 0은 임시 포트를 고른다 (gateway_server::port() 참고)
    std::uint16_t port = LISTEN_PORT;
    // shards, one thread each: 0 means 1, more than gateway_shard::MAX_SHARDS (256) is rejected
    // 샤드 수, 샤드마다 스레드 하나: 0은 1이고, gateway_shard::MAX_SHARDS(256)보다 크면 거부한다
    unsigned threads = 1;
    // listen queue length. init_instance() throws when it is above the OS limit (see os_limits.h).
    // listen 큐 길이. OS 한도보다 크면 init_instance()가 throw한다 (os_limits.h 참고).
    int backlog = 1024;
    // Most sessions at once; a connection above it is closed right after accept. init_instance()
    // throws when the open-files limit (`ulimit -n`) cannot hold this many plus a small reserve.
    //
    // 동시 세션 최대 수. 이를 넘는 연결은 accept 직후 닫는다. 열린 파일 수 한도(`ulimit -n`)가 이만큼에
    // 약간의 여유를 더한 수를 담지 못하면 init_instance()가 throw한다.
    unsigned max_sessions = 1000;
    // This gateway's own sid. It is also the link's own sid (the DEALER's routing id).
    // 이 gateway 자신의 sid. link 자신의 sid(DEALER의 routing id)이기도 하다.
    lpn::sid sid{0, 0, static_cast<std::uint16_t>(lpn::tunnel::gws), 1};
    std::chrono::milliseconds session_timeout = lpn::SESSION_TIMEOUT;
    // The backends (`peers`) and the link timing. `self` and `role` are set from `sid` and dealer.
    // 뒷단(`peers`)과 link 시간 설정. `self`와 `role`은 `sid`와 dealer로 정한다.
    link_options link;
    // Tests only: start() calls it after the link and the shards started. What it throws fails start().
    // 테스트 전용: link와 샤드가 시작한 뒤 start()가 부른다. 여기서 throw하면 start()가 실패한다.
    std::function<void()> fail_start_for_test;
};

// The gateway: the shards (one io_context and one thread each), the client acceptor, and the server link (one link
// thread, one DEALER per backend). Design: docs/architecture.md, "GatewayLib".
//
// gateway: 샤드(각각 io_context 하나와 스레드 하나), 클라이언트 acceptor, 서버 link(link 스레드 하나, 뒷단마다
// DEALER 하나). 설계: docs/architecture.md, "GatewayLib".
class gateway_server
{
public:
    // Checks the options and makes the shards; opens nothing. Throws std::invalid_argument for more than 256
    // threads, max_sessions above the 16,777,215 slots of a shard, a role other than dealer, or a backend sid whose
    // type is not a tunnel id or whose id is 0.
    //
    // 옵션을 검사하고 샤드를 만든다. 아무것도 열지 않는다. 스레드가 256개를 넘거나, max_sessions가 샤드의 slot
    // 16,777,215개를 넘거나, role이 dealer가 아니거나, 뒷단 sid의 type이 터널 id가 아니거나 id가 0이면
    // std::invalid_argument를 던진다.
    explicit gateway_server(gateway_options o);
    // stop(), then exit_instance()
    // stop()을 하고 exit_instance()를 한다
    ~gateway_server();

    gateway_server(const gateway_server&) = delete;
    gateway_server& operator=(const gateway_server&) = delete;

    // Opens, binds and listens, then makes the link's context and one link_sender per shard. No backend is connected
    // to, and nothing is accepted or read, until start(). Throws on failure; exit_instance() releases what was made.
    //
    // open, bind, listen을 한 뒤 link의 context와 샤드마다 link_sender 하나를 만든다. start()까지 어떤 뒷단에도
    // connect하지 않고, 아무것도 accept하거나 읽지 않는다. 실패하면 throw한다. 만든 것은 exit_instance()가 푼다.
    void init_instance();
    // Connects to the backends and starts the link thread, the shard threads and the accept loop. Returns at once.
    // On failure it stops what it started and throws.
    //
    // 뒷단에 connect하고 link 스레드, 샤드 스레드, accept 루프를 시작한다. 바로 돌아온다. 실패하면 시작한 것을
    // 멈추고 throw한다.
    void start();
    // Blocking; idempotent; safe without start(). Must not be called on a shard thread or the link thread.
    // Order:
    //   1. the acceptor closes (on shard 0);
    //   2. every shard closes its sessions, each of which sends a DISCONNECT record for its opening and open tunnels;
    //   3. every shard hands its batches to its link_sender;
    //   4. the shard threads are joined, and each shard's stats line is logged;
    //   5. link_hub::stop() sends what the shards handed over, joins the link thread and closes the DEALERs.
    // The link is still running in 1-4, so the link thread may still post batches; they find no session.
    //
    // 블로킹이고 멱등이다. start() 없이도 안전하다. 샤드 스레드나 link 스레드에서 부르면 안 된다.
    // 순서:
    //   1. acceptor를 닫는다(샤드 0에서).
    //   2. 모든 샤드가 세션을 닫는다. 각 세션은 열리는 중이거나 열린 터널마다 DISCONNECT 레코드를 보낸다.
    //   3. 모든 샤드가 묶음을 link_sender에 넘긴다.
    //   4. 샤드 스레드를 join하고, 샤드마다 통계 줄을 로그한다.
    //   5. link_hub::stop()이 샤드가 넘긴 것을 보내고, link 스레드를 join하고, DEALER를 닫는다.
    // 1-4 동안 link는 돌고 있으므로 link 스레드가 묶음을 post할 수 있다. 그 묶음은 세션을 찾지 못한다.
    void stop();
    // One entry per shard, in shard order. Only after stop() (or before start()): the shard threads own the counters.
    // 샤드마다 항목 하나, 샤드 순서로. stop() 뒤에만(또는 start() 전에) 부른다. 카운터는 샤드 스레드가 가진다.
    std::vector<gateway_shard_stats> shard_stats() const;
    // Calls stop() first, then closes the link (its sockets and the senders') and the listen socket. Idempotent.
    // Not on a shard thread or the link thread, like stop().
    //
    // 먼저 stop()을 부르고, link(그 소켓과 sender의 소켓)와 listen 소켓을 닫는다. 멱등이다. stop()처럼 샤드
    // 스레드나 link 스레드에서 부르지 않는다.
    void exit_instance();

    // The client port actually bound. Differs from the option only when that was 0 (tests).
    // 실제로 바인딩된 클라이언트 포트. 옵션이 0일 때(테스트)만 그 값과 다르다.
    std::uint16_t port() const;
    // Any thread. Sessions accepted and not yet closed.
    // 어느 스레드에서든. accept되고 아직 닫히지 않은 세션 수.
    std::size_t session_count() const noexcept
    {
        return live_.load(std::memory_order_relaxed);
    }
    // Any thread. Backends whose link is up (gateway_link::backends_up()).
    // 어느 스레드에서든. link가 살아 있는 뒷단 수(gateway_link::backends_up()).
    std::size_t backends_up() const noexcept
    {
        return link_.backends_up();
    }
    const gateway_options& options() const noexcept
    {
        return options_;
    }

private:
    using work_guard = asio::executor_work_guard<asio::io_context::executor_type>;

    static gateway_options checked(gateway_options o);
    static std::vector<gateway_shard*> raw(const std::vector<std::unique_ptr<gateway_shard>>& shards);
    asio::awaitable<void> accept_loop();

    gateway_options options_;
    gateway_context ctx_;
    // declared before shards_, which keep a reference to it
    // shards_가 참조를 쥐므로 그보다 먼저 선언한다
    std::atomic<std::size_t> live_{0};
    // Declared before everything that runs on their io_contexts or posts to them, so they are destroyed last.
    // Shard 0 also runs accept_loop() and the first step of stop(): one thread, so they never touch the acceptor or
    // the retry timer at the same time.
    //
    // 그 io_context 위에서 돌거나 거기로 post하는 모든 것보다 먼저 선언한다. 그래서 가장 나중에 파괴된다.
    // 샤드 0은 accept_loop()와 stop()의 첫 단계도 돌린다. 스레드가 하나라서 acceptor와 재시도 타이머를 동시에
    // 만지는 일이 없다.
    std::vector<std::unique_ptr<gateway_shard>> shards_;
    gateway_link link_;
    link_hub hub_;
    asio::steady_timer accept_retry_;
    asio::ip::tcp::acceptor acceptor_;
    // Keep each shard's io_context running while it has no session. Created by start(); released on shard 0 by
    // stop().
    //
    // 세션이 없는 동안에도 각 샤드의 io_context가 돌게 한다. start()가 만들고 stop()이 샤드 0에서 놓는다.
    std::vector<work_guard> guards_;
    std::vector<std::thread> threads_;
    bool started_ = false;
    bool stopped_ = false;
    // connections closed for exceeding max_sessions; touched only on shard 0
    // max_sessions를 넘어 닫은 연결 수. 샤드 0에서만 만진다
    std::uint64_t rejected_ = 0;
    // round-robin position for the next accepted session; touched only on shard 0
    // 다음에 accept할 세션의 라운드 로빈 위치. 샤드 0에서만 만진다
    std::size_t next_shard_ = 0;
};

} // namespace wirecore
