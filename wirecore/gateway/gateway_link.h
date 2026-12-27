#pragma once

// The gateway's link_handler, on the link thread. It touches no session: it splits each backend batch by the shard
// of each ctx and posts one batch to each shard, and it posts every change of a backend's liveness to every shard.
//
// gateway의 link_handler. link 스레드에서 돈다. 세션은 만지지 않는다. 뒷단 묶음을 ctx의 샤드별로 나눠 샤드마다
// 묶음 하나를 post하고, 뒷단 생존의 변화를 모든 샤드에 post한다.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "wirecore/link/link_hub.h"

namespace wirecore
{

class gateway_shard;

class gateway_link : public link_handler
{
public:
    // The shards outlive the link thread: gateway_server joins the link thread before it destroys them.
    // 샤드는 link 스레드보다 오래 산다. gateway_server는 샤드를 파괴하기 전에 link 스레드를 join한다.
    explicit gateway_link(std::vector<gateway_shard*> shards);

    // Posted to every shard: on_backend_up with the connection's generation, or on_backend_down, which also closes
    // the tunnels to that backend. The down needs no generation: it always ends the connection of the last up.
    //
    // 모든 샤드에 post한다. 연결의 generation을 담은 on_backend_up, 또는 그 뒷단으로 가는 터널도 닫는
    // on_backend_down. down에는 generation이 필요 없다. 늘 마지막 up의 연결을 끝낸다.
    void on_peer_up(std::uint64_t sid, std::uint32_t generation) override;
    void on_peer_down(std::uint64_t sid) override;
    // Client records go to the shard of their ctx (ctx >> 24) as they are. A MULTICAST becomes one MULTICAST per
    // shard with that shard's ctxs, so its payload is copied once per shard. A ctx whose shard does not exist is
    // ignored (debug log). On link::protocol_error the records before the bad one are still posted, then the error
    // goes on to the hub.
    //
    // 클라이언트 레코드는 그대로 ctx의 샤드(ctx >> 24)로 간다. MULTICAST는 샤드마다 그 샤드의 ctx를 담은 MULTICAST
    // 하나가 된다. 그래서 페이로드는 샤드마다 한 번 복사한다. 없는 샤드의 ctx는 무시한다(debug 로그).
    // link::protocol_error가 나면 잘못된 레코드 앞의 레코드는 그래도 post하고, 오류는 hub로 넘긴다.
    void on_batch(std::uint64_t sid, std::span<const char> batch) override;

    // Any thread. Backends up as the link thread sees them. Every shard has been posted the change before this count
    // moves, so a session that starts after reading it sees the same backends.
    //
    // 어느 스레드에서든. link 스레드가 보는 살아 있는 뒷단 수. 이 수가 바뀌기 전에 모든 샤드에 변화를 post했다.
    // 그래서 이 값을 읽은 뒤 시작하는 세션은 같은 뒷단을 본다.
    std::size_t backends_up() const noexcept
    {
        return up_.load(std::memory_order_acquire);
    }

private:
    void post_liveness(std::uint64_t sid, bool alive, std::uint32_t generation);
    void post_batches(std::uint64_t sid);

    std::vector<gateway_shard*> shards_;
    // shard index -> records for it from the current on_batch
    // 샤드 번호 -> 지금의 on_batch에서 그 샤드로 갈 레코드
    std::vector<std::vector<char>> per_shard_;
    // shard index -> the ctxs of the current MULTICAST on it
    // 샤드 번호 -> 지금의 MULTICAST 중 그 샤드의 ctx
    std::vector<std::vector<std::uint32_t>> multicast_ctxs_;
    std::atomic<std::size_t> up_{0};
};

} // namespace wirecore
