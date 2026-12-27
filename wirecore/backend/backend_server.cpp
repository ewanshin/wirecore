#include "wirecore/backend/backend_server.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

#include "wirecore/link/record.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/lpn/sid.h"
#include "wirecore/lpn/wire.h"

namespace wirecore
{

namespace
{

std::string sid_text(std::uint64_t sid)
{
    return lpn::sid::from_value(sid).to_string();
}

std::vector<std::unique_ptr<backend_shard>> make_shards(const backend_server_options& o,
                                                        const backend_server::service_factory& make_service)
{
    if (o.threads == 0 || o.threads > backend_server::MAX_SHARDS)
    {
        throw std::invalid_argument("threads " + std::to_string(o.threads) + ": must be 1.." +
                                    std::to_string(backend_server::MAX_SHARDS));
    }
    if (o.session_timeout <= std::chrono::milliseconds::zero())
    {
        throw std::invalid_argument("session_timeout must be positive");
    }
    if (o.linger < std::chrono::milliseconds::zero())
    {
        throw std::invalid_argument("linger must not be negative");
    }
    std::vector<std::unique_ptr<backend_shard>> shards;
    for (std::size_t i = 0; i < o.threads; ++i)
    {
        std::unique_ptr<shard_service> service = make_service(i);
        if (!service)
        {
            throw std::invalid_argument("the service factory returned nullptr for shard " + std::to_string(i));
        }
        shards.push_back(std::make_unique<backend_shard>(i, o.session_timeout, o.linger, std::move(service)));
    }
    return shards;
}

} // namespace

backend_server::backend_server(backend_server_options options, service_factory make_service)
    : shards_(make_shards(options, make_service)),
      hash_(options.hash)
{}

backend_server::~backend_server()
{
    stop();
}

void backend_server::init_instance(link_hub& hub)
{
    for (auto& shard : shards_)
    {
        shard->set_sender(hub.make_sender());
    }
}

// The timers are armed before the threads run, so no handler runs concurrently with the arming. The guards keep
// each io_context running until stop() posts close_all(), which stops it.
//
// 타이머는 스레드가 돌기 전에 건다. 그래서 거는 동안 도는 핸들러가 없다. guard는 stop()이 close_all()을 post해 멈출
// 때까지 각 io_context가 돌게 한다.
void backend_server::start()
{
    if (started_)
    {
        return;
    }
    started_ = true;
    try
    {
        for (auto& shard : shards_)
        {
            shard->start_expiry();
            guards_.emplace_back(shard->io().get_executor());
        }
        for (auto& shard : shards_)
        {
            threads_.emplace_back(
                [&io = shard->io()]
                {
                    io.run();
                });
        }
    }
    catch (...)
    {
        stop();
        throw;
    }
    server_log.info("[backend] started ", shards_.size(), " shards");
}

// close_all() is posted behind whatever the link thread posted before, so every session that was opened is closed.
// What the link thread posts after it never runs.
//
// close_all()은 link 스레드가 그 전에 post한 것 뒤에 들어간다. 그래서 열린 모든 세션이 닫힌다. link 스레드가 그
// 뒤에 post한 것은 실행되지 않는다.
void backend_server::stop()
{
    if (!started_ || stopped_)
    {
        return;
    }
    stopped_ = true;
    for (auto& shard : shards_)
    {
        asio::post(shard->io(),
                   [target = shard.get()]
                   {
                       target->close_all();
                   });
    }
    for (auto& t : threads_)
    {
        if (t.joinable())
        {
            t.join();
        }
    }
    threads_.clear();
    guards_.clear();
    server_log.info("[backend] shards stopped");
}

backend_link_stats backend_server::link_stats() const
{
    return link_stats_;
}

void backend_server::log_stats() const
{
    server_log.info("[backend] link stats records_in=", link_stats_.records_in,
                    " shard_posts=", link_stats_.shard_posts);
    for (const auto& shard : shards_)
    {
        const shard_stats s = shard->stats();
        server_log.info("[backend] shard ", shard->index(), " stats batches_in=", s.batches_in,
                        " records_in=", s.records_in, " flushes=", s.flushes, " batches_out=", s.batches_out,
                        " records_out=", s.records_out);
    }
}

// Behind the records held and the batches already posted from this gateway, so its records that came before are
// handled first.
//
// 쥔 레코드와 이 gateway에서 이미 post한 묶음 뒤에 들어간다. 그래서 그 전에 온 레코드가 먼저 처리된다.
void backend_server::on_peer_up(std::uint64_t sid, std::uint32_t generation)
{
    post_held();
    for (auto& shard : shards_)
    {
        asio::post(shard->io(),
                   [target = shard.get(), sid, generation]
                   {
                       target->on_gateway_up(sid, generation);
                   });
    }
}

void backend_server::on_peer_down(std::uint64_t sid)
{
    post_held();
    for (auto& shard : shards_)
    {
        asio::post(shard->io(),
                   [target = shard.get(), sid]
                   {
                       target->on_gateway_down(sid);
                   });
    }
}

void backend_server::on_batch(std::uint64_t sid, std::span<const char> batch)
{
    // A shard batch carries one gateway sid, so the records are held per gateway. Gateways are few: a linear find.
    // 샤드 묶음 하나는 gateway sid 하나를 단다. 그래서 레코드는 gateway마다 쥔다. gateway는 적으므로 선형으로 찾는다.
    auto entry = std::find_if(held_.begin(), held_.end(),
                              [sid](const held_records& h)
                              {
                                  return h.sid == sid;
                              });
    if (entry == held_.end())
    {
        held_.push_back({sid, std::vector<std::vector<char>>(shards_.size())});
        entry = std::prev(held_.end());
    }
    // Nothing is added to held_ until this call returns, so the reference stays valid.
    // 이 호출이 돌아올 때까지 held_에 아무것도 더하지 않는다. 그래서 참조는 유효하다.
    std::vector<std::vector<char>>& per_shard = entry->per_shard;
    auto handle = [&](const link::record& r)
    {
        // The codec does not check the range.
        // codec은 범위를 검사하지 않는다.
        if (r.tunnel >= lpn::TUNNEL_COUNT)
        {
            server_log.warn("[backend] ignored a record from ", sid_text(sid), " with tunnel ",
                            static_cast<unsigned>(r.tunnel));
            return;
        }
        switch (r.c)
        {
        case link::control::connect:
        case link::control::data:
        case link::control::keepalive:
        case link::control::disconnect:
        {
            break;
        }
        default:
        {
            server_log.debug("[backend] ignored a record from ", sid_text(sid), " with control ",
                             static_cast<unsigned>(r.c));
            return;
        }
        }
        const std::size_t s = shard_index(session_key{sid, r.tunnel, r.ctx}, shards_.size(), hash_);
        link::append_client(per_shard[s], r.c, r.tunnel, r.ctx, r.payload);
        ++link_stats_.records_in;
    };

    // On link::protocol_error the records before the bad one stay held and take effect (record.h). The hub logs the
    // error.
    //
    // link::protocol_error가 나면 잘못된 레코드 앞의 레코드는 쥔 채로 남아 적용된다(record.h). 오류는 hub가
    // 로그한다.
    const std::size_t skipped = link::for_each_record(batch, handle);
    if (skipped != 0)
    {
        server_log.warn("[backend] skipped ", skipped, " records with an unknown control from ", sid_text(sid));
    }
}

// link_hub calls it at the end of every wake, after the last on_batch of that wake, also in the wake that ends its
// loop. So no record stays held while the link thread waits.
//
// link_hub은 깰 때마다 그 끝에, 그 깸의 마지막 on_batch 뒤에 이것을 부른다. 루프를 끝내는 깸에서도 그렇다. 그래서
// link 스레드가 기다리는 동안 쥔 레코드는 없다.
void backend_server::on_tick(std::chrono::steady_clock::time_point)
{
    post_held();
}

void backend_server::post_held()
{
    for (held_records& h : held_)
    {
        for (std::size_t s = 0; s < shards_.size(); ++s)
        {
            if (h.per_shard[s].empty())
            {
                continue;
            }
            asio::post(shards_[s]->io(),
                       [target = shards_[s].get(), sid = h.sid, batch = std::move(h.per_shard[s])]
                       {
                           target->on_link_batch(sid, batch);
                       });
            ++link_stats_.shard_posts;
        }
    }
    held_.clear();
}

} // namespace wirecore
