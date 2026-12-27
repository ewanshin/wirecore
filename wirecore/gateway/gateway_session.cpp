#include "wirecore/gateway/gateway_session.h"

#include <algorithm>
#include <string>
#include <system_error>
#include <vector>

#include "wirecore/common/error_text.h"
#include "wirecore/gateway/backend_table.h"
#include "wirecore/gateway/gateway_shard.h"
#include "wirecore/link/wire.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/lpn/msgid.h"
#include "wirecore/lpn/sid.h"

namespace wirecore
{

namespace
{

std::string sid_text(std::uint64_t sid)
{
    return lpn::sid::from_value(sid).to_string();
}

} // namespace

// The socket arrives already on its shard's io_context (gateway_server::accept_loop accepted it there), so
// every asio completion for this session runs on that shard's thread from the first byte on.
// Constructed on the accepting thread; nothing here starts an operation.
//
// 소켓은 이미 자기 샤드의 io_context 위에서 온다 (gateway_server::accept_loop가 거기로 accept했다). 그래서 이
// 세션의 모든 asio 완료는 첫 바이트부터 그 샤드의 스레드에서 실행된다. accept하는 스레드에서
// 생성되며, 여기서는 어떤 작업도 시작하지 않는다.
gateway_session::gateway_session(socket_type socket, gateway_shard& home, const gateway_context& context)
    : socket_(std::move(socket)),
      home_(home),
      context_(context),
      last_recv_(std::chrono::steady_clock::now()),
      watchdog_timer_(socket_.get_executor()),
      retry_timer_(socket_.get_executor())
{
    std::error_code ec;
    // Small packets, and latency matters more than throughput: disable Nagle.
    // 패킷은 작고 처리량보다 지연이 중요하다. Nagle을 끈다.
    socket_.set_option(asio::ip::tcp::no_delay(true), ec);
}

// Two coroutines per session, both on the shard: the receive loop and the timeout watchdog. Each
// captures `self`, so the session stays alive at least until both have finished. Sending is not a
// coroutine: send() queues, and the shard's flush starts the write (start_write).
//
// 세션마다 코루틴 둘, 모두 샤드 위에서: 수신 루프와 타임아웃 워치독. 각각 `self`를 잡으므로 세션은
// 적어도 둘 다 끝날 때까지 살아 있다. 송신은 코루틴이 아니다: send()가 큐에 넣고, 샤드의 flush가
// 쓰기를 시작한다 (start_write).
void gateway_session::start(std::uint32_t ctx)
{
    ctx_ = ctx;
    std::error_code ec;
    // fails if the peer already went away
    // 상대가 이미 떠났으면 실패한다
    const auto ep = socket_.remote_endpoint(ec);
    if (!ec)
    {
        server_log.info("[session ", ctx_, "] connected from ", ep.address().to_string(), ":", ep.port());
    }
    asio::co_spawn(
        executor(),
        [self = shared_from_this()]
        {
            return self->run();
        },
        asio::detached);
    asio::co_spawn(
        executor(),
        [self = shared_from_this()]
        {
            return self->watchdog();
        },
        asio::detached);
}

bool gateway_session::bound_to(std::uint8_t tunnel_id, std::uint64_t backend) const noexcept
{
    return tunnel_id < tunnels_.size() && tunnels_[tunnel_id].st != tunnel_slot::state::closed &&
           tunnels_[tunnel_id].backend == backend;
}

gateway_session::tunnel_slot gateway_session::tunnel(std::uint8_t tunnel_id) const noexcept
{
    return tunnel_id < tunnels_.size() ? tunnels_[tunnel_id] : tunnel_slot{};
}

// Receive loop until the connection ends. One read takes whatever the socket has, and every complete frame in it goes
// to on_frame in this one handler, so the frames of one client segment land in the same flush (one batch per backend).
// A frame that closes the session drops the rest of the read. Every way out converges on close(): a clean EOF (a
// partial frame left over included), a socket error, a protocol violation thrown by the reader or on_frame, or
// operation_aborted when close() itself cancelled the pending read.
//
// 연결이 끝날 때까지의 수신 루프. 읽기 한 번이 소켓에 있는 것을 다 가져오고, 그 안의 완성된 프레임은 모두 이
// 핸들러 하나에서 on_frame으로 간다. 그래서 클라이언트 세그먼트 하나의 프레임은 같은 flush에 들어간다(뒷단마다
// 묶음 하나). 세션을 닫는 프레임은 그 읽기의 나머지를 버린다. 모든 출구는 close()로 모인다. 깨끗한 EOF(부분
// 프레임이 남은 경우 포함), 소켓 오류, reader나 on_frame이 던진 프로토콜 위반, 또는 close() 자신이 대기 중인
// read를 취소했을 때의 operation_aborted.
asio::awaitable<void> gateway_session::run()
{
    try
    {
        while (open_)
        {
            const std::size_t n = co_await socket_.async_read_some(reader_.prepare(), asio::use_awaitable);
            reader_.commit(n);
            if (n > 0)
            {
                home_.count_read();
            }
            // Only a completed frame refreshes last_recv_: a client that trickles part of a frame is still silent.
            // 완성된 프레임만 last_recv_를 갱신한다. 프레임의 일부만 흘려 보내는 클라이언트는 여전히 조용한 것이다.
            bool refreshed = false;
            while (open_)
            {
                std::optional<lpn::frame> f = reader_.next();
                if (!f)
                {
                    break;
                }
                if (!refreshed)
                {
                    last_recv_ = std::chrono::steady_clock::now();
                    refreshed = true;
                }
                home_.count_frame_in();
                on_frame(*f);
            }
        }
    }
    catch (const std::system_error& e)
    {
        if (e.code() == asio::error::eof)
        {
            close("eof");
        }
        else if (e.code() == asio::error::operation_aborted)
        {
            close("aborted");
        }
        else
        {
            // not e.code().message(): that is localized, non-UTF-8 text
            // e.code().message()는 쓰지 않는다. 지역화된, UTF-8이 아닌 텍스트다
            close(describe(e.code()));
        }
    }
    catch (const std::exception& e)
    {
        close(e.what()); // lpn::protocol_error and anything else / lpn::protocol_error와 그 밖의 모든 것
    }
}

// Drops the connection when nothing has been received for context_.session_timeout.
// Any packet counts, which is why clients send a NOOP heartbeat every 3 seconds.
//
// context_.session_timeout 동안 아무것도 받지 못하면 연결을 끊는다.
// 어떤 패킷이든 센다. 그래서 클라이언트가 3초마다 NOOP 하트비트를 보낸다.
asio::awaitable<void> gateway_session::watchdog()
{
    // Poll at a quarter of the timeout: a silent connection is dropped at most 25% late, and no
    // timer has to be re-armed on every received packet.
    //
    // 타임아웃의 1/4마다 폴링한다. 조용한 연결은 기껏해야 25% 늦게 끊기고, 패킷을 받을 때마다
    // 타이머를 다시 걸 필요가 없다.
    const auto period = std::max(context_.session_timeout / 4, std::chrono::milliseconds(20));
    try
    {
        while (open_)
        {
            watchdog_timer_.expires_after(period);
            co_await watchdog_timer_.async_wait(asio::use_awaitable);
            if (open_ && std::chrono::steady_clock::now() - last_recv_ > context_.session_timeout)
            {
                close("timeout");
            }
        }
    }
    catch (const std::system_error&)
    {
        // timer cancelled by close()
        // close()가 타이머를 취소했다
    }
}

// First dispatch level: by packet type. The gateway keeps the tunnel table and moves DATA payloads without
// opening them.
//
// 첫 번째 디스패치 단계: 패킷 type으로. gateway는 터널 표를 관리하고 DATA 페이로드는 열지 않고 옮긴다.
void gateway_session::on_frame(const lpn::frame& f)
{
    switch (f.type)
    {
    case lpn::packet_type::connect:
    {
        on_connect(f.tunnel_id(), f.server_sid);
        break;
    }
    case lpn::packet_type::disconnect:
    {
        on_disconnect(f.tunnel_id(), f.server_sid);
        break;
    }
    case lpn::packet_type::data:
    {
        on_data(f);
        break;
    }
    case lpn::packet_type::heartbeat:
    {
        on_heartbeat(f);
        break;
    }
    default:
    {
        // failed / shift are server-to-client. Unknown packet types are ignored, not fatal:
        // new type_ values are the extension point.
        //
        // failed / shift는 서버에서 클라이언트로 가는 것이다. 모르는 패킷 type은 치명적이지 않고 무시한다.
        // 새 type_ 값이 확장 지점이다.
        server_log.warn("[session ", ctx_, "] ignored packet type ",
                        static_cast<int>(static_cast<std::uint8_t>(f.type)));
        break;
    }
    }
}

// Heartbeats carry no sid and need no tunnel. The reply mirrors the request; run() already
// refreshed last_recv_, which is the heartbeat's real purpose. The backends learn it too: one KEEPALIVE record per
// open tunnel, in the shard's next batch. An opening tunnel gets none, as design 6.5 says: its backend has not
// accepted the session yet.
//
// 하트비트는 sid가 없고 터널도 필요 없다. 응답은 요청을 그대로 비춘다. run()이 이미 last_recv_를
// 갱신했고, 그것이 하트비트의 진짜 목적이다. 뒷단도 그것을 안다. 열린 터널마다 KEEPALIVE 레코드 하나가 샤드의
// 다음 묶음으로 간다. 설계 6.5대로 열리는 중인 터널은 받지 않는다. 그 뒷단은 아직 세션을 받아들이지 않았다.
void gateway_session::on_heartbeat(const lpn::frame& f)
{
    for (std::size_t t = 0; t < tunnels_.size(); ++t)
    {
        if (tunnels_[t].st == tunnel_slot::state::open)
        {
            home_.to_backend(tunnels_[t].backend, link::control::keepalive, static_cast<std::uint8_t>(t), ctx_);
        }
    }
    switch (static_cast<lpn::heartbeat_command>(f.param))
    {
    case lpn::heartbeat_command::noop_req:
    {
        send_frame(lpn::make_heartbeat(lpn::heartbeat_command::noop_res));
        break;
    }
    case lpn::heartbeat_command::ping_req:
    {
        send_frame(lpn::make_heartbeat(lpn::heartbeat_command::ping_res));
        break;
    }
    default:
    {
        break; // responses and unknown opcodes need no reply / 응답과 모르는 opcode에는 답하지 않는다
    }
    }
}

// The tunnel opens toward the backend that pick() chooses. The gateway does not wait for the answer: DATA that
// follows goes in the same batch over the same connection, so the backend sees it after the CONNECT.
//
// 터널은 pick()이 고른 뒷단으로 열린다. gateway는 답을 기다리지 않는다. 뒤따르는 DATA는 같은 연결 위의 같은
// 묶음으로 가므로 뒷단은 CONNECT 다음에 그것을 본다.
bool gateway_session::open_tunnel(std::uint8_t tunnel_id, std::uint64_t requested_sid)
{
    const std::uint64_t backend = home_.backends().pick(tunnel_id, requested_sid);
    if (backend == 0)
    {
        server_log.warn("[session ", ctx_, "] no backend for tunnel ", static_cast<int>(tunnel_id), " sid ",
                        sid_text(requested_sid));
        send_frame(lpn::make_tunnel(tunnel_id, lpn::packet_type::failed, requested_sid));
        return false;
    }
    tunnels_[tunnel_id] = {backend, tunnel_slot::state::opening};
    home_.to_backend(backend, link::control::connect, tunnel_id, ctx_);
    server_log.debug("[session ", ctx_, "] tunnel ", static_cast<int>(tunnel_id), " opening -> ", sid_text(backend));
    return true;
}

// CONNECT on a tunnel that is already opening or open: an anycast or the current backend keeps it, and an open one
// is answered at once without telling the backend (an opening one gets its answer when the backend's comes).
// Another backend gets the tunnel: DISCONNECT to the old one, CONNECT to the new one.
//
// 이미 열리는 중이거나 열린 터널의 CONNECT: anycast나 지금의 뒷단이면 그대로 둔다. 열린 터널은 뒷단에 알리지 않고
// 바로 답한다(열리는 중인 터널은 뒷단의 답이 올 때 답을 받는다). 다른 뒷단이면 터널을 옮긴다. 예전 뒷단에
// DISCONNECT, 새 뒷단에 CONNECT.
void gateway_session::on_connect(std::uint8_t tunnel_id, std::uint64_t requested_sid)
{
    tunnel_slot& slot = tunnels_[tunnel_id];
    if (slot.st == tunnel_slot::state::closed)
    {
        open_tunnel(tunnel_id, requested_sid);
        return;
    }
    if (backend_table::is_anycast_for(tunnel_id, requested_sid) || requested_sid == slot.backend)
    {
        if (slot.st == tunnel_slot::state::open)
        {
            send_frame(lpn::make_tunnel(tunnel_id, lpn::packet_type::connect, slot.backend));
        }
        return;
    }

    const std::uint64_t backend = home_.backends().pick(tunnel_id, requested_sid);
    if (backend == 0)
    {
        // The tunnel stays where it is.
        // 터널은 그대로 둔다.
        server_log.warn("[session ", ctx_, "] no backend for tunnel ", static_cast<int>(tunnel_id), " sid ",
                        sid_text(requested_sid), "; it stays on ", sid_text(slot.backend));
        send_frame(lpn::make_tunnel(tunnel_id, lpn::packet_type::failed, requested_sid));
        return;
    }
    home_.to_backend(slot.backend, link::control::disconnect, tunnel_id, ctx_);
    server_log.info("[session ", ctx_, "] tunnel ", static_cast<int>(tunnel_id), " moves from ", sid_text(slot.backend),
                    " to ", sid_text(backend));
    slot = {backend, tunnel_slot::state::opening};
    home_.to_backend(backend, link::control::connect, tunnel_id, ctx_);
}

// Valid for the backend the tunnel is bound to, or for an anycast of the tunnel (the client may not have the
// backend's sid yet while the tunnel opens), so a stale DISCONNECT naming another backend cannot close it.
//
// 터널이 바인딩된 뒷단, 또는 그 터널의 anycast에 유효하다(터널이 열리는 동안 클라이언트는 아직 뒷단의 sid를 모를
// 수 있다). 그래서 다른 뒷단을 가리키는 오래된 DISCONNECT는 터널을 닫을 수 없다.
void gateway_session::on_disconnect(std::uint8_t tunnel_id, std::uint64_t server_sid)
{
    tunnel_slot& slot = tunnels_[tunnel_id];
    if (slot.st == tunnel_slot::state::closed ||
        (server_sid != slot.backend && !backend_table::is_anycast_for(tunnel_id, server_sid)))
    {
        server_log.warn("[session ", ctx_, "] disconnect ignored: tunnel ", static_cast<int>(tunnel_id),
                        " is not bound to ", sid_text(server_sid));
        return;
    }
    const std::uint64_t backend = slot.backend;
    slot = {};
    home_.to_backend(backend, link::control::disconnect, tunnel_id, ctx_);
    send_frame(lpn::make_tunnel(tunnel_id, lpn::packet_type::disconnect, backend));
    server_log.info("[session ", ctx_, "] tunnel ", static_cast<int>(tunnel_id), " closed");
}

// DATA goes to the tunnel's backend; the packet's sid is not looked at. The first DATA on a closed tunnel opens it
// with that sid. The decoder already guaranteed tunnel_id() < TUNNEL_COUNT, so indexing tunnels_ is safe.
//
// DATA는 터널의 뒷단으로 간다. 패킷의 sid는 보지 않는다. 닫힌 터널의 첫 DATA는 그 sid로 터널을 연다.
// 디코더가 이미 tunnel_id() < TUNNEL_COUNT를 보장했으므로 tunnels_ 인덱싱은 안전하다.
void gateway_session::on_data(const lpn::frame& f)
{
    if (f.payload.empty())
    {
        return; // zero-length DATA is a liveness refresh / 길이 0인 DATA는 생존 갱신이다
    }
    // A payload too short for a msgid is the one check the gateway makes on it: a length, not parsing.
    // msgid도 담지 못하는 페이로드는 gateway가 하는 유일한 검사다. 파싱이 아니라 길이 검사다.
    if (f.payload.size() < lpn::MSGID_SIZE)
    {
        close("payload too short");
        return;
    }
    const std::uint8_t t = f.tunnel_id();
    if (tunnels_[t].st == tunnel_slot::state::closed && !open_tunnel(t, f.server_sid))
    {
        return;
    }
    home_.to_backend(tunnels_[t].backend, link::control::data, t, ctx_, f.payload);
}

bool gateway_session::accepts_record(const char* what, std::uint64_t backend, std::uint8_t tunnel_id) const
{
    if (bound_to(tunnel_id, backend))
    {
        return true;
    }
    server_log.debug("[session ", ctx_, "] ignored a ", what, " from ", sid_text(backend), " for tunnel ",
                     static_cast<int>(tunnel_id));
    return false;
}

void gateway_session::on_backend_connect(std::uint64_t backend, std::uint8_t tunnel_id)
{
    if (!accepts_record("CONNECT", backend, tunnel_id))
    {
        return;
    }
    if (tunnels_[tunnel_id].st != tunnel_slot::state::opening)
    {
        server_log.debug("[session ", ctx_, "] ignored a CONNECT from ", sid_text(backend), " for tunnel ",
                         static_cast<int>(tunnel_id), ": already open");
        return;
    }
    tunnels_[tunnel_id].st = tunnel_slot::state::open;
    send_frame(lpn::make_tunnel(tunnel_id, lpn::packet_type::connect, backend));
    server_log.info("[session ", ctx_, "] tunnel ", static_cast<int>(tunnel_id), " open -> ", sid_text(backend));
}

void gateway_session::on_backend_data(std::uint64_t backend, std::uint8_t tunnel_id, std::span<const char> payload)
{
    if (!accepts_record("DATA", backend, tunnel_id))
    {
        return;
    }
    lpn::shared_buffer buf;
    try
    {
        buf = lpn::make_shared_buffer(lpn::make_tunnel(tunnel_id, lpn::packet_type::data, backend, payload));
    }
    catch (const lpn::protocol_error& e)
    {
        server_log.error("[session ", ctx_, "] dropped a DATA from ", sid_text(backend), ": ", e.what());
        return;
    }
    send(std::move(buf));
}

// The slot is cleared before the frame is queued: send() may close the session (queue overflow), and close() must
// not send this tunnel a DISCONNECT record.
//
// 프레임을 큐에 넣기 전에 slot을 비운다. send()가 세션을 닫을 수 있고(큐 초과), close()가 이 터널에 DISCONNECT
// 레코드를 보내서는 안 된다.
void gateway_session::end_tunnel(std::uint8_t tunnel_id, lpn::packet_type reply, std::string_view why)
{
    const std::uint64_t backend = tunnels_[tunnel_id].backend;
    tunnels_[tunnel_id] = {};
    server_log.info("[session ", ctx_, "] tunnel ", static_cast<int>(tunnel_id), " closed by ", sid_text(backend), ": ",
                    why);
    send_frame(lpn::make_tunnel(tunnel_id, reply, backend));
}

void gateway_session::on_backend_disconnect(std::uint64_t backend, std::uint8_t tunnel_id)
{
    if (accepts_record("DISCONNECT", backend, tunnel_id))
    {
        end_tunnel(tunnel_id, lpn::packet_type::disconnect, "DISCONNECT");
    }
}

void gateway_session::on_backend_failed(std::uint64_t backend, std::uint8_t tunnel_id)
{
    if (!accepts_record("FAILED", backend, tunnel_id))
    {
        return;
    }
    if (tunnels_[tunnel_id].st == tunnel_slot::state::opening)
    {
        end_tunnel(tunnel_id, lpn::packet_type::failed, "FAILED");
        return;
    }
    // The backend already accepted this tunnel, so the client knows it as open: close it as DISCONNECT would.
    // 뒷단이 이미 이 터널을 받아들였으므로 클라이언트는 열린 터널로 안다. DISCONNECT처럼 닫는다.
    server_log.warn("[session ", ctx_, "] FAILED from ", sid_text(backend), " for open tunnel ",
                    static_cast<int>(tunnel_id), ": taken as DISCONNECT");
    end_tunnel(tunnel_id, lpn::packet_type::disconnect, "FAILED on an open tunnel");
}

void gateway_session::on_backend_close(std::uint64_t backend, std::uint8_t tunnel_id)
{
    if (!accepts_record("CLOSE", backend, tunnel_id))
    {
        return;
    }
    // The backend already dropped this tunnel; close() tells the backends of the others.
    // 뒷단은 이미 이 터널을 버렸다. close()가 나머지 터널의 뒷단에 알린다.
    tunnels_[tunnel_id] = {};
    close("CLOSE from " + sid_text(backend) + " on tunnel " + std::to_string(tunnel_id));
}

void gateway_session::on_backend_down(std::uint64_t backend)
{
    for (std::size_t t = 0; t < tunnels_.size() && open_; ++t)
    {
        const tunnel_slot slot = tunnels_[t];
        if (slot.st == tunnel_slot::state::closed || slot.backend != backend)
        {
            continue;
        }
        const auto reply =
            slot.st == tunnel_slot::state::open ? lpn::packet_type::disconnect : lpn::packet_type::failed;
        end_tunnel(static_cast<std::uint8_t>(t), reply, "backend down");
    }
}

// Encodes once and hands the bytes to the queue. For a frame to one session; a MULTICAST encodes
// once in the shard and shares the buffer (gateway_shard::on_multicast).
//
// 한 번 인코딩해서 바이트를 큐에 넘긴다. 한 세션에 대한 프레임용이다. MULTICAST는 샤드가
// 한 번 인코딩해서 버퍼를 공유한다 (gateway_shard::on_multicast).
void gateway_session::send_frame(const lpn::frame& f)
{
    send(lpn::make_shared_buffer(f));
}

// Queue a packet for sending. Writes are serialised through the queue because asio allows only
// one async_write in flight per socket. The write does not start here: the session joins the
// shard's flush list, so every frame queued before the flush runs goes out in one write.
//
// 패킷을 송신 큐에 넣는다. asio는 소켓당 async_write를 하나만 허용하므로 쓰기는 큐로 직렬화한다.
// 쓰기는 여기서 시작하지 않는다: 세션이 샤드의 flush 목록에 들어가고, flush가 돌기 전에 쌓인 모든
// 프레임이 쓰기 한 번으로 나간다.
void gateway_session::send(lpn::shared_buffer buf)
{
    if (!open_)
    {
        return;
    }
    // A client that cannot keep up with what it is sent (a slow reader in a busy broadcast) would
    // otherwise grow the queue without bound. Drop it instead. A full queue with no write in flight only
    // means the flush has not run yet: it is posted behind the handlers already queued, and a burst of
    // broadcasts in one shard can fill the queue first. Write now, and drop the client only if the
    // queue is still full, that is if its socket has no room.
    //
    // 받는 속도를 따라오지 못하는 클라이언트(바쁜 브로드캐스트의 느린 수신자)는 그냥 두면 큐를
    // 한없이 키운다. 대신 끊는다. 진행 중인 쓰기가 없는데 큐가 찼다면 flush가 아직 돌지 않았을 뿐이다.
    // flush는 이미 쌓인 핸들러들 뒤에 post되므로, 한 샤드에 브로드캐스트가 몰리면 큐가 먼저 찰 수 있다.
    // 지금 쓰고, 그래도 큐가 차 있으면(소켓에 자리가 없으면) 끊는다.
    const auto full = [&]
    {
        return queued_bytes_ + buf->size() > MAX_SEND_QUEUE_BYTES || send_queue_.size() >= MAX_SEND_QUEUE_FRAMES;
    };
    if (full() && !writing_)
    {
        start_write();
        if (!open_)
        {
            return;
        }
    }
    if (full())
    {
        close("send queue overflow");
        return;
    }
    queued_bytes_ += buf->size();
    send_queue_.push_back(std::move(buf));
    // While a write is in flight its completion picks the new frame up; otherwise wait for the flush.
    // 쓰기가 진행 중이면 그 완료가 새 프레임을 가져간다. 아니면 flush를 기다린다.
    if (!writing_ && !flush_pending_)
    {
        flush_pending_ = true;
        home_.want_flush(shared_from_this());
    }
}

void gateway_session::flush()
{
    flush_pending_ = false;
    if (open_ && !writing_ && !send_queue_.empty())
    {
        start_write();
    }
}

// Takes up to MAX_WRITE_BATCH queued frames and writes them in one async_write (one writev). One
// write per frame made the send() system call the largest cost in a busy broadcast (48% of server
// CPU in a profile). Frames in flight are out of the queue, so they do not count against the
// queue limits; batch_ owns them until the write completes, because close() may clear the queue
// meanwhile.
//
// Writing right inside send() instead of at the flush was tried: the sending thread then wrote to
// every recipient itself, one frame per write, and the server delivered half as much.
//
// 큐에서 최대 MAX_WRITE_BATCH 프레임을 꺼내 async_write 한 번(writev 한 번)으로 쓴다. 프레임마다
// 쓰기 한 번이면 바쁜 브로드캐스트에서 send() 시스템 콜이 가장 큰 비용이었다 (프로파일에서 서버
// CPU의 48%). 전송 중인 프레임은 큐 밖에 있어 큐 한도에 세지 않는다. close()가 그 사이에
// 큐를 비울 수 있으므로 쓰기가 끝날 때까지 batch_가 그것을 소유한다.
//
// flush 대신 send() 안에서 바로 쓰는 방법도 시도했다. 그러자 보낸 스레드가 모든 수신자에게 직접,
// 쓰기 한 번에 프레임 하나씩 썼고, 서버가 전달한 양은 절반이었다.
void gateway_session::start_write()
{
    writing_ = true;
    batch_.clear();
    views_.clear();
    while (!send_queue_.empty() && batch_.size() < MAX_WRITE_BATCH)
    {
        queued_bytes_ -= send_queue_.front()->size();
        batch_.push_back(std::move(send_queue_.front()));
        send_queue_.pop_front();
    }
    for (const auto& b : batch_)
    {
        views_.push_back(asio::buffer(*b));
    }
    write_views();
}

void gateway_session::write_views()
{
    // A write to a socket with room in its buffer finishes inside the call. By default asio then
    // posts the completion; the immediate executor runs on_write() right here instead. Recursion
    // stays shallow: nothing else runs on this thread meanwhile, so it ends within
    // MAX_SEND_QUEUE_FRAMES / MAX_WRITE_BATCH writes. A retry starts from the timer, not from here.
    //
    // 소켓 버퍼에 자리가 있으면 쓰기는 호출 안에서 끝난다. asio는 기본적으로 그 완료를 post한다.
    // 즉시 완료 실행기는 대신 on_write()를 이 자리에서 실행한다. 재귀는 얕다: 그동안 이 스레드에서
    // 다른 것이 돌지 않으므로 MAX_SEND_QUEUE_FRAMES / MAX_WRITE_BATCH번 쓰기 안에 끝난다. 재시도는 여기가
    // 아니라 타이머에서 시작한다.
    asio::async_write(socket_, views_,
                      asio::bind_immediate_executor(executor(),
                                                    [self = shared_from_this()](std::error_code ec, std::size_t n)
                                                    {
                                                        self->on_write(ec, n);
                                                    }));
}

void gateway_session::on_write(std::error_code ec, std::size_t written)
{
    writing_ = false;
    // ENOBUFS is a shortage of kernel memory, not a broken connection, and asio has no readiness
    // event to wait for, so the session waits itself.
    //
    // ENOBUFS는 연결이 깨진 것이 아니라 커널 메모리가 모자란 것이다. asio에는 기다릴 준비 완료
    // 이벤트가 없으므로 세션이 직접 기다린다.
    if (ec == asio::error::no_buffer_space && open_)
    {
        retry_write(written);
        return;
    }
    if (ec)
    {
        // aborted = close() cancelled the write
        // aborted = close()가 쓰기를 취소했다
        if (ec != asio::error::operation_aborted)
        {
            close(describe(ec));
        }
        return;
    }
    retry_since_.reset();
    home_.count_write(batch_.size());
    // Frames queued while the write was in flight have waited long enough: write them now.
    // 쓰기가 진행되는 동안 쌓인 프레임은 충분히 기다렸다. 지금 쓴다.
    if (open_ && !send_queue_.empty())
    {
        start_write();
    }
}

void gateway_session::retry_write(std::size_t written)
{
    // The failed write may have sent part of the batch. Sending those bytes again would corrupt the
    // stream, so drop them from the views and keep only the rest.
    //
    // 실패한 쓰기가 묶음의 일부를 이미 보냈을 수 있다. 그 바이트를 다시 보내면 스트림이 깨지므로
    // 뷰에서 빼고 나머지만 남긴다.
    auto done = views_.begin();
    while (done != views_.end() && written >= done->size())
    {
        written -= done->size();
        ++done;
    }
    views_.erase(views_.begin(), done);
    if (written > 0)
    {
        views_.front() += written;
    }
    if (views_.empty())
    {
        on_write({}, 0);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (!retry_since_)
    {
        retry_since_ = now;
        server_log.debug("[session ", ctx_, "] write: no buffer space, retrying");
    }
    else if (now - *retry_since_ > WRITE_RETRY_LIMIT)
    {
        close("no buffer space");
        return;
    }

    // Until the retry runs, send() only queues and flush() does nothing.
    // 재시도가 돌 때까지 send()는 큐에 넣기만 하고 flush()는 아무것도 하지 않는다.
    writing_ = true;
    retry_timer_.expires_after(WRITE_RETRY_DELAY);
    retry_timer_.async_wait(
        [self = shared_from_this()](std::error_code ec)
        {
            // cancelled = close()
            // 취소됨 = close()
            if (!ec && self->open_)
            {
                self->write_views();
            }
        });
}

// Tears the connection down exactly once. Every tunnel that is opening or open gets a DISCONNECT record, so its
// backend removes the session. Cancelling the socket and the timers makes the pending async operations of run(),
// watchdog(), a write in flight and a write retry complete with operation_aborted, so they end and release their
// `self` references; removing the shard's map entry releases the last one. The tunnel table is cleared so a late
// record cannot be delivered.
//
// 연결을 정확히 한 번 내린다. 열리는 중이거나 열린 모든 터널에 DISCONNECT 레코드를 보내서 그 뒷단이 세션을 지운다.
// 소켓과 타이머들을 취소하면 run(), watchdog(), 진행 중인 쓰기, 쓰기 재시도의 대기 중인 비동기 작업이
// operation_aborted로 완료되고, 그것들이 끝나며 `self` 참조를 놓는다. 샤드의 맵 항목을 지우면 마지막 참조가
// 풀린다. 늦게 온 레코드가 전달되지 않도록 터널 표를 비운다.
void gateway_session::close(std::string_view reason)
{
    if (!open_)
    {
        return;
    }
    open_ = false;

    for (std::size_t t = 0; t < tunnels_.size(); ++t)
    {
        if (tunnels_[t].st != tunnel_slot::state::closed)
        {
            home_.to_backend(tunnels_[t].backend, link::control::disconnect, static_cast<std::uint8_t>(t), ctx_);
        }
    }
    tunnels_.fill({});

    std::error_code ec;
    watchdog_timer_.cancel();
    retry_timer_.cancel();
    socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
    socket_.close(ec);
    send_queue_.clear();
    queued_bytes_ = 0;
    server_log.info("[session ", ctx_, "] closed: ", reason);
    home_.remove(ctx_);
}

} // namespace wirecore
