#include "wirecore/link/link_hub.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <new>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <zmq.h>

#include "wirecore/link/record.h"
#include "wirecore/logging/server_log.h"

namespace wirecore
{

namespace
{

using clock_type = std::chrono::steady_clock;

// Messages read from one socket per wake, so that one busy peer cannot starve the others.
// 깰 때마다 소켓 하나에서 읽는 메시지 수. 바쁜 상대 하나가 다른 상대를 굶기지 않게 한다.
constexpr std::size_t READS_PER_WAKE = 256;

// How long a closing socket may still deliver what it queued.
// 닫히는 소켓이 큐에 남은 것을 보낼 수 있는 시간.
constexpr int LINGER_MS = 1000;

std::string zmq_error_text(int e)
{
    return std::string(zmq_strerror(e)) + " (" + std::to_string(e) + ")";
}

void set_int(void* socket, int option, int value, const char* name)
{
    if (zmq_setsockopt(socket, option, &value, sizeof(value)) != 0)
    {
        throw std::runtime_error(std::string("zmq_setsockopt(") + name + "): " + zmq_error_text(zmq_errno()));
    }
}

void close_socket(void*& socket)
{
    if (socket != nullptr)
    {
        zmq_close(socket);
        socket = nullptr;
    }
}

// One ZeroMQ message part, received or built, closed on scope exit.
// 받았거나 만든 ZeroMQ 메시지 파트 하나. 범위를 벗어나면 닫는다.
class message_part
{
public:
    message_part()
    {
        zmq_msg_init(&msg_);
    }
    ~message_part()
    {
        zmq_msg_close(&msg_);
    }
    message_part(const message_part&) = delete;
    message_part& operator=(const message_part&) = delete;
    // Takes the other's content without copying it; the other is left empty.
    // 다른 것의 내용을 복사하지 않고 가져온다. 다른 것은 빈 채로 남는다.
    message_part(message_part&& other) noexcept
    {
        zmq_msg_init(&msg_);
        zmq_msg_move(&msg_, &other.msg_);
    }
    message_part& operator=(message_part&&) = delete;

    // Replaces the content with `size` new bytes and returns where they start.
    // 내용을 새 `size`바이트로 바꾸고 그 시작 위치를 반환한다.
    char* allocate(std::size_t size)
    {
        zmq_msg_close(&msg_);
        if (zmq_msg_init_size(&msg_, size) != 0)
        {
            zmq_msg_init(&msg_);
            throw std::bad_alloc();
        }
        return static_cast<char*>(zmq_msg_data(&msg_));
    }

    // Frees the content now rather than on scope exit.
    // 내용을 범위를 벗어날 때가 아니라 지금 푼다.
    void release()
    {
        zmq_msg_close(&msg_);
        zmq_msg_init(&msg_);
    }

    // False with zmq_errno() set; EAGAIN when nothing is waiting.
    // 실패하면 false이고 zmq_errno()가 정해진다. 기다리는 것이 없으면 EAGAIN이다.
    bool receive(void* socket)
    {
        return zmq_msg_recv(&msg_, socket, ZMQ_DONTWAIT) >= 0;
    }

    bool more()
    {
        return zmq_msg_more(&msg_) != 0;
    }

    std::span<const char> bytes()
    {
        return {static_cast<const char*>(zmq_msg_data(&msg_)), zmq_msg_size(&msg_)};
    }

    zmq_msg_t* get()
    {
        return &msg_;
    }

private:
    zmq_msg_t msg_;
};

// A batch read from inproc that passed the checks, waiting to be sent with the others of its drain.
// 검사를 통과해 inproc에서 읽은 묶음. 같은 비우기의 다른 묶음과 함께 보내지기를 기다린다.
struct held_batch
{
    message_part part;
    std::uint32_t generation = 0;
};

// Reads and drops the remaining parts of a multipart message. True if there were any.
// 멀티파트 메시지의 남은 파트를 읽어 버린다. 남은 것이 있었으면 true.
bool skip_rest(message_part& last, void* socket)
{
    bool more = last.more();
    const bool any = more;
    while (more)
    {
        message_part rest;
        if (!rest.receive(socket))
        {
            break;
        }
        more = rest.more();
    }
    return any;
}

} // namespace

link_hub::link_hub(link_options options, link_handler& handler)
    : options_(std::move(options)),
      handler_(handler),
      log_prefix_("[link " + options_.self.to_string() + "] "),
      inproc_endpoint_("inproc://link." + options_.self.to_string())
{}

link_hub::~link_hub()
{
    exit_instance();
}

void link_hub::init_instance()
{
    if (context_ != nullptr)
    {
        throw std::runtime_error(log_prefix_ + "init_instance called twice");
    }
    auto fail = [&](const std::string& what)
    {
        throw std::runtime_error(log_prefix_ + what);
    };
    auto fail_zmq = [&](const std::string& what)
    {
        fail(what + ": " + zmq_error_text(zmq_errno()));
    };

    if (options_.ping_interval.count() <= 0)
    {
        fail("ping_interval must be positive");
    }
    if (options_.dead_after <= options_.ping_interval)
    {
        fail("dead_after must be longer than ping_interval");
    }
    // 0 would be ZeroMQ's "no limit": a peer that stops reading would then never be refused a send.
    // 0은 ZeroMQ에서 "한도 없음"이다. 그러면 읽기를 멈춘 상대에게 송신이 거부되는 일이 없다.
    if (options_.sndhwm < 1)
    {
        fail("sndhwm must be 1 or more");
    }
    if (options_.io_threads < 1)
    {
        fail("io_threads must be 1 or more");
    }
    if (options_.role == link_role::router && options_.bind_endpoint.empty())
    {
        fail("a router needs bind_endpoint");
    }
    if (options_.role == link_role::dealer)
    {
        if (options_.peers.empty())
        {
            fail("a dealer needs at least one peer");
        }
        std::unordered_set<std::uint64_t> seen;
        for (const link_peer& p : options_.peers)
        {
            if (!seen.insert(p.sid.value()).second)
            {
                fail("peer " + p.sid.to_string() + " is listed twice");
            }
            if (p.endpoint.empty())
            {
                fail("peer " + p.sid.to_string() + " has no endpoint");
            }
        }
    }

    context_ = zmq_ctx_new();
    if (context_ == nullptr)
    {
        fail_zmq("zmq_ctx_new");
    }
    if (zmq_ctx_set(context_, ZMQ_IO_THREADS, options_.io_threads) != 0)
    {
        fail_zmq("zmq_ctx_set(ZMQ_IO_THREADS)");
    }

    // inproc HWM 0 = no limit: the link thread never blocks, so the queue drains.
    // inproc HWM 0 = 한도 없음. link 스레드는 막히지 않으므로 큐는 비워진다.
    pull_ = zmq_socket(context_, ZMQ_PULL);
    if (pull_ == nullptr)
    {
        fail_zmq("zmq_socket(PULL)");
    }
    set_int(pull_, ZMQ_RCVHWM, 0, "ZMQ_RCVHWM");
    set_int(pull_, ZMQ_LINGER, LINGER_MS, "ZMQ_LINGER");
    if (zmq_bind(pull_, inproc_endpoint_.c_str()) != 0)
    {
        fail_zmq("bind " + inproc_endpoint_);
    }
    control_ = zmq_socket(context_, ZMQ_PUSH);
    if (control_ == nullptr)
    {
        fail_zmq("zmq_socket(PUSH)");
    }
    set_int(control_, ZMQ_SNDHWM, 0, "ZMQ_SNDHWM");
    set_int(control_, ZMQ_LINGER, LINGER_MS, "ZMQ_LINGER");
    if (zmq_connect(control_, inproc_endpoint_.c_str()) != 0)
    {
        fail_zmq("connect " + inproc_endpoint_);
    }

    if (options_.role == link_role::router)
    {
        router_ = zmq_socket(context_, ZMQ_ROUTER);
        if (router_ == nullptr)
        {
            fail_zmq("zmq_socket(ROUTER)");
        }
        // MANDATORY: a send to a peer that is not connected or is full fails instead of being dropped.
        // HANDOVER: a gateway that reconnects with the same routing id takes it over at once.
        // PROBE_ROUTER: each new connection gets an empty message, its connection notice.
        //
        // MANDATORY: 연결되지 않았거나 가득 찬 상대로의 송신은 버려지지 않고 실패한다.
        // HANDOVER: 같은 routing id로 다시 연결한 gateway가 곧바로 그것을 넘겨받는다.
        // PROBE_ROUTER: 새 연결마다 빈 메시지, 곧 연결 알림을 보낸다.
        set_int(router_, ZMQ_ROUTER_MANDATORY, 1, "ZMQ_ROUTER_MANDATORY");
        set_int(router_, ZMQ_ROUTER_HANDOVER, 1, "ZMQ_ROUTER_HANDOVER");
        set_int(router_, ZMQ_PROBE_ROUTER, 1, "ZMQ_PROBE_ROUTER");
        set_int(router_, ZMQ_SNDHWM, options_.sndhwm, "ZMQ_SNDHWM");
        set_int(router_, ZMQ_LINGER, LINGER_MS, "ZMQ_LINGER");
        if (zmq_bind(router_, options_.bind_endpoint.c_str()) != 0)
        {
            fail_zmq("bind " + options_.bind_endpoint);
        }
        char endpoint[256] = {};
        std::size_t size = sizeof(endpoint);
        if (zmq_getsockopt(router_, ZMQ_LAST_ENDPOINT, endpoint, &size) != 0)
        {
            fail_zmq("zmq_getsockopt(ZMQ_LAST_ENDPOINT)");
        }
        const std::string_view text(endpoint);
        const auto colon = text.rfind(':');
        if (colon == std::string_view::npos ||
            std::from_chars(text.data() + colon + 1, text.data() + text.size(), bound_port_).ec != std::errc{})
        {
            fail("cannot read the port of " + std::string(text));
        }
        server_log.info(log_prefix_, "ROUTER bound at ", text);
    }
    else
    {
        for (const link_peer& lp : options_.peers)
        {
            peer& p = peers_[lp.sid.value()];
            p.sid = lp.sid.value();
            p.endpoint = lp.endpoint; // connected by start() / start()가 connect한다
        }
    }
    sockets_changed_ = true;
}

void link_hub::start()
{
    if (context_ == nullptr)
    {
        throw std::runtime_error(log_prefix_ + "start before init_instance");
    }
    if (thread_.joinable())
    {
        return;
    }
    draining_ = false; // set by the previous stop() / 앞의 stop()이 켰다
    try
    {
        // The DEALERs connect here, not in init_instance(): the handshake alone takes this sid's route at a backend.
        // stop() closes them.
        //
        // DEALER는 init_instance()가 아니라 여기서 connect한다. 핸드셰이크만으로 뒷단에서 이 sid의 route를
        // 가져가기 때문이다. 닫는 것은 stop()이다.
        for (const link_peer& lp : options_.peers)
        {
            const auto it = peers_.find(lp.sid.value());
            if (options_.role == link_role::dealer && it != peers_.end() && it->second.socket == nullptr)
            {
                it->second.socket = open_dealer(it->second);
                server_log.info(log_prefix_, "DEALER to ", peer_name(it->first), " at ", it->second.endpoint);
            }
        }
        thread_ = std::thread(
            [this]
            {
                run();
            });
    }
    catch (...)
    {
        // A start() that fails leaves no connection behind.
        // 실패한 start()는 연결을 남기지 않는다.
        close_dealers(0);
        throw;
    }
}

void link_hub::close_dealers(int linger_ms)
{
    for (auto& [sid, p] : peers_)
    {
        if (p.socket != nullptr)
        {
            zmq_setsockopt(p.socket, ZMQ_LINGER, &linger_ms, sizeof(linger_ms));
            close_socket(p.socket);
        }
    }
}

void link_hub::stop()
{
    if (!thread_.joinable())
    {
        return;
    }
    // An empty one-part message: every shard message has two parts.
    // 빈 한 파트 메시지. 샤드의 메시지는 모두 두 파트다.
    if (zmq_send(control_, "", 0, 0) < 0)
    {
        server_log.error(log_prefix_, "cannot signal the link thread: ", zmq_error_text(zmq_errno()));
    }
    thread_.join();
    // What start() connected ends here. The thread queued the last batches; LINGER_MS lets them go out.
    // start()가 connect한 것은 여기서 끝난다. 스레드가 마지막 묶음을 큐에 넣었고, LINGER_MS 동안 나간다.
    close_dealers(LINGER_MS);
    server_log.info(log_prefix_, "stats wakes=", stats_.wakes, " inproc_batches=", stats_.inproc_batches,
                    " dropped_batches=", stats_.dropped_batches, " sent_messages=", stats_.sent_messages,
                    " sent_bytes=", stats_.sent_bytes, " received_messages=", stats_.received_messages,
                    " received_bytes=", stats_.received_bytes);
}

void link_hub::exit_instance()
{
    stop();
    if (context_ == nullptr)
    {
        return;
    }
    for (auto& [sid, p] : peers_)
    {
        close_socket(p.socket);
    }
    peers_.clear();
    pending_downs_.clear();
    for (void*& s : sender_sockets_)
    {
        close_socket(s);
    }
    sender_sockets_.clear();
    close_socket(router_);
    close_socket(control_);
    close_socket(pull_);
    while (zmq_ctx_term(context_) != 0 && zmq_errno() == EINTR)
    {
    }
    context_ = nullptr;
    draining_ = false;
}

link_sender link_hub::make_sender()
{
    if (context_ == nullptr)
    {
        throw std::runtime_error(log_prefix_ + "make_sender before init_instance");
    }
    void* s = zmq_socket(context_, ZMQ_PUSH);
    if (s == nullptr)
    {
        throw std::runtime_error(log_prefix_ + "zmq_socket(PUSH): " + zmq_error_text(zmq_errno()));
    }
    sender_sockets_.push_back(s);
    set_int(s, ZMQ_SNDHWM, 0, "ZMQ_SNDHWM");
    set_int(s, ZMQ_LINGER, LINGER_MS, "ZMQ_LINGER");
    if (zmq_connect(s, inproc_endpoint_.c_str()) != 0)
    {
        throw std::runtime_error(log_prefix_ + "connect " + inproc_endpoint_ + ": " + zmq_error_text(zmq_errno()));
    }
    return link_sender(s);
}

bool link_hub::send_now(std::uint64_t peer_sid, std::span<const char> batch)
{
    peer* p = find(peer_sid);
    if (p == nullptr || !p->alive)
    {
        return false;
    }
    if (batch.empty())
    {
        return true; // empty messages are not sent / 빈 메시지는 보내지 않는다
    }
    const send_result r = send_bytes(*p, batch);
    if (r == send_result::sent)
    {
        ++stats_.sent_messages;
        stats_.sent_bytes += batch.size();
        return true;
    }
    declare_dead(*p, "send refused: " + describe(r));
    return false;
}

link_stats link_hub::stats() const
{
    return stats_;
}

std::uint16_t link_hub::bound_port() const
{
    return bound_port_;
}

bool link_hub::peer_alive(std::uint64_t peer_sid) const
{
    const peer* p = find(peer_sid);
    return p != nullptr && p->alive;
}

void link_hub::run()
{
    std::vector<zmq_pollitem_t> items;
    std::vector<std::uint64_t> item_sid; // dealer: the peer of each item / dealer: 각 항목의 상대
    auto next_ping = clock_type::now();
    // Dealer: the handshake deadline counts from this start(), which connected the DEALERs. A peer still marked up
    // was up on a connection the previous stop() closed: it goes down before its new connection comes up. So does a
    // peer declared dead while the previous stop() drained, at either role: that down was never reported.
    //
    // dealer: handshake 기한은 DEALER를 connect한 이번 start()부터 센다. 아직 up으로 표시된 상대는 앞의 stop()이
    // 닫은 연결에서 살아 있던 것이다. 새 연결이 올라오기 전에 내린다. 앞의 stop()이 비우는 동안 죽었다고 선언된
    // 상대도 두 역할 모두에서 그렇다. 그 down은 알린 적이 없다.
    for (auto& [sid, p] : peers_)
    {
        p.opened_at = next_ping;
        if (options_.role == link_role::dealer)
        {
            p.alive = false;
        }
        if (p.reported_up && !p.alive)
        {
            p.reported_up = false;
            handler_.on_peer_down(sid);
        }
    }
    pending_downs_.clear();  // reported just above / 바로 위에서 알렸다
    sockets_changed_ = true; // `items` is new on every start() / `items`는 start()마다 새것이다
    bool stopping = false;
    while (!stopping)
    {
        if (sockets_changed_)
        {
            items.clear();
            item_sid.clear();
            items.push_back({pull_, 0, ZMQ_POLLIN, 0});
            item_sid.push_back(0);
            if (options_.role == link_role::router)
            {
                items.push_back({router_, 0, ZMQ_POLLIN, 0});
                item_sid.push_back(0);
            }
            for (auto& [sid, p] : peers_)
            {
                if (options_.role == link_role::dealer && p.socket != nullptr)
                {
                    items.push_back({p.socket, 0, ZMQ_POLLIN, 0});
                    item_sid.push_back(sid);
                }
            }
            sockets_changed_ = false;
        }

        now_ = clock_type::now();
        auto wake = next_ping;
        for (const auto& [sid, p] : peers_)
        {
            if (p.alive)
            {
                wake = std::min(wake, p.last_seen + options_.dead_after);
            }
            else if (options_.role == link_role::dealer && p.socket != nullptr)
            {
                wake = std::min(wake, p.opened_at + options_.dead_after);
            }
        }
        long timeout_ms = 0;
        if (wake > now_)
        {
            timeout_ms = static_cast<long>(std::chrono::ceil<std::chrono::milliseconds>(wake - now_).count());
        }
        if (zmq_poll(items.data(), static_cast<int>(items.size()), timeout_ms) < 0)
        {
            const int e = zmq_errno();
            if (e == EINTR)
            {
                continue;
            }
            // Only a bug gets here: the context is not terminated while the thread runs.
            // 버그일 때만 여기 온다. 스레드가 도는 동안 context는 종료되지 않는다.
            throw std::runtime_error(log_prefix_ + "zmq_poll: " + zmq_error_text(e));
        }
        now_ = clock_type::now();
        ++stats_.wakes;

        if ((items[0].revents & ZMQ_POLLIN) != 0)
        {
            stopping = drain_inproc(READS_PER_WAKE);
        }
        for (std::size_t i = 1; i < items.size(); ++i)
        {
            const short revents = items[i].revents;
            if (revents == 0)
            {
                continue;
            }
            if (options_.role == link_role::router)
            {
                read_router();
                continue;
            }
            peer* p = find(item_sid[i]);
            // Reopened during this wake: the item names the closed socket.
            // 이번에 깬 동안 다시 열렸다. 항목은 닫힌 소켓을 가리킨다.
            if (p == nullptr || p->socket != items[i].socket)
            {
                continue;
            }
            read_dealer(*p);
        }

        now_ = clock_type::now();
        if (now_ >= next_ping)
        {
            send_pings();
            next_ping = now_ + options_.ping_interval;
        }
        check_silence(now_);
        handler_.on_tick(now_);
        process_downs();
    }

    // Everything the shards handed over before stop() is in the queue now.
    // stop() 전에 샤드가 넘긴 것은 이제 모두 큐에 있다.
    draining_ = true;
    drain_inproc(static_cast<std::size_t>(-1));
}

bool link_hub::drain_inproc(std::size_t limit)
{
    bool stop_seen = false;
    // Indexed by the coalescer's items. The batches are sent after the loop, joined per peer.
    // coalescer의 항목이 가리키는 인덱스다. 묶음은 루프 뒤에 상대마다 합쳐서 보낸다.
    std::vector<held_batch> held;
    held.reserve(std::min(limit, READS_PER_WAKE));
    for (std::size_t n = 0; n < limit; ++n)
    {
        message_part head;
        if (!head.receive(pull_))
        {
            const int e = zmq_errno();
            if (e != EAGAIN)
            {
                server_log.error(log_prefix_, "inproc receive failed: ", zmq_error_text(e));
            }
            break;
        }
        if (!head.more())
        {
            stop_seen = true; // stop()'s message / stop()의 메시지
            continue;
        }
        message_part batch;
        if (!batch.receive(pull_))
        {
            server_log.error(log_prefix_, "inproc receive failed: ", zmq_error_text(zmq_errno()));
            break;
        }
        skip_rest(batch, pull_);
        if (head.bytes().size() != link_sender::HEAD_SIZE)
        {
            server_log.error(log_prefix_, "dropped an inproc message with a ", head.bytes().size(), "-byte head");
            continue;
        }
        std::uint64_t sid = 0;
        std::uint32_t generation = 0;
        std::memcpy(&sid, head.bytes().data(), sizeof(sid));
        std::memcpy(&generation, head.bytes().data() + sizeof(sid), sizeof(generation));
        ++stats_.inproc_batches;
        peer* p = find(sid);
        if (p == nullptr || !p->alive)
        {
            ++stats_.dropped_batches;
            server_log.debug(log_prefix_, "dropped ", batch.bytes().size(), " bytes for ", peer_name(sid), ": not up");
            continue;
        }
        // Made for an earlier connection of the peer: what it names (sessions, tunnels) is gone on this one.
        // 상대의 앞선 연결을 위해 만든 것이다. 그것이 가리키는 것(세션, 터널)은 이 연결에 없다.
        if (generation != p->generation)
        {
            ++stats_.dropped_batches;
            server_log.debug(log_prefix_, "dropped ", batch.bytes().size(), " bytes for ", peer_name(sid),
                             ": made for connection ", generation, ", now ", p->generation);
            continue;
        }
        coalescer_.add(sid, held.size(), batch.bytes().size());
        held.push_back({std::move(batch), generation});
    }

    // The batches of this drain, joined per peer.
    // 이번 비우기의 묶음을 상대마다 합쳐 보낸다.
    for (const link_coalescer::group& g : coalescer_.take())
    {
        peer* p = find(g.peer);
        // A refused send of an earlier group declared the peer dead: its other groups are not sent. The generation
        // cannot change within one drain; it is checked again so that nothing made for an old connection goes out.
        //
        // 앞선 묶음의 송신이 거부되어 상대가 죽었다고 선언되었다. 그 상대의 다른 묶음은 보내지 않는다.
        // generation은 한 번 비우는 동안 바뀔 수 없다. 옛 연결을 위해 만든 것이 나가지 않도록 다시 확인한다.
        if (p != nullptr && p->alive && held[g.items.front()].generation == p->generation)
        {
            // One batch goes in its own message, without a copy. Several are copied into one new message.
            // 묶음 하나는 복사 없이 제 메시지로 간다. 여럿은 새 메시지 하나에 복사한다.
            message_part joined;
            message_part* out = &held[g.items.front()].part;
            if (g.items.size() > 1)
            {
                char* at = joined.allocate(g.bytes);
                for (const std::size_t i : g.items)
                {
                    const std::span<const char> bytes = held[i].part.bytes();
                    std::memcpy(at, bytes.data(), bytes.size());
                    at += bytes.size();
                }
                out = &joined;
            }
            const send_result r = send_to(*p,
                                          [&](void* socket, int flags)
                                          {
                                              return zmq_msg_send(out->get(), socket, flags);
                                          });
            if (r == send_result::sent)
            {
                ++stats_.sent_messages;
                stats_.sent_bytes += g.bytes;
            }
            else
            {
                declare_dead(*p, "send refused: " + describe(r));
            }
        }
        // Sent or not, these bytes are done with: free them before the next group.
        // 보냈든 아니든 이 바이트는 끝났다. 다음 묶음 전에 푼다.
        for (const std::size_t i : g.items)
        {
            held[i].part.release();
        }
    }
    process_downs();
    return stop_seen;
}

void link_hub::read_router()
{
    for (std::size_t n = 0; n < READS_PER_WAKE; ++n)
    {
        message_part id;
        if (!id.receive(router_))
        {
            const int e = zmq_errno();
            if (e != EAGAIN)
            {
                server_log.error(log_prefix_, "receive failed: ", zmq_error_text(e));
            }
            return;
        }
        if (!id.more())
        {
            continue; // a ROUTER always gives the routing id and a body / ROUTER는 항상 routing id와 본문을 준다
        }
        message_part body;
        if (!body.receive(router_))
        {
            server_log.error(log_prefix_, "receive failed: ", zmq_error_text(zmq_errno()));
            return;
        }
        const bool extra = skip_rest(body, router_);
        const std::optional<std::uint64_t> sid = link::routing_id_sid(id.bytes());
        if (!sid)
        {
            server_log.warn(log_prefix_, "dropped ", body.bytes().size(), " bytes from a peer whose ",
                            id.bytes().size(), "-byte routing id is not a sid");
            continue;
        }
        on_message(*sid, find(*sid), body.bytes(), extra);
    }
}

void link_hub::read_dealer(peer& p)
{
    void* const socket = p.socket;
    // Stops when the peer's DEALER is reopened by what it received.
    // 받은 것 때문에 상대의 DEALER가 다시 열리면 멈춘다.
    for (std::size_t n = 0; n < READS_PER_WAKE && p.socket == socket; ++n)
    {
        message_part body;
        if (!body.receive(socket))
        {
            const int e = zmq_errno();
            if (e != EAGAIN)
            {
                server_log.error(log_prefix_, "receive from ", peer_name(p.sid), " failed: ", zmq_error_text(e));
            }
            return;
        }
        const bool extra = skip_rest(body, socket);
        on_message(p.sid, &p, body.bytes(), extra);
    }
}

void link_hub::on_message(std::uint64_t from, peer* p, std::span<const char> message, bool extra_frames)
{
    const bool alive = p != nullptr && p->alive;
    if (alive)
    {
        p->last_seen = now_; // every message counts / 모든 메시지가 센다
    }

    // A malformed message is logged and dropped; it does not change the peer's state.
    // 잘못된 메시지는 로그를 남기고 버린다. 상대의 상태는 바꾸지 않는다.
    auto drop_malformed = [&](const std::string& why)
    {
        server_log.error(log_prefix_, "dropped a malformed message (", message.size(), " bytes) from ", peer_name(from),
                         ": ", why);
    };
    if (extra_frames)
    {
        drop_malformed("more than one frame");
        return;
    }

    switch (link::classify_message(message))
    {
    case link::message_kind::connection_notice:
    {
        on_connection_notice(from, p);
        return;
    }
    case link::message_kind::ping:
    case link::message_kind::pong:
    {
        if (!alive)
        {
            // A dead gateway keeps PINGing until it sees our silence; that is expected.
            // 죽은 gateway는 우리의 조용함을 알아챌 때까지 PING을 계속한다. 예상된 일이다.
            server_log.debug(log_prefix_, "dropped a PING or PONG from ", peer_name(from), ": not up");
            return;
        }
        if (message[0] == link::PING_BYTE)
        {
            const char pong[] = {link::PONG_BYTE};
            const send_result r = send_bytes(*p, pong);
            if (r != send_result::sent)
            {
                declare_dead(*p, "PONG refused: " + describe(r));
                process_downs();
            }
        }
        return;
    }
    case link::message_kind::malformed:
    {
        drop_malformed(message.size() == 1 ? "a 1-byte message that is neither PING nor PONG" : "shorter than a batch");
        return;
    }
    case link::message_kind::batch:
    default:
    {
        break;
    }
    }

    if (!alive)
    {
        server_log.warn(log_prefix_, "dropped ", message.size(), " bytes from ", peer_name(from), ": not up");
        return;
    }
    ++stats_.received_messages;
    stats_.received_bytes += message.size();
    try
    {
        handler_.on_batch(from, message);
    }
    catch (const link::protocol_error& e)
    {
        // The records before the bad one were already handed to the handler; the rest of the message is dropped.
        // 잘못된 레코드 앞의 레코드는 이미 handler에 넘겼다. 메시지의 나머지는 버린다.
        drop_malformed(e.what());
    }
    process_downs();
}

void link_hub::on_connection_notice(std::uint64_t from, peer* p)
{
    if (p == nullptr)
    {
        // router: a gateway not seen before.
        // router: 처음 보는 gateway.
        p = &peers_[from];
        p->sid = from;
    }
    peer& q = *p;
    // A new connection is a new peer, even from a peer that is up: nothing from before it carries over. The handler
    // hears the old one go down first.
    //
    // 새 연결은 새 상대다. 살아 있는 상대에게서 왔더라도 그렇다. 그 전의 것은 아무것도 이어지지 않는다. handler는
    // 옛 상대가 내려가는 것을 먼저 듣는다.
    if (q.reported_up)
    {
        if (q.alive)
        {
            server_log.info(log_prefix_, "peer ", peer_name(from), " made a new connection");
        }
        q.alive = false;
        q.reported_up = false;
        handler_.on_peer_down(from);
        process_downs();
    }
    q.alive = true;
    q.reported_up = true;
    q.last_seen = now_;
    q.unreachable_logged = false;
    ++q.generation;
    coalescer_.drop(from); // planned for the old connection / 옛 연결을 위해 정한 것이다
    server_log.info(log_prefix_, "peer ", peer_name(from), " up (connection ", q.generation, ")");
    handler_.on_peer_up(from, q.generation);
    process_downs();
}

void link_hub::send_pings()
{
    const char ping[] = {link::PING_BYTE};
    for (auto& [sid, p] : peers_)
    {
        if (options_.role == link_role::dealer && p.socket == nullptr)
        {
            reopen_dealer(p); // an earlier reopen failed / 앞선 다시 열기가 실패했다
            continue;
        }
        // A peer that is not up gets nothing: a dead gateway must see our silence.
        // 살아 있지 않은 상대에게는 아무것도 보내지 않는다. 죽은 gateway는 우리의 조용함을 보아야 한다.
        if (!p.alive)
        {
            continue;
        }
        const send_result r = send_bytes(p, ping);
        if (r != send_result::sent)
        {
            declare_dead(p, "PING refused: " + describe(r));
        }
    }
    process_downs();
}

void link_hub::check_silence(std::chrono::steady_clock::time_point now)
{
    for (auto& [sid, p] : peers_)
    {
        if (p.alive && now - p.last_seen >= options_.dead_after)
        {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - p.last_seen).count();
            declare_dead(p, "silent for " + std::to_string(ms) + " ms");
        }
        else if (options_.role == link_role::dealer && !p.alive && p.socket != nullptr &&
                 now - p.opened_at >= options_.dead_after)
        {
            // No connection notice from the backend since this DEALER opened: start over with a new connection.
            // A backend that is not running repeats this, so only the first is info.
            //
            // 이 DEALER를 연 뒤 뒷단의 연결 알림이 없다. 새 연결로 다시 시작한다. 돌지 않는 뒷단에는 이것이
            // 되풀이되므로 처음 한 번만 info다.
            if (!p.unreachable_logged)
            {
                server_log.info(log_prefix_, "no connection notice from ", peer_name(sid), " at ", p.endpoint,
                                " within ", options_.dead_after.count(), " ms; reconnecting until it answers");
                p.unreachable_logged = true;
            }
            reopen_dealer(p, true);
        }
    }
    process_downs();
}

void link_hub::declare_dead(peer& p, const std::string& why)
{
    if (!p.alive)
    {
        return;
    }
    p.alive = false;
    server_log.warn(log_prefix_, "peer ", peer_name(p.sid), " down: ", why);
    pending_downs_.push_back(p.sid);
    coalescer_.drop(p.sid);
}

void link_hub::process_downs()
{
    // No handler call while stop() drains. The peers keep reported_up, so the next start() reports them.
    // stop()이 비우는 동안은 handler를 부르지 않는다. 상대는 reported_up을 유지하므로 다음 start()가 알린다.
    if (draining_)
    {
        return;
    }
    // on_peer_down may refuse more sends, which queue more downs.
    // on_peer_down이 송신을 더 거부당해 down이 더 쌓일 수 있다.
    while (!pending_downs_.empty())
    {
        const std::uint64_t sid = pending_downs_.front();
        pending_downs_.erase(pending_downs_.begin());
        peer* p = find(sid);
        // Already reported, or up again on a new connection since.
        // 이미 알렸거나, 그 뒤 새 연결로 다시 살아났다.
        if (p == nullptr || p->alive || !p->reported_up)
        {
            continue;
        }
        p->reported_up = false;
        handler_.on_peer_down(sid);
        if (options_.role == link_role::dealer)
        {
            // A new DEALER, a new connection: the backend sees a new gateway and drops the old state.
            // 새 DEALER, 새 연결. 뒷단은 새 gateway로 보고 옛 상태를 지운다.
            reopen_dealer(*p);
        }
    }
}

template <class Send>
link_hub::send_result link_hub::send_to(peer& p, Send&& send_body)
{
    auto result_of = [&](int e)
    {
        last_send_errno_ = e;
        if (e == EAGAIN)
        {
            return send_result::would_block;
        }
        if (e == EHOSTUNREACH)
        {
            return send_result::unreachable;
        }
        return send_result::failed;
    };

    void* socket = p.socket;
    if (options_.role == link_role::router)
    {
        const auto id = link::routing_id(p.sid);
        if (zmq_send(router_, id.data(), id.size(), ZMQ_SNDMORE | ZMQ_DONTWAIT) < 0)
        {
            return result_of(zmq_errno());
        }
        socket = router_;
    }
    if (socket == nullptr)
    {
        return result_of(ENOTSOCK);
    }
    if (send_body(socket, ZMQ_DONTWAIT) < 0)
    {
        return result_of(zmq_errno());
    }
    return send_result::sent;
}

link_hub::send_result link_hub::send_bytes(peer& p, std::span<const char> bytes)
{
    return send_to(p,
                   [&](void* socket, int flags)
                   {
                       return zmq_send(socket, bytes.data(), bytes.size(), flags);
                   });
}

void* link_hub::open_dealer(peer& p)
{
    void* s = zmq_socket(context_, ZMQ_DEALER);
    if (s == nullptr)
    {
        throw std::runtime_error(log_prefix_ + "zmq_socket(DEALER): " + zmq_error_text(zmq_errno()));
    }
    try
    {
        const auto id = link::routing_id(options_.self.value());
        if (zmq_setsockopt(s, ZMQ_ROUTING_ID, id.data(), id.size()) != 0)
        {
            throw std::runtime_error("zmq_setsockopt(ZMQ_ROUTING_ID): " + zmq_error_text(zmq_errno()));
        }
        // IMMEDIATE: nothing queues for a backend that is not connected; the send fails with EAGAIN.
        // PROBE_ROUTER: each new connection sends the backend an empty message, its connection notice.
        //
        // IMMEDIATE: 연결되지 않은 뒷단에는 아무것도 쌓이지 않는다. 송신은 EAGAIN으로 실패한다.
        // PROBE_ROUTER: 새 연결마다 뒷단에 빈 메시지, 곧 연결 알림을 보낸다.
        set_int(s, ZMQ_IMMEDIATE, 1, "ZMQ_IMMEDIATE");
        set_int(s, ZMQ_PROBE_ROUTER, 1, "ZMQ_PROBE_ROUTER");
        set_int(s, ZMQ_SNDHWM, options_.sndhwm, "ZMQ_SNDHWM");
        set_int(s, ZMQ_LINGER, LINGER_MS, "ZMQ_LINGER");
        if (zmq_connect(s, p.endpoint.c_str()) != 0)
        {
            throw std::runtime_error("connect " + p.endpoint + ": " + zmq_error_text(zmq_errno()));
        }
    }
    catch (const std::runtime_error& e)
    {
        zmq_close(s);
        throw std::runtime_error(log_prefix_ + "DEALER to " + peer_name(p.sid) + ": " + e.what());
    }
    return s;
}

void link_hub::reopen_dealer(peer& p, bool quiet)
{
    if (p.socket != nullptr)
    {
        // What the dead DEALER still queues belongs to the old connection: drop it.
        // 죽은 DEALER의 큐에 남은 것은 옛 연결의 것이다. 버린다.
        const int zero = 0;
        zmq_setsockopt(p.socket, ZMQ_LINGER, &zero, sizeof(zero));
        close_socket(p.socket);
    }
    sockets_changed_ = true;
    p.opened_at = now_;
    try
    {
        p.socket = open_dealer(p);
    }
    catch (const std::runtime_error& e)
    {
        server_log.error(e.what(), "; retrying at the next PING");
        return;
    }
    if (quiet)
    {
        server_log.debug(log_prefix_, "reconnecting to ", peer_name(p.sid), " at ", p.endpoint);
    }
    else
    {
        server_log.info(log_prefix_, "reconnecting to ", peer_name(p.sid), " at ", p.endpoint);
    }
}

link_hub::peer* link_hub::find(std::uint64_t sid)
{
    const auto it = peers_.find(sid);
    return it == peers_.end() ? nullptr : &it->second;
}

const link_hub::peer* link_hub::find(std::uint64_t sid) const
{
    const auto it = peers_.find(sid);
    return it == peers_.end() ? nullptr : &it->second;
}

std::string link_hub::peer_name(std::uint64_t sid) const
{
    return lpn::sid::from_value(sid).to_string();
}

std::string link_hub::describe(send_result r) const
{
    switch (r)
    {
    case send_result::sent:
    {
        return "sent";
    }
    case send_result::would_block:
    {
        return "queue full or not connected, " + zmq_error_text(last_send_errno_);
    }
    case send_result::unreachable:
    {
        return "not connected, " + zmq_error_text(last_send_errno_);
    }
    case send_result::failed:
    default:
    {
        return zmq_error_text(last_send_errno_);
    }
    }
}

} // namespace wirecore
