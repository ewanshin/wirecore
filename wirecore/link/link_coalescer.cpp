#include "wirecore/link/link_coalescer.h"

#include <utility>

#include "wirecore/link/wire.h"

namespace wirecore
{

void link_coalescer::add(std::uint64_t peer, std::size_t index, std::size_t size)
{
    const auto [it, first] = at_.try_emplace(peer, peers_.size());
    if (first)
    {
        peers_.push_back({peer, {}, false});
    }
    peer_groups& pg = peers_[it->second];
    if (pg.open && pg.groups.back().bytes + size > link::MAX_BATCH_BYTES)
    {
        pg.open = false;
    }
    if (!pg.open)
    {
        pg.groups.push_back({peer, {}, 0});
        pg.open = true;
    }
    group& g = pg.groups.back();
    g.items.push_back(index);
    g.bytes += size;
    // A large item fills its group: nothing joins it.
    // 큰 항목은 그 묶음을 채운다. 아무것도 거기에 합치지 않는다.
    if (g.bytes >= link::MAX_BATCH_BYTES)
    {
        pg.open = false;
    }
}

void link_coalescer::drop(std::uint64_t peer)
{
    const auto it = at_.find(peer);
    if (it == at_.end())
    {
        return;
    }
    // The slot stays, so the other indices in at_ stay valid; take() skips it.
    // 자리는 남는다. 그래서 at_의 다른 인덱스는 그대로 맞다. take()는 그것을 건너뛴다.
    peer_groups& pg = peers_[it->second];
    pg.groups.clear();
    pg.open = false;
}

std::vector<link_coalescer::group> link_coalescer::take()
{
    std::vector<group> out;
    for (peer_groups& pg : peers_)
    {
        for (group& g : pg.groups)
        {
            out.push_back(std::move(g));
        }
    }
    peers_.clear();
    at_.clear();
    return out;
}

} // namespace wirecore
