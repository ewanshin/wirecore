#include "wirecore/gateway/backend_table.h"

#include "wirecore/lpn/sid.h"

namespace wirecore
{

backend_table::backend_table(const std::vector<link_peer>& peers)
{
    backends_.reserve(peers.size());
    for (const link_peer& p : peers)
    {
        const std::size_t at = backends_.size();
        backends_.push_back({p.sid.value(), false});
        // gateway_server rejects a type out of range, so this only guards the index.
        // gateway_server가 범위 밖의 type을 거부하므로 이것은 인덱스만 지킨다.
        if (p.sid.type < lpn::TUNNEL_COUNT)
        {
            by_tunnel_[p.sid.type].push_back(at);
        }
    }
}

bool backend_table::is_anycast_for(std::uint8_t tunnel, std::uint64_t requested)
{
    const lpn::sid s = lpn::sid::from_value(requested);
    return s.is_anycast() && (s.type == 0 || s.type == tunnel);
}

std::uint64_t backend_table::pick(std::uint8_t tunnel, std::uint64_t requested)
{
    if (tunnel >= lpn::TUNNEL_COUNT)
    {
        return 0;
    }
    if (!is_anycast_for(tunnel, requested))
    {
        const backend* b = find(requested);
        const bool usable = b != nullptr && b->alive && lpn::sid::from_value(requested).type == tunnel;
        return usable ? requested : 0;
    }

    const std::vector<std::size_t>& candidates = by_tunnel_[tunnel];
    std::size_t& next = next_[tunnel];
    for (std::size_t n = 0; n < candidates.size(); ++n)
    {
        const std::size_t i = (next + n) % candidates.size();
        const backend& b = backends_[candidates[i]];
        if (b.alive)
        {
            next = i + 1;
            return b.sid;
        }
    }
    return 0;
}

void backend_table::set_alive(std::uint64_t sid, bool alive)
{
    if (backend* b = find(sid))
    {
        b->alive = alive;
    }
}

bool backend_table::alive(std::uint64_t sid) const
{
    const backend* b = find(sid);
    return b != nullptr && b->alive;
}

backend_table::backend* backend_table::find(std::uint64_t sid)
{
    for (backend& b : backends_)
    {
        if (b.sid == sid)
        {
            return &b;
        }
    }
    return nullptr;
}

const backend_table::backend* backend_table::find(std::uint64_t sid) const
{
    for (const backend& b : backends_)
    {
        if (b.sid == sid)
        {
            return &b;
        }
    }
    return nullptr;
}

} // namespace wirecore
