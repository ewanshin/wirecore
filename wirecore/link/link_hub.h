#pragma once

// The server link of one process: the ZeroMQ context, its sockets, and the one link thread.
// A backend binds one ROUTER (role router); a gateway connects one DEALER per backend (role dealer).
// The link thread owns the ROUTER, the DEALERs and the inproc PULL. Each shard owns the PUSH of its link_sender.
// The link thread watches connection notices and PING/PONG, tracks which peers are up, and passes received
// batches to the link_handler.
// Liveness rules: docs/architecture.md "LinkLib"; wire: docs/protocol.md section 17.
//
// 프로세스 하나의 서버 link: ZeroMQ context, 그 소켓들, link 스레드 하나.
// 뒷단은 ROUTER 하나를 bind하고(role router), gateway는 뒷단마다 DEALER 하나를 connect한다(role dealer).
// ROUTER, DEALER, inproc PULL은 link 스레드가 가진다. link_sender의 PUSH는 각 샤드가 가진다.
// link 스레드는 연결 알림과 PING/PONG을 보고, 어느 상대가 살아 있는지 추적하고, 받은 묶음을 link_handler에
// 넘긴다.
// 생존 규칙: docs/architecture.md "LinkLib". 와이어: docs/protocol.md 17절.

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "wirecore/link/link_coalescer.h"
#include "wirecore/link/link_sender.h"
#include "wirecore/link/wire.h"
#include "wirecore/lpn/sid.h"

namespace wirecore
{

// A backend a gateway connects to. Used by the dealer role only.
// gateway가 연결하는 뒷단. dealer 역할만 쓴다.
struct link_peer
{
    lpn::sid sid;
    std::string endpoint; // tcp://127.0.0.1:<port>
};

enum class link_role
{
    dealer, // gateway: one DEALER per backend / gateway: 뒷단마다 DEALER 하나
    router, // backend: one ROUTER for every gateway / 뒷단: 모든 gateway에 ROUTER 하나
};

struct link_options
{
    lpn::sid self;
    link_role role = link_role::dealer;
    std::string bind_endpoint;    // router only / router만
    std::vector<link_peer> peers; // dealer only / dealer만
    std::chrono::milliseconds ping_interval = link::PING_INTERVAL;
    std::chrono::milliseconds dead_after = link::PEER_DEAD_AFTER;
    // Messages per peer socket, 1 or more: init_instance() rejects 0, ZeroMQ's "no limit". It is the only bound on
    // what is queued for a peer: about sndhwm × link::MAX_BATCH_BYTES, 2.5 GiB by default. A send past it is
    // refused and the peer is dead.
    //
    // 상대 소켓마다 메시지 수. 1 이상이다. init_instance()는 ZeroMQ의 "한도 없음"인 0을 거부한다. 상대에게 쌓이는
    // 양의 유일한 상한이다: 약 sndhwm × link::MAX_BATCH_BYTES, 기본값으로 2.5 GiB. 그것을 넘는 송신은 거부되고
    // 상대는 죽은 것이 된다.
    int sndhwm = 10000;
    int io_threads = 1;
};

// What the link thread did, counted since the hub was constructed. A restart does not reset it.
// link 스레드가 한 일. hub가 생성된 뒤로 센다. 다시 시작해도 초기화하지 않는다.
struct link_stats
{
    std::uint64_t wakes = 0;          // zmq_poll returns / zmq_poll이 돌아온 횟수
    std::uint64_t inproc_batches = 0; // batches read from the inproc PULL / inproc PULL에서 읽은 묶음
    // of those: peer not up or old generation
    // 그중 버린 것: 살아 있지 않은 상대, 옛 generation
    std::uint64_t dropped_batches = 0;
    // batch messages sent to peers (not PING, PONG or connection notices). One may hold several inproc batches,
    // joined by the link thread.
    //
    // 상대에게 보낸 묶음 메시지(PING, PONG, 연결 알림은 뺀다). 하나에 link 스레드가 합친 inproc 묶음이 여럿 있을
    // 수 있다.
    std::uint64_t sent_messages = 0;
    std::uint64_t sent_bytes = 0;
    std::uint64_t received_messages = 0; // batch messages passed to on_batch / on_batch에 넘긴 묶음 메시지
    std::uint64_t received_bytes = 0;
};

// What the link thread reports. Every call is made on the link thread.
// link 스레드가 알리는 것. 모든 호출은 link 스레드에서 한다.
class link_handler
{
public:
    virtual ~link_handler() = default;

    // A new connection of a peer: its connection notice arrived. It is a new peer, with no state from before.
    // `generation` names this connection: it is 1 at the peer's first up and one more at every up after that. A
    // link_sender stamps it on each batch, and the link thread drops a batch stamped with another one.
    //
    // 상대의 새 연결: 그 연결 알림이 왔다. 이전 상태가 없는 새 상대다.
    // `generation`은 이 연결의 이름이다. 상대의 첫 up에서 1이고, 그 뒤 up마다 하나씩 는다. link_sender는 묶음마다
    // 이것을 찍고, link 스레드는 다른 값이 찍힌 묶음을 버린다.
    virtual void on_peer_up(std::uint64_t sid, std::uint32_t generation) = 0;

    // A peer that was up is dead (silence, a refused send) or has made a new connection, which on_peer_up
    // follows at once. Every on_peer_down follows an on_peer_up, and every on_peer_up after the first follows the
    // on_peer_down of the one before.
    //
    // 살아 있던 상대가 죽었거나(조용함, 거부된 송신) 새 연결을 만들었다. 새 연결이면 곧바로 on_peer_up이 온다.
    // 모든 on_peer_down은 on_peer_up 뒤에 오고, 첫 번째 뒤의 모든 on_peer_up은 앞선 것의 on_peer_down 뒤에 온다.
    virtual void on_peer_down(std::uint64_t sid) = 0;

    // A batch from a peer that is up, as received: records only.
    // Throwing link::protocol_error logs it and drops the rest of the message; the peer stays up. Any other
    // exception is a bug and is not caught.
    //
    // 살아 있는 상대에게서 온 묶음을 받은 그대로 넘긴다. 레코드만 있다.
    // link::protocol_error를 던지면 로그를 남기고 메시지의 나머지를 버린다. 상대는 살아 있다. 다른 예외는
    // 버그이며 잡지 않는다.
    virtual void on_batch(std::uint64_t sid, std::span<const char> batch) = 0;

    // Every time the link thread wakes, at least every ping_interval.
    // link 스레드가 깰 때마다, 적어도 ping_interval마다.
    virtual void on_tick(std::chrono::steady_clock::time_point)
    {}
};

class link_hub
{
public:
    link_hub(link_options options, link_handler& handler);
    ~link_hub();

    link_hub(const link_hub&) = delete;
    link_hub& operator=(const link_hub&) = delete;

    // Checks the options, creates the context and the inproc sockets, binds the ROUTER. Connects to no backend.
    // Throws std::runtime_error on failure; exit_instance() then releases what was made.
    //
    // 옵션을 검사하고, context와 inproc 소켓을 만들고, ROUTER를 bind한다. 어떤 뒷단에도 connect하지 않는다.
    // 실패하면 std::runtime_error를 던진다. 그때까지 만든 것은 exit_instance()가 푼다.
    void init_instance();

    // Dealer: connects the DEALERs. Then starts the link thread. Throws std::runtime_error on failure (e.g. a bad
    // endpoint), with no connection left.
    //
    // dealer: DEALER를 connect한다. 그다음 link 스레드를 시작한다. 실패하면(예: 잘못된 endpoint) 연결을 남기지
    // 않고 std::runtime_error를 던진다.
    void start();

    // Ends what start() began: sends what the shards handed over before this call, joins the link thread and closes
    // the DEALERs (ZMQ_LINGER 1000 ms, so what is queued still goes out). The ROUTER and the inproc sockets stay.
    // No handler call is made while it drains. The next start() first reports on_peer_down for every peer that went
    // down meanwhile (a send refused during the drain) and, at a dealer, for every peer that was up. Safe before
    // start() and twice. Logs stats() once the thread is joined.
    //
    // start()가 시작한 것을 끝낸다. 이 호출 전에 샤드가 넘긴 것을 보내고, link 스레드를 join하고, DEALER를
    // 닫는다(ZMQ_LINGER 1000 ms라서 큐에 있는 것은 나간다). ROUTER와 inproc 소켓은 남는다. 비우는 동안 handler는
    // 부르지 않는다. 다음 start()는 먼저 그 사이에 내려간 모든 상대(비우는 동안 거부된 송신)와, dealer에서는 살아
    // 있던 모든 상대의 on_peer_down을 알린다. start() 전에도, 두 번 불러도 안전하다. 스레드를 join한 뒤 stats()를
    // 로그한다.
    void stop();

    // Calls stop(), then closes every remaining socket (ZMQ_LINGER 1000 ms) and the context. Safe twice.
    // stop()을 부른 뒤 남은 모든 소켓(ZMQ_LINGER 1000 ms)과 context를 닫는다. 두 번 불러도 안전하다.
    void exit_instance();

    // A sender for one shard. Call after init_instance() and before start(), once per shard.
    // 샤드 하나의 sender. init_instance() 뒤, start() 전에 샤드마다 한 번 부른다.
    link_sender make_sender();

    // Link thread only (inside a handler call). Copies and sends `batch` to `peer` now. False if the peer is not
    // up, or if the send is refused: the peer is then dead, and on_peer_down follows when the current handler
    // call returns.
    //
    // link 스레드 전용(handler 호출 안). `batch`를 복사해 `peer`에게 지금 보낸다. 상대가 살아 있지 않거나
    // 송신이 거부되면 false다. 그러면 상대는 죽은 것이고, 지금의 handler 호출이 돌아온 뒤 on_peer_down이 온다.
    bool send_now(std::uint64_t peer, std::span<const char> batch);

    // The port the router bound, e.g. for tcp://127.0.0.1:0 in tests. 0 for a dealer.
    // router가 bind한 포트. 예를 들어 테스트의 tcp://127.0.0.1:0. dealer는 0.
    std::uint16_t bound_port() const;

    // Only while the link thread is not running (before start() or after stop()): the thread owns the counters.
    // link 스레드가 돌지 않을 때만(start() 전이나 stop() 뒤) 부른다. 카운터는 그 스레드가 가진다.
    link_stats stats() const;

    // Link thread only. Whether `peer` is up.
    // link 스레드 전용. `peer`가 살아 있는지.
    bool peer_alive(std::uint64_t peer) const;

private:
    enum class send_result
    {
        sent,
        would_block, // EAGAIN: the peer's queue is full or not connected / 상대 큐가 찼거나 연결이 없다
        unreachable, // EHOSTUNREACH: the ROUTER has no such peer / ROUTER에 그런 상대가 없다
        failed,      // anything else / 그 밖의 오류
    };

    struct peer
    {
        std::uint64_t sid = 0;
        std::string endpoint;   // dealer only / dealer만
        void* socket = nullptr; // dealer: this peer's DEALER / dealer: 이 상대의 DEALER
        // Up from its connection notice until it is declared dead. A dead router peer stays dead until its next
        // connection notice.
        //
        // 연결 알림부터 죽었다고 선언될 때까지 살아 있다. 죽은 router 상대는 다음 연결 알림까지 죽은 채다.
        bool alive = false;
        // The handler heard on_peer_up and not yet the on_peer_down after it. A peer declared dead while stop()
        // drains keeps it, so the next start() reports the down before any new up.
        //
        // handler가 on_peer_up을 들었고 그 뒤의 on_peer_down은 아직 듣지 않았다. stop()이 비우는 동안 죽었다고
        // 선언된 상대는 이것을 유지한다. 그래서 다음 start()가 새 up보다 먼저 down을 알린다.
        bool reported_up = false;
        std::chrono::steady_clock::time_point last_seen;
        // dealer: when this DEALER connected; no connection notice within dead_after of it reopens the DEALER.
        // dealer: 이 DEALER를 connect한 시각. 그로부터 dead_after 안에 연결 알림이 없으면 DEALER를 다시 연다.
        std::chrono::steady_clock::time_point opened_at;
        bool unreachable_logged = false; // dealer: the info line was written / dealer: info 줄을 썼다
        // The connection the last on_peer_up named. Batches stamped with another generation are dropped.
        // 마지막 on_peer_up이 알린 연결. 다른 generation이 찍힌 묶음은 버린다.
        std::uint32_t generation = 0;
    };

    void run();
    bool drain_inproc(std::size_t limit);
    void read_router();
    void read_dealer(peer& p);
    void on_message(std::uint64_t from, peer* p, std::span<const char> message, bool extra_frames);
    void on_connection_notice(std::uint64_t from, peer* p);
    void send_pings();
    void check_silence(std::chrono::steady_clock::time_point now);
    void declare_dead(peer& p, const std::string& why);
    void process_downs();

    template <class Send>
    send_result send_to(peer& p, Send&& send_body);
    send_result send_bytes(peer& p, std::span<const char> bytes);
    void* open_dealer(peer& p);
    // Closes every DEALER. Only while the link thread is not running.
    // 모든 DEALER를 닫는다. link 스레드가 돌지 않을 때만 부른다.
    void close_dealers(int linger_ms);
    // quiet: log at debug, for the handshake retries to a backend that does not answer.
    // quiet: 답하지 않는 뒷단으로의 handshake 재시도용으로 debug로 로그한다.
    void reopen_dealer(peer& p, bool quiet = false);
    peer* find(std::uint64_t sid);
    const peer* find(std::uint64_t sid) const;
    std::string peer_name(std::uint64_t sid) const;
    std::string describe(send_result r) const;

    link_options options_;
    link_handler& handler_;
    std::string log_prefix_;
    std::string inproc_endpoint_;

    void* context_ = nullptr;
    void* pull_ = nullptr;    // inproc PULL, read by the link thread / link 스레드가 읽는 inproc PULL
    void* control_ = nullptr; // inproc PUSH used by stop() / stop()이 쓰는 inproc PUSH
    void* router_ = nullptr;  // router role / router 역할
    std::vector<void*> sender_sockets_;
    std::uint16_t bound_port_ = 0;

    std::unordered_map<std::uint64_t, peer> peers_;
    std::vector<std::uint64_t> pending_downs_;
    int last_send_errno_ = 0;
    bool sockets_changed_ = true;
    bool draining_ = false; // stop() is draining: no handler calls / stop()이 비우는 중: handler를 부르지 않는다
    std::chrono::steady_clock::time_point now_;
    // drain_inproc's plan of which batches go together. Empty outside drain_inproc.
    // 어떤 묶음을 함께 보낼지 정한 drain_inproc의 계획. drain_inproc 밖에서는 비어 있다.
    link_coalescer coalescer_;
    link_stats stats_; // link thread only while it runs / 도는 동안은 link 스레드 전용
    std::thread thread_;
};

} // namespace wirecore
