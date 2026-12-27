#include "wirecore/gateway/gateway_link.h"

#include <utility>

#include "wirecore/gateway/gateway_shard.h"
#include "wirecore/link/record.h"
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

} // namespace

gateway_link::gateway_link(std::vector<gateway_shard*> shards)
    : shards_(std::move(shards)),
      per_shard_(shards_.size()),
      multicast_ctxs_(shards_.size())
{}

// The count moves after the posts, so whoever reads the new count reaches a shard behind them.
// 수는 post 뒤에 바뀐다. 그래서 새 수를 읽은 쪽은 그 post 뒤에 샤드에 닿는다.
void gateway_link::on_peer_up(std::uint64_t sid, std::uint32_t generation)
{
    post_liveness(sid, true, generation);
    up_.fetch_add(1, std::memory_order_release);
    server_log.info("[gateway] backend ", sid_text(sid), " up");
}

void gateway_link::on_peer_down(std::uint64_t sid)
{
    post_liveness(sid, false, 0);
    up_.fetch_sub(1, std::memory_order_release);
    server_log.warn("[gateway] backend ", sid_text(sid), " down");
}

// Behind the batches already posted from this backend, so its records that came before the death are handled
// first.
//
// 이 뒷단에서 이미 post한 묶음 뒤에 들어간다. 그래서 죽기 전에 온 레코드가 먼저 처리된다.
void gateway_link::post_liveness(std::uint64_t sid, bool alive, std::uint32_t generation)
{
    for (gateway_shard* shard : shards_)
    {
        asio::post(shard->executor(),
                   [shard, sid, alive, generation]
                   {
                       if (alive)
                       {
                           shard->on_backend_up(sid, generation);
                       }
                       else
                       {
                           shard->on_backend_down(sid);
                       }
                   });
    }
}

void gateway_link::on_batch(std::uint64_t sid, std::span<const char> batch)
{
    std::size_t unknown_shard = 0;
    auto handle = [&](const link::record& r)
    {
        if (r.c != link::control::multicast)
        {
            const std::size_t s = gateway_shard::shard_of(r.ctx);
            if (s >= shards_.size())
            {
                ++unknown_shard;
                return;
            }
            link::append_client(per_shard_[s], r.c, r.tunnel, r.ctx, r.payload);
            return;
        }

        // One MULTICAST per shard that has recipients, with only that shard's ctxs, in the received order.
        // 수신자가 있는 샤드마다 그 샤드의 ctx만 담은 MULTICAST 하나. ctx는 받은 순서대로다.
        for (std::size_t i = 0; i < r.count; ++i)
        {
            const std::uint32_t ctx = r.multicast_ctx(i);
            const std::size_t s = gateway_shard::shard_of(ctx);
            if (s >= shards_.size())
            {
                ++unknown_shard;
                continue;
            }
            multicast_ctxs_[s].push_back(ctx);
        }
        for (std::size_t s = 0; s < shards_.size(); ++s)
        {
            if (!multicast_ctxs_[s].empty())
            {
                link::append_multicast(per_shard_[s], r.tunnel, multicast_ctxs_[s], r.payload);
                multicast_ctxs_[s].clear();
            }
        }
    };

    std::size_t skipped = 0;
    try
    {
        skipped = link::for_each_record(batch, handle);
    }
    catch (const link::protocol_error&)
    {
        // The records before the bad one are delivered (record.h). The hub logs the error.
        // 잘못된 레코드 앞의 레코드는 전달한다(record.h). 오류는 hub가 로그한다.
        post_batches(sid);
        throw;
    }
    post_batches(sid);

    if (skipped != 0)
    {
        server_log.warn("[gateway] skipped ", skipped, " records with an unknown control from ", sid_text(sid));
    }
    if (unknown_shard != 0)
    {
        server_log.debug("[gateway] ignored ", unknown_shard, " records from ", sid_text(sid),
                         " for a ctx of no shard");
    }
}

void gateway_link::post_batches(std::uint64_t sid)
{
    for (std::size_t s = 0; s < shards_.size(); ++s)
    {
        if (per_shard_[s].empty())
        {
            continue;
        }
        gateway_shard* shard = shards_[s];
        asio::post(shard->executor(),
                   [shard, sid, batch = std::move(per_shard_[s])]
                   {
                       shard->on_link_batch(sid, batch);
                   });
        per_shard_[s] = {};
    }
}

} // namespace wirecore
