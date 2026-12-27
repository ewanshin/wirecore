#include "wirecore/gateway/gateway_server.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "wirecore/common/acceptor_options.h"
#include "wirecore/common/error_text.h"
#include "wirecore/common/os_limits.h"
#include "wirecore/logging/server_log.h"

namespace wirecore
{

namespace
{

// pause after a failed accept
// accept가 실패한 뒤 쉬는 시간
constexpr std::chrono::milliseconds ACCEPT_RETRY_DELAY{100};

// Descriptors besides the sessions: 64 for the listen socket, log files, stdio, the link thread and ZeroMQ's own
// (context, PULL, ROUTER), a few spare; 2 per shard (its io_context's reactor and its PUSH socket's mailbox); 3 per
// backend (the DEALER's TCP connection, its mailbox, and the new DEALER a reconnect opens before the old one closes).
//
// 세션 말고 필요한 디스크립터: listen 소켓, 로그 파일, 표준 입출력, link 스레드와 ZeroMQ 자신의 것(context, PULL,
// ROUTER), 약간의 여유에 64개. 샤드마다 2개(io_context의 reactor, PUSH 소켓의 mailbox). 뒷단마다 3개(DEALER의 TCP
// 연결, 그 mailbox, 재연결이 옛 DEALER를 닫기 전에 여는 새 DEALER).
long long fd_reserve(const gateway_options& o)
{
    return 64 + 2 * static_cast<long long>(o.threads) + 3 * static_cast<long long>(o.link.peers.size());
}

} // namespace

gateway_options gateway_server::checked(gateway_options o)
{
    o.threads = std::max(1u, o.threads);
    if (o.threads > gateway_shard::MAX_SHARDS)
    {
        throw std::invalid_argument("threads " + std::to_string(o.threads) + " is above " +
                                    std::to_string(gateway_shard::MAX_SHARDS) + ": a ctx has 8 bits for the shard");
    }
    // Every live session could sit on one shard, which has CTX_SLOT_MASK slots.
    // 살아 있는 모든 세션이 샤드 하나에 있을 수 있고, 샤드에는 slot이 CTX_SLOT_MASK개 있다.
    if (o.max_sessions > gateway_shard::CTX_SLOT_MASK)
    {
        throw std::invalid_argument("max_sessions " + std::to_string(o.max_sessions) + " is above " +
                                    std::to_string(gateway_shard::CTX_SLOT_MASK) + ", the slots of one shard");
    }
    if (o.link.role != link_role::dealer)
    {
        throw std::invalid_argument("a gateway's link role is dealer");
    }
    for (const link_peer& p : o.link.peers)
    {
        if (p.sid.type >= lpn::TUNNEL_COUNT || p.sid.is_anycast())
        {
            throw std::invalid_argument("backend sid " + p.sid.to_string() +
                                        ": its type must be a tunnel id and its id not 0");
        }
    }
    o.link.self = o.sid;
    return o;
}

std::vector<gateway_shard*> gateway_server::raw(const std::vector<std::unique_ptr<gateway_shard>>& shards)
{
    std::vector<gateway_shard*> out;
    out.reserve(shards.size());
    for (const auto& s : shards)
    {
        out.push_back(s.get());
    }
    return out;
}

// Construction makes the shards, the link handler and the hub, but opens nothing: the link is made and the
// socket bound in init_instance(). The shards come first because gateway_link and the hub refer to them.
//
// 생성은 샤드, link handler, hub를 만들 뿐 아무것도 열지 않는다. link를 만들고 소켓을 바인딩하는 것은
// init_instance()다. gateway_link와 hub가 샤드를 참조하므로 샤드가 먼저다.
gateway_server::gateway_server(gateway_options o)
    : options_(checked(std::move(o))),
      ctx_{options_.session_timeout},
      shards_(
          [&]
          {
              std::vector<std::unique_ptr<gateway_shard>> v;
              for (unsigned i = 0; i < options_.threads; ++i)
              {
                  v.push_back(std::make_unique<gateway_shard>(live_, i, options_.link.peers));
              }
              return v;
          }()),
      link_(raw(shards_)),
      hub_(options_.link, link_),
      accept_retry_(shards_[0]->io()),
      acceptor_(shards_[0]->io())
{}

// Destroying a running gateway stops it first, so no thread outlives the io_contexts and sockets it uses.
// Both calls are no-ops if they already happened.
//
// 실행 중인 gateway를 파괴하면 먼저 멈춘다. 그래서 어떤 스레드도 자신이 쓰는 io_context와 소켓보다 오래 살지
// 않는다. 두 호출 모두 이미 일어났다면 아무 일도 하지 않는다.
gateway_server::~gateway_server()
{
    stop();
    exit_instance();
}

// Open, bind, listen: the kernel now completes handshakes and queues the connections in the backlog, but nothing is
// accepted until start(). Then the link's context and senders. No backend is connected to here: start() does that,
// since a backend hands a sid's route to the newest connection, and a gateway that only holds resources must not
// take it.
//
// open, bind, listen. 이제 커널이 핸드셰이크를 끝내고 연결을 backlog에 쌓지만 start()까지 아무것도 accept하지
// 않는다. 그다음 link의 context와 sender. 여기서는 어떤 뒷단에도 connect하지 않는다. 그것은 start()가 한다.
// 뒷단은 sid의 route를 가장 새 연결에 넘기므로, 자원만 쥔 gateway가 그것을 가져가면 안 된다.
void gateway_server::init_instance()
{
    // Refuse to start when the OS would cut the queue below what was asked for: a burst of connects
    // sized for the asked length would then be reset. Where the limit is unknown (Windows) nothing is checked.
    //
    // OS가 큐를 요청한 길이보다 짧게 자르면 시작을 거부한다. 요청한 길이에 맞춘 연결 폭주가 그러면
    // reset된다. 한도를 모르는 환경(Windows)에서는 검사하지 않는다.
    if (const auto limit = os_limits::listen_backlog_limit(); limit && options_.backlog > *limit)
    {
        throw std::runtime_error("backlog " + std::to_string(options_.backlog) + " exceeds the OS limit " +
                                 std::to_string(*limit) + " (" + os_limits::listen_backlog_limit_name() +
                                 "): lower the backlog or raise the OS limit");
    }
    // Same rule for the open-files limit: each session holds a socket, and fd_reserve() counts the rest.
    // Running out later shows up as failing accepts under load.
    //
    // 열린 파일 수 한도에도 같은 규칙이다. 세션마다 소켓 하나를 쥐고, 나머지는 fd_reserve()가 센다. 나중에
    // 모자라면 부하 때 accept 실패로 나타난다.
    if (const auto files = os_limits::open_files_limit();
        files && static_cast<long long>(options_.max_sessions) + fd_reserve(options_) > *files)
    {
        throw std::runtime_error("max_sessions " + std::to_string(options_.max_sessions) + " needs " +
                                 std::to_string(options_.max_sessions + fd_reserve(options_)) +
                                 " open files but the limit is " + std::to_string(*files) +
                                 " (ulimit -n): lower max_sessions or raise the limit");
    }

    const asio::ip::tcp::endpoint ep(asio::ip::make_address(options_.ip), options_.port);
    acceptor_.open(ep.protocol());
    // The bind fails on an address and port in use. On Windows the documentation allows a restart to wait while old
    // connections are still active; not seen on Windows 11 loopback (see acceptor_options.h).
    //
    // 사용 중인 주소와 포트에는 bind가 실패한다. Windows에서는 문서상 옛 연결이 아직 살아 있는 동안 재시작이 기다려야
    // 할 수 있다. Windows 11 loopback에서는 그런 일이 없었다(acceptor_options.h 참고).
    set_listen_options(acceptor_);
    acceptor_.bind(ep);
    // The queue length comes from the options. asio's own default is SOMAXCONN, only 128 on macOS,
    // and a burst of connects that overflows the queue gets reset.
    //
    // 큐 길이는 옵션에서 온다. asio의 기본값은 SOMAXCONN이고 macOS에서는 128뿐이라, 연결이 한꺼번에
    // 몰려 큐가 넘치면 reset된다.
    acceptor_.listen(options_.backlog);
    server_log.info("[gateway] listening on ", options_.ip, ":", port(), ", not accepting yet");

    hub_.init_instance();
    for (auto& shard : shards_)
    {
        shard->set_sender(hub_.make_sender());
    }
}

// The link first: it connects to the backends, so they come up while the shards start, and if it fails nothing else
// has started. Then one thread per shard, each running only its shard's io_context, so a session's handlers never run
// concurrently and no strand is needed; the accept loop runs on shard 0. A failure after the link started stops what
// started, so no connection to a backend stays.
//
// link가 먼저다. 뒷단으로 connect하므로 샤드가 시작하는 동안 뒷단이 올라오고, 실패하면 아직 아무것도 시작하지
// 않은 상태다. 그다음 샤드마다 스레드 하나, 각자 자기 샤드의 io_context만 돌린다. 그래서 세션의 핸들러는 동시에
// 실행되지 않고 strand가 필요 없다. accept 루프는 샤드 0에서 돈다. link가 시작한 뒤의 실패는 시작한 것을 멈춰,
// 뒷단으로의 연결이 남지 않게 한다.
void gateway_server::start()
{
    if (!acceptor_.is_open())
    {
        throw std::logic_error("gateway_server::start() before init_instance()");
    }
    if (started_)
    {
        return;
    }
    hub_.start();
    started_ = true;
    try
    {
        asio::co_spawn(shards_[0]->executor(), accept_loop(), asio::detached);
        for (auto& shard : shards_)
        {
            guards_.emplace_back(shard->executor());
        }
        for (auto& shard : shards_)
        {
            threads_.emplace_back(
                [&io = shard->io()]
                {
                    io.run();
                });
        }
        if (options_.fail_start_for_test)
        {
            options_.fail_start_for_test();
        }
    }
    catch (...)
    {
        stop();
        throw;
    }

    server_log.info("[gateway] start: ip=", options_.ip, " port=", port(), " threads=", options_.threads,
                    " sid=", options_.sid.to_string(), " backends=", options_.link.peers.size(),
                    " timeout=", options_.session_timeout.count(), "ms");
}

// Step 1 runs in one handler on shard 0, which then posts steps 2-3 (close_all_local()) to every shard. The handler
// cannot run in the middle of accept_loop(), and each shard's close_all_local() is posted behind any session add()
// that accept_loop() already posted there, so no accepted session is missed. The guards go in the same handler:
// each shard's io_context still holds the posted close, so it runs out of work only after it.
//
// 1단계는 샤드 0의 핸들러 하나에서 돌고, 그 핸들러가 2-3단계(close_all_local())를 모든 샤드에 post한다. 그
// 핸들러는 accept_loop() 중간에 끼어들 수 없고, 각 샤드의 close_all_local()은 accept_loop()가 이미 그 샤드에
// post한 세션 add() 뒤에 post된다. 그래서 accept된 세션을 빠뜨리지 않는다. guard도 같은 핸들러에서 놓는다. 각
// 샤드의 io_context에는 post된 close가 아직 있으므로 그 뒤에야 할 일이 없어진다.
void gateway_server::stop()
{
    if (!started_ || stopped_)
    {
        return;
    }
    stopped_ = true;

    asio::post(shards_[0]->executor(),
               [this]
               {
                   std::error_code ec;
                   acceptor_.close(ec);
                   accept_retry_.cancel();
                   for (auto& shard : shards_)
                   {
                       asio::post(shard->executor(),
                                  [&target = *shard]
                                  {
                                      target.close_all_local();
                                  });
                   }
                   guards_.clear();
               });
    for (auto& t : threads_)
    {
        if (t.joinable())
        {
            t.join();
        }
    }
    threads_.clear();
    // The shard threads are joined, so their counters can be read.
    // 샤드 스레드를 join했으므로 그 카운터를 읽을 수 있다.
    for (const auto& shard : shards_)
    {
        const gateway_shard_stats s = shard->stats();
        server_log.info("[gateway] shard ", shard->index(), " stats reads=", s.reads, " frames_in=", s.frames_in,
                        " writes=", s.writes, " frames_out=", s.frames_out);
    }
    hub_.stop();
    server_log.info("[gateway] stopped");
}

std::vector<gateway_shard_stats> gateway_server::shard_stats() const
{
    std::vector<gateway_shard_stats> out;
    out.reserve(shards_.size());
    for (const auto& shard : shards_)
    {
        out.push_back(shard->stats());
    }
    return out;
}

// Calls stop() first (it does nothing if stop() already ran or start() never did), so no shard thread is alive when
// it releases, in the reverse of init_instance(): the link (the senders are not used again, since the shard threads
// are gone), then the listen socket.
//
// 먼저 stop()을 부른다(stop()이 이미 돌았거나 start()가 없었으면 아무것도 하지 않는다). 그래서 풀 때 살아 있는
// 샤드 스레드가 없다. init_instance()의 역순으로 푼다. link(샤드 스레드가 없으므로 sender는 다시 쓰이지 않는다),
// 그다음 listen 소켓.
void gateway_server::exit_instance()
{
    stop();
    hub_.exit_instance();
    std::error_code ec;
    acceptor_.close(ec);
}

// The port actually bound. Differs from options_.port only when that was 0 (ephemeral, tests).
// 실제로 바인딩된 포트. options_.port가 0일 때(임시 포트, 테스트)만 그 값과 다르다.
std::uint16_t gateway_server::port() const
{
    std::error_code ec;
    const auto ep = acceptor_.local_endpoint(ec);
    return ec ? 0 : ep.port();
}

// One accept at a time until the acceptor is closed. Runs on shard 0. Each accepted socket is
// created on the next shard in turn (round robin), which becomes that session's home for its whole life.
//
// acceptor가 닫힐 때까지 한 번에 accept 하나. 샤드 0에서 돈다. accept된 소켓마다 차례대로 다음
// 샤드(라운드 로빈) 위에 만들어지고, 그 샤드가 세션의 평생 집이 된다.
asio::awaitable<void> gateway_server::accept_loop()
{
    for (;;)
    {
        gateway_shard& target = *shards_[next_shard_];
        std::error_code ec;
        gateway_session::socket_type socket =
            co_await acceptor_.async_accept(target.executor(), asio::redirect_error(asio::use_awaitable, ec));
        // stop() closed the acceptor: the loop ends here. A socket accepted just before that is dropped,
        // because the shards' close_all_local() is already posted.
        //
        // stop()이 acceptor를 닫았다. 루프는 여기서 끝난다. 그 직전에 accept된 소켓은 버린다.
        // 샤드의 close_all_local()이 이미 post됐기 때문이다.
        if (!acceptor_.is_open())
        {
            co_return;
        }
        if (ec)
        {
            // A failure such as running out of descriptors stays until something is freed, so an
            // immediate retry would spin and flood the log. Wait, then accept again.
            //
            // 디스크립터 소진 같은 실패는 무언가 풀릴 때까지 계속된다. 바로 재시도하면 쉬지 않고 돌며
            // 로그를 쏟아낸다. 기다린 뒤 다시 accept한다.
            server_log.error("[gateway] accept failed: ", describe(ec));
            accept_retry_.expires_after(ACCEPT_RETRY_DELAY);
            co_await accept_retry_.async_wait(asio::redirect_error(asio::use_awaitable, ec));
            if (!acceptor_.is_open())
            {
                co_return;
            }
            continue;
        }
        // Full: close the socket at once (the client sees a reset). Log the first one and then every
        // 1000th, so a flood of connects does not flood the log.
        //
        // 가득 찼다. 소켓을 바로 닫는다(클라이언트는 reset을 본다). 연결이 몰려도 로그가 넘치지 않게 첫 번째와
        // 1000번째마다 로그를 남긴다.
        if (live_.load(std::memory_order_relaxed) >= options_.max_sessions)
        {
            if (rejected_++ % 1000 == 0)
            {
                server_log.warn("[gateway] max_sessions ", options_.max_sessions, " reached: closing new connections (",
                                rejected_, " so far)");
            }
            continue;
        }
        // Counted here, on the accepting thread, so the max_sessions check sees a session the moment it is
        // accepted. Registration and start() run on the session's shard, in that order, so a session that
        // closes at once still finds itself in the map.
        //
        // accept하는 스레드인 여기서 센다. 그래서 max_sessions 검사는 accept된 순간부터 세션을 본다. 등록과
        // start()는 세션의 샤드에서 이 순서로 실행된다. 그래서 바로 닫히는 세션도 맵에서 자신을 찾는다.
        live_.fetch_add(1, std::memory_order_relaxed);
        auto s = std::make_shared<gateway_session>(std::move(socket), target, ctx_);
        asio::post(target.executor(),
                   [&target, s = std::move(s)]
                   {
                       target.add(s);
                   });
        next_shard_ = (next_shard_ + 1) % shards_.size();
    }
}

} // namespace wirecore
