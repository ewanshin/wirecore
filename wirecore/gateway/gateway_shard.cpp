#include "wirecore/gateway/gateway_shard.h"

#include <utility>

#include "wirecore/gateway/gateway_session.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/lpn/frame.h"
#include "wirecore/lpn/sid.h"

namespace wirecore
{

namespace
{

std::string sid_text(std::uint64_t sid)
{
    return lpn::sid::from_value(sid).to_string();
}

const char* control_name(link::control c)
{
    switch (c)
    {
    case link::control::connect:
    {
        return "CONNECT";
    }
    case link::control::disconnect:
    {
        return "DISCONNECT";
    }
    case link::control::data:
    {
        return "DATA";
    }
    case link::control::failed:
    {
        return "FAILED";
    }
    case link::control::keepalive:
    {
        return "KEEPALIVE";
    }
    case link::control::multicast:
    {
        return "MULTICAST";
    }
    case link::control::close:
    {
        return "CLOSE";
    }
    }
    return "?";
}

} // namespace

gateway_shard::gateway_shard(std::atomic<std::size_t>& live, std::size_t index, const std::vector<link_peer>& backends)
    : live_(live),
      index_(index),
      backends_(backends)
{}

void gateway_shard::set_sender(link_sender sender)
{
    sender_ = std::move(sender);
}

// A slot is 24 bits and starts at 1. One in use is skipped, so a ctx is handed out again only after the counter
// has gone round all 16M slots: a record for a closed ctx finds no session, not a newer one.
//
// slot은 24비트이고 1에서 시작한다. 쓰는 중인 것은 건너뛴다. 그래서 ctx는 카운터가 1600만 slot을 한 바퀴 돈 뒤에야
// 다시 나간다. 닫힌 ctx의 레코드는 더 새로운 세션이 아니라 세션 없음을 만난다.
std::uint32_t gateway_shard::next_ctx()
{
    const auto shard_bits = static_cast<std::uint32_t>(index_) << CTX_SHARD_SHIFT;
    for (;;)
    {
        last_slot_ = (last_slot_ & CTX_SLOT_MASK) == CTX_SLOT_MASK ? 1 : last_slot_ + 1;
        const std::uint32_t ctx = shard_bits | last_slot_;
        if (sessions_.find(ctx) == sessions_.end())
        {
            return ctx;
        }
    }
}

void gateway_shard::add(std::shared_ptr<gateway_session> s)
{
    const std::uint32_t ctx = next_ctx();
    sessions_.emplace(ctx, s);
    s->start(ctx);
}

// The session is gone from the count at once. Its map entry, the last strong reference, goes now
// or, inside a loop over the map, right after that loop.
//
// 세션은 즉시 수에서 빠진다. 마지막 강한 참조인 맵 항목은 지금, 또는 맵을 도는 루프 안이면 그 루프
// 직후에 빠진다.
void gateway_shard::remove(std::uint32_t ctx)
{
    live_.fetch_sub(1, std::memory_order_relaxed);
    if (iterating_)
    {
        removed_.push_back(ctx);
    }
    else
    {
        sessions_.erase(ctx);
    }
}

gateway_session* gateway_shard::find(std::uint32_t ctx)
{
    const auto it = sessions_.find(ctx);
    if (it == sessions_.end() || !it->second->is_open())
    {
        return nullptr;
    }
    return it->second.get();
}

void gateway_shard::drop_removed()
{
    for (const auto ctx : removed_)
    {
        sessions_.erase(ctx);
    }
    removed_.clear();
}

void gateway_shard::close_all_local()
{
    iterating_ = true;
    for (const auto& [ctx, s] : sessions_)
    {
        s->close("server shutdown");
    }
    iterating_ = false;
    drop_removed();
    flush_backends();
}

// Posting from the shard's own thread to its own io_context wakes no other thread. The post goes
// behind the handlers already queued, so the broadcasts that arrived together are flushed together.
//
// 샤드 자신의 스레드에서 자신의 io_context로 post하면 다른 스레드를 깨우지 않는다. post는 이미 쌓인
// 핸들러들 뒤에 들어가므로, 함께 도착한 브로드캐스트는 함께 flush된다.
void gateway_shard::want_flush(std::shared_ptr<gateway_session> s)
{
    dirty_.push_back(std::move(s));
    request_flush();
}

void gateway_shard::request_flush()
{
    if (flush_posted_)
    {
        return;
    }
    flush_posted_ = true;
    asio::post(io_,
               [this]
               {
                   flush();
               });
}

// The list is swapped out first: a write that fails closes its session, and nothing here may
// assume dirty_ stays the same across a call into a session. A closing session appends DISCONNECT records, so the
// backend batches go after the sessions.
//
// 목록을 먼저 바꿔 꺼낸다. 실패한 쓰기는 세션을 닫으며, 세션을 호출하는 동안 dirty_가 그대로라고
// 가정하면 안 된다. 닫히는 세션은 DISCONNECT 레코드를 덧붙이므로 뒷단 묶음은 세션 다음에 보낸다.
void gateway_shard::flush()
{
    flush_posted_ = false;
    std::vector<std::shared_ptr<gateway_session>> ready;
    ready.swap(dirty_);
    for (const auto& s : ready)
    {
        s->flush();
    }
    // keep the capacity for the next round
    // 다음 차례를 위해 용량을 남긴다
    ready.clear();
    if (dirty_.empty())
    {
        dirty_.swap(ready);
    }
    flush_backends();
}

// One link_sender::send per backend that has records. The sender takes the buffer without copying it, so the next
// records start a new one.
//
// 레코드가 있는 뒷단마다 link_sender::send 한 번. sender는 버퍼를 복사하지 않고 가져가므로 다음 레코드는 새
// 버퍼에서 시작한다.
void gateway_shard::flush_backends()
{
    for (auto& [backend, batch] : batches_)
    {
        send_batch(backend, batch);
    }
}

void gateway_shard::send_batch(std::uint64_t backend, std::vector<char>& batch)
{
    if (batch.empty())
    {
        return;
    }
    // A backend never up here has no entry. Generations start at 1, so the link thread drops a batch stamped 0.
    // 여기서 살아난 적 없는 뒷단은 항목이 없다. generation은 1에서 시작하므로 link 스레드는 0이 찍힌 묶음을 버린다.
    const auto it = generations_.find(backend);
    sender_.send(backend, it == generations_.end() ? 0 : it->second, std::move(batch));
    batch = {};
}

// MAX_BATCH_BYTES is a flush point, not a cap: the batch goes before a record that would take it past the limit,
// and a record larger than the limit goes alone.
//
// MAX_BATCH_BYTES는 상한이 아니라 flush 지점이다. 묶음은 한도를 넘기게 할 레코드 앞에서 나가고, 한도보다 큰
// 레코드는 혼자 나간다.
void gateway_shard::to_backend(std::uint64_t backend, link::control c, std::uint8_t tunnel, std::uint32_t ctx,
                               std::span<const char> payload)
{
    std::vector<char>& batch = batches_[backend];
    if (!batch.empty() && batch.size() + link::client_record_size(payload.size()) > link::MAX_BATCH_BYTES)
    {
        send_batch(backend, batch);
    }
    link::append_client(batch, c, tunnel, ctx, payload);
    if (batch.size() >= link::MAX_BATCH_BYTES)
    {
        send_batch(backend, batch);
        return;
    }
    request_flush();
}

// send() closes a session whose queue overflows, so the map entries of the sessions closed here wait until the
// whole batch is handled, like a loop over the sessions.
//
// send()는 큐가 넘친 세션을 닫는다. 그래서 여기서 닫힌 세션의 맵 항목은 세션을 도는 루프처럼 묶음 전체를 처리한
// 뒤에 지운다.
void gateway_shard::on_link_batch(std::uint64_t backend, std::span<const char> batch)
{
    iterating_ = true;
    try
    {
        link::for_each_record(batch,
                              [&](const link::record& r)
                              {
                                  on_record(backend, r);
                              });
    }
    catch (const link::protocol_error& e)
    {
        // gateway_link built this batch, so this is a bug; it must not end the shard thread.
        // 이 묶음은 gateway_link가 만들었으므로 버그다. 샤드 스레드를 끝내서는 안 된다.
        server_log.error("[gateway] bad batch from the link thread: ", e.what());
    }
    iterating_ = false;
    drop_removed();
}

void gateway_shard::on_record(std::uint64_t backend, const link::record& r)
{
    if (r.tunnel >= lpn::TUNNEL_COUNT)
    {
        server_log.debug("[gateway] ignored a ", control_name(r.c), " from ", sid_text(backend), " with tunnel ",
                         static_cast<unsigned>(r.tunnel));
        return;
    }
    if (r.c == link::control::multicast)
    {
        on_multicast(backend, r);
        return;
    }

    gateway_session* s = find(r.ctx);
    if (s == nullptr)
    {
        server_log.debug("[gateway] ignored a ", control_name(r.c), " from ", sid_text(backend), " for ctx ", r.ctx,
                         ": no session");
        return;
    }
    switch (r.c)
    {
    case link::control::connect:
    {
        s->on_backend_connect(backend, r.tunnel);
        break;
    }
    case link::control::data:
    {
        s->on_backend_data(backend, r.tunnel, r.payload);
        break;
    }
    case link::control::disconnect:
    {
        s->on_backend_disconnect(backend, r.tunnel);
        break;
    }
    case link::control::failed:
    {
        s->on_backend_failed(backend, r.tunnel);
        break;
    }
    case link::control::close:
    {
        s->on_backend_close(backend, r.tunnel);
        break;
    }
    case link::control::keepalive:
    case link::control::multicast:
    {
        // KEEPALIVE goes from the gateway to a backend only (design 6.3); MULTICAST was handled above.
        // KEEPALIVE는 gateway에서 뒷단으로만 간다(설계 6.3). MULTICAST는 위에서 처리했다.
        server_log.debug("[gateway] ignored a ", control_name(r.c), " from ", sid_text(backend), " for ctx ", r.ctx);
        break;
    }
    }
}

void gateway_shard::on_backend_up(std::uint64_t backend, std::uint32_t generation)
{
    generations_[backend] = generation;
    backends_.set_alive(backend, true);
}

// Before the tunnels close, so a client that reopens at once is not sent to the dead backend again. A session
// closed meanwhile (send queue overflow) leaves the map after the loop. The records still waiting for the backend
// name tunnels of the connection that ended, so they are dropped, not sent to its next one. Batches already handed
// to the sender carry the old generation, which the link thread drops.
//
// 터널을 닫기 전에 한다. 그래서 곧바로 다시 여는 클라이언트를 죽은 뒷단으로 다시 보내지 않는다. 그 사이에 닫힌
// 세션(송신 큐 초과)은 루프가 끝난 뒤 맵에서 빠진다. 그 뒷단을 아직 기다리는 레코드는 끝난 연결의 터널을
// 가리키므로 다음 연결로 보내지 않고 버린다. 이미 sender에 넘긴 묶음은 옛 generation을 달고 있어 link 스레드가
// 버린다.
void gateway_shard::on_backend_down(std::uint64_t backend)
{
    backends_.set_alive(backend, false);
    iterating_ = true;
    for (const auto& [ctx, s] : sessions_)
    {
        if (s->is_open())
        {
            s->on_backend_down(backend);
        }
    }
    iterating_ = false;
    drop_removed();
    if (const auto it = batches_.find(backend); it != batches_.end() && !it->second.empty())
    {
        server_log.debug("[gateway] dropped ", it->second.size(), " bytes queued for ", sid_text(backend),
                         ": it went down");
        it->second.clear();
    }
}

// One LPN DATA frame for every recipient on this shard: encoded once, the buffer shared. Each recipient is checked
// alone; a stale one is skipped and the rest still get it.
//
// 이 샤드의 모든 수신자에게 LPN DATA 프레임 하나: 한 번 인코딩하고 버퍼를 공유한다. 수신자마다 따로 확인한다.
// 오래된 수신자는 건너뛰고 나머지는 그래도 받는다.
void gateway_shard::on_multicast(std::uint64_t backend, const link::record& r)
{
    lpn::shared_buffer buf;
    std::size_t stale = 0;
    for (std::size_t i = 0; i < r.count; ++i)
    {
        const std::uint32_t ctx = r.multicast_ctx(i);
        gateway_session* s = find(ctx);
        if (s == nullptr || !s->bound_to(r.tunnel, backend))
        {
            ++stale;
            continue;
        }
        if (!buf)
        {
            try
            {
                buf = lpn::make_shared_buffer(lpn::make_tunnel(r.tunnel, lpn::packet_type::data, backend, r.payload));
            }
            catch (const lpn::protocol_error& e)
            {
                server_log.error("[gateway] dropped a MULTICAST from ", sid_text(backend), ": ", e.what());
                return;
            }
        }
        s->send(buf);
    }
    if (stale != 0)
    {
        server_log.debug("[gateway] MULTICAST from ", sid_text(backend), " on tunnel ", static_cast<unsigned>(r.tunnel),
                         ": skipped ", stale, " of ", r.count, " recipients");
    }
}

} // namespace wirecore
