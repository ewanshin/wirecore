#include "wirecore/backend/backend_shard.h"

#include <algorithm>
#include <cassert>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

#include "wirecore/link/wire.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/lpn/sid.h"

namespace wirecore
{

namespace
{

std::string sid_text(std::uint64_t sid)
{
    return lpn::sid::from_value(sid).to_string();
}

// The sweep looks at every session, so it runs only every quarter of the timeout or of the linger time, and at least
// once a second.
//
// sweep은 모든 세션을 보므로 timeout이나 linger 시간의 4분의 1마다만, 그리고 적어도 1초에 한 번 돈다.
std::chrono::milliseconds sweep_every(std::chrono::milliseconds session_timeout, std::chrono::milliseconds linger)
{
    std::chrono::milliseconds every = std::min(session_timeout / 4, std::chrono::milliseconds(1000));
    if (linger > std::chrono::milliseconds::zero())
    {
        every = std::min(every, linger / 4);
    }
    return std::max(every, std::chrono::milliseconds(1));
}

} // namespace

backend_shard::backend_shard(std::size_t index, std::chrono::milliseconds session_timeout,
                             std::chrono::milliseconds linger, std::unique_ptr<shard_service> service)
    : expiry_(io_),
      index_(index),
      linger_(linger),
      sweep_interval_(sweep_every(session_timeout, linger)),
      service_(std::move(service)),
      sessions_(session_timeout)
{}

void backend_shard::set_sender(link_sender sender)
{
    sender_ = std::move(sender);
}

void backend_shard::count_changed()
{
    count_.store(sessions_.size() + detached_.size(), std::memory_order_relaxed);
}

// ---- records from the link thread ----

void backend_shard::on_link_batch(std::uint64_t gateway, std::span<const char> batch)
{
    ++stats_.batches_in;
    if (closed_)
    {
        return;
    }
    // Parse first, then dispatch, so the catch covers only the parse: an exception from a service callback is not
    // caught here (shard_service.h). A bad record drops the rest of the batch; the records before it still run.
    //
    // 먼저 파싱하고 그다음 분배한다. 그래서 catch는 파싱만 덮는다. 서비스 콜백의 예외는 여기서 잡지 않는다
    // (shard_service.h). 잘못된 레코드는 묶음의 나머지를 버린다. 그 앞의 레코드는 그대로 처리한다.
    parsed_.clear();
    std::optional<std::string> bad;
    try
    {
        link::for_each_record(batch,
                              [&](const link::record& r)
                              {
                                  parsed_.push_back(r);
                              });
    }
    catch (const link::protocol_error& e)
    {
        bad = e.what();
    }
    stats_.records_in += parsed_.size();
    for (const link::record& r : parsed_)
    {
        on_record(gateway, r);
    }
    if (bad)
    {
        // backend_server built this batch, so this is a bug; it must not end the shard thread.
        // 이 묶음은 backend_server가 만들었으므로 버그다. 샤드 스레드를 끝내서는 안 된다.
        server_log.error("[backend] shard ", index_, ": bad batch from the link thread: ", *bad);
    }
}

void backend_shard::on_record(std::uint64_t gateway, const link::record& r)
{
    const session_key k{gateway, r.tunnel, r.ctx};
    switch (r.c)
    {
    case link::control::connect:
    {
        open(k);
        break;
    }
    case link::control::data:
    {
        if (std::unique_ptr<service_session>* s = sessions_.find(k))
        {
            service_->on_data(*this, k, s->get(), r.payload);
        }
        else
        {
            reply(k, link::control::disconnect);
        }
        break;
    }
    case link::control::keepalive:
    {
        if (sessions_.find(k) == nullptr)
        {
            reply(k, link::control::disconnect);
        }
        break;
    }
    case link::control::disconnect:
    {
        if (linger_ > std::chrono::milliseconds::zero())
        {
            detach(k);
        }
        else
        {
            end(k, close_reason::disconnect);
        }
        break;
    }
    default:
    {
        // backend_server passes on only the four controls above.
        // backend_server는 위의 네 control만 넘긴다.
        server_log.debug("[backend] shard ", index_, ": ignored control ", static_cast<unsigned>(r.c), " from ",
                         sid_text(gateway));
        break;
    }
    }
}

// The answer is queued first, so it goes out before anything on_open sends for the session. The session is in the
// table before on_open runs; on_open may close it, so the result is stored only if it is still there.
//
// 답을 먼저 큐에 넣는다. 그래서 on_open이 그 세션에 보내는 어떤 것보다 먼저 나간다. 세션은 on_open이 돌기 전에 표에
// 있다. on_open이 그것을 닫을 수 있으므로 결과는 세션이 아직 있을 때만 보관한다.
void backend_shard::open(const session_key& k)
{
    if (reattach(k))
    {
        return;
    }
    end(k, close_reason::replaced);
    reply(k, link::control::connect);
    sessions_.open(k);
    count_changed();
    std::unique_ptr<service_session> made = service_->on_open(*this, k);
    if (std::unique_ptr<service_session>* slot = sessions_.find(k))
    {
        *slot = std::move(made);
    }
}

// Out of the table before on_close, so whatever the service calls from on_close finds no session k.
// on_close 전에 표에서 꺼낸다. 그래서 서비스가 on_close에서 무엇을 부르든 세션 k는 없다.
bool backend_shard::end(const session_key& k, close_reason why)
{
    std::optional<std::unique_ptr<service_session>> taken = sessions_.take(k);
    if (!taken)
    {
        return false;
    }
    count_changed();
    service_->on_close(*this, k, taken->get(), why);
    return true;
}

// ---- detached sessions ----

// In the detached table before on_detach, so what the service calls from on_detach finds the session detached.
// on_detach 전에 detach 표에 넣는다. 그래서 서비스가 on_detach에서 무엇을 부르든 세션은 detach된 상태다.
void backend_shard::detach(const session_key& k)
{
    std::optional<std::unique_ptr<service_session>> taken = sessions_.take(k);
    if (!taken)
    {
        return;
    }
    // open() reattaches a detached key, so no key is in both tables.
    // open()은 detach된 키를 다시 붙이므로 두 표에 같이 있는 키는 없다.
    const auto [slot, inserted] = detached_.try_emplace(k);
    assert(inserted);
    if (!inserted)
    {
        server_log.error("[backend] shard ", index_, ": a session of ", sid_text(k.gateway), " was already detached");
        count_changed();
        service_->on_close(*this, k, taken->get(), close_reason::replaced);
        return;
    }
    service_session* s = taken->get();
    slot->second = {std::move(*taken), std::chrono::steady_clock::now() + linger_};
    service_->on_detach(*this, k, s);
}

bool backend_shard::reattach(const session_key& k)
{
    const auto it = detached_.find(k);
    if (it == detached_.end())
    {
        return false;
    }
    std::unique_ptr<service_session> session = std::move(it->second.session);
    detached_.erase(it);
    service_session* s = session.get();
    reply(k, link::control::connect);
    *sessions_.open(k) = std::move(session);
    service_->on_reattach(*this, k, s);
    return true;
}

bool backend_shard::end_detached(const session_key& k, close_reason why)
{
    const auto it = detached_.find(k);
    if (it == detached_.end())
    {
        return false;
    }
    const std::unique_ptr<service_session> session = std::move(it->second.session);
    detached_.erase(it);
    count_changed();
    service_->on_close(*this, k, session.get(), why);
    return true;
}

template <class Pred>
std::vector<std::pair<session_key, std::unique_ptr<service_session>>> backend_shard::take_detached(Pred pick)
{
    std::vector<std::pair<session_key, std::unique_ptr<service_session>>> out;
    for (auto it = detached_.begin(); it != detached_.end();)
    {
        if (pick(it->first, it->second))
        {
            out.emplace_back(it->first, std::move(it->second.session));
            it = detached_.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return out;
}

// ---- the service's calls ----

void backend_shard::send_data(const session_key& k, std::span<const char> payload)
{
    if (!detached_.empty() && detached_.contains(k))
    {
        return;
    }
    reply(k, link::control::data, payload);
}

void backend_shard::send_multicast(std::uint64_t gateway, std::uint8_t tunnel, std::span<const std::uint32_t> ctxs,
                                   std::span<const char> payload)
{
    while (!ctxs.empty())
    {
        const std::span<const std::uint32_t> part = ctxs.first(std::min<std::size_t>(ctxs.size(), link::MAX_MULTICAST));
        ctxs = ctxs.subspan(part.size());
        gateway_state* g = batch_for(gateway, link::multicast_record_size(part.size(), payload.size()));
        if (g == nullptr)
        {
            return;
        }
        link::append_multicast(g->batch, tunnel, part, payload);
        appended(gateway, *g);
    }
}

void backend_shard::close_session(const session_key& k)
{
    if (sessions_.find(k) == nullptr)
    {
        end_detached(k, close_reason::closed_by_service);
        return;
    }
    reply(k, link::control::close);
    end(k, close_reason::closed_by_service);
}

void backend_shard::disconnect_session(const session_key& k)
{
    if (sessions_.find(k) == nullptr)
    {
        end_detached(k, close_reason::closed_by_service);
        return;
    }
    reply(k, link::control::disconnect);
    end(k, close_reason::closed_by_service);
}

// ---- batches to the gateways ----

void backend_shard::reply(const session_key& k, link::control c, std::span<const char> payload)
{
    gateway_state* g = batch_for(k.gateway, link::client_record_size(payload.size()));
    if (g == nullptr)
    {
        return;
    }
    link::append_client(g->batch, c, k.tunnel, k.ctx, payload);
    appended(k.gateway, *g);
}

// MAX_BATCH_BYTES is a flush point, not a cap: the batch goes before a record that would take it past the limit,
// and a record larger than the limit goes alone. Records for a gateway that is not up are dropped: they would name
// sessions of a connection that ended.
//
// MAX_BATCH_BYTES는 상한이 아니라 flush 지점이다. 묶음은 한도를 넘기게 할 레코드 앞에서 나가고, 한도보다 큰
// 레코드는 혼자 나간다. 살아 있지 않은 gateway로 가는 레코드는 버린다. 끝난 연결의 세션을 가리키기 때문이다.
backend_shard::gateway_state* backend_shard::batch_for(std::uint64_t gateway, std::size_t size)
{
    const auto it = gateways_.find(gateway);
    if (it == gateways_.end() || !it->second.up)
    {
        if (dropped_records_++ == 0)
        {
            server_log.debug("[backend] shard ", index_, ": dropped a record for ", sid_text(gateway),
                             ": it is not up");
        }
        // The flush writes the count of the rest, so it comes at the end of this handler burst.
        // flush가 나머지 수를 쓴다. 그래서 그 줄은 이 핸들러 묶음 끝에 나온다.
        request_flush();
        return nullptr;
    }
    gateway_state& g = it->second;
    if (!g.batch.empty() && g.batch.size() + size > link::MAX_BATCH_BYTES)
    {
        send_batch(gateway, g);
    }
    return &g;
}

void backend_shard::appended(std::uint64_t gateway, gateway_state& g)
{
    ++stats_.records_out;
    if (g.batch.size() >= link::MAX_BATCH_BYTES)
    {
        send_batch(gateway, g);
        return;
    }
    request_flush();
}

// The sender takes the buffer without copying it, so the next records start a new one.
// sender는 버퍼를 복사하지 않고 가져가므로 다음 레코드는 새 버퍼에서 시작한다.
void backend_shard::send_batch(std::uint64_t gateway, gateway_state& g)
{
    if (g.batch.empty())
    {
        return;
    }
    sender_.send(gateway, g.generation, std::move(g.batch));
    ++stats_.batches_out;
    g.batch = {};
}

// Like the gateway's want_flush: posted from the shard's own thread, behind the handlers already queued, so the
// answers to the records that arrived together go together.
//
// gateway의 want_flush와 같다. 샤드 자신의 스레드에서 이미 쌓인 핸들러들 뒤에 post한다. 그래서 함께 도착한
// 레코드의 답은 함께 나간다.
void backend_shard::request_flush()
{
    if (flush_posted_ || closed_)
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

void backend_shard::flush()
{
    flush_posted_ = false;
    const std::uint64_t sent_before = stats_.batches_out;
    for (auto& [gateway, g] : gateways_)
    {
        send_batch(gateway, g);
    }
    if (stats_.batches_out != sent_before)
    {
        ++stats_.flushes;
    }
    if (dropped_records_ > 1)
    {
        server_log.debug("[backend] shard ", index_, ": dropped ", dropped_records_ - 1,
                         " more records for gateways that are not up");
    }
    dropped_records_ = 0;
}

// ---- gateway liveness ----

void backend_shard::on_gateway_up(std::uint64_t gateway, std::uint32_t generation)
{
    if (closed_)
    {
        return;
    }
    gateway_state& g = gateways_[gateway];
    g.up = true;
    g.generation = generation;
    g.batch.clear();
}

// The gateway is marked down and its waiting records dropped first, so whatever on_close sends to that gateway is
// dropped too. Batches already handed to the sender carry the old generation, which the link thread drops.
//
// gateway를 먼저 내려간 것으로 표시하고 기다리던 레코드를 버린다. 그래서 on_close가 그 gateway로 보내는 것도
// 버려진다. 이미 sender에 넘긴 묶음은 옛 generation을 달고 있어 link 스레드가 버린다.
void backend_shard::on_gateway_down(std::uint64_t gateway)
{
    if (closed_)
    {
        return;
    }
    gateway_state& g = gateways_[gateway];
    g.up = false;
    g.batch.clear();
    auto gone = sessions_.take_gateway(gateway);
    auto gone_detached = take_detached(
        [gateway](const session_key& k, const detached_session&)
        {
            return k.gateway == gateway;
        });
    std::move(gone_detached.begin(), gone_detached.end(), std::back_inserter(gone));
    count_changed();
    for (auto& [k, s] : gone)
    {
        service_->on_close(*this, k, s.get(), close_reason::gateway_down);
    }
    if (!gone.empty())
    {
        server_log.info("[backend] shard ", index_, ": gateway ", sid_text(gateway), " down, dropped ", gone.size(),
                        " sessions");
    }
}

// ---- expiry ----

void backend_shard::start_expiry()
{
    arm_expiry();
}

void backend_shard::arm_expiry()
{
    expiry_.expires_after(sweep_interval_);
    expiry_.async_wait(
        [this](const std::error_code& ec)
        {
            if (ec || closed_)
            {
                return;
            }
            expire();
            arm_expiry();
        });
}

void backend_shard::expire()
{
    const auto now = std::chrono::steady_clock::now();
    auto expired = sessions_.take_expired(now);
    auto lingered = take_detached(
        [now](const session_key&, const detached_session& d)
        {
            return now >= d.deadline;
        });
    if (expired.empty() && lingered.empty())
    {
        return;
    }
    count_changed();
    for (auto& [k, s] : expired)
    {
        reply(k, link::control::disconnect);
        service_->on_close(*this, k, s.get(), close_reason::timeout);
    }
    // No record: the tunnel of a detached session is already closed.
    // 레코드는 없다. detach된 세션의 터널은 이미 닫혔다.
    for (auto& [k, s] : lingered)
    {
        service_->on_close(*this, k, s.get(), close_reason::linger_ended);
    }
    if (!expired.empty())
    {
        server_log.info("[backend] shard ", index_, ": ", expired.size(), " sessions timed out");
    }
    if (!lingered.empty())
    {
        server_log.debug("[backend] shard ", index_, ": ", lingered.size(), " detached sessions ended");
    }
}

// ---- stop ----

// closed_ first: the entry points from the link thread and the timer do nothing from here on, while what on_close
// sends is still queued and handed over below. io_.stop() ends run() when this handler returns, so nothing posted
// after it runs.
//
// closed_를 먼저 켠다. 이제부터 link 스레드와 타이머에서 오는 진입점은 아무것도 하지 않는다. 하지만 on_close가 보내는
// 것은 여전히 큐에 들어가고 아래에서 넘긴다. io_.stop()은 이 핸들러가 돌아오면 run()을 끝낸다. 그래서 그 뒤에
// post된 것은 실행되지 않는다.
void backend_shard::close_all()
{
    if (closed_)
    {
        return;
    }
    closed_ = true;
    expiry_.cancel();
    auto all = sessions_.take_all();
    auto all_detached = take_detached(
        [](const session_key&, const detached_session&)
        {
            return true;
        });
    std::move(all_detached.begin(), all_detached.end(), std::back_inserter(all));
    count_changed();
    for (auto& [k, s] : all)
    {
        service_->on_close(*this, k, s.get(), close_reason::gateway_down);
    }
    flush();
    io_.stop();
    server_log.debug("[backend] shard ", index_, ": stopped, closed ", all.size(), " sessions");
}

} // namespace wirecore
