#pragma once

// The backends a gateway knows, from its configuration, and which of them are up. Each shard keeps its own copy
// and reads it without a lock; the link thread posts every change of liveness to every shard, which calls set_alive
// (gateway_shard::on_backend_up, on_backend_down).
//
// gateway가 아는 뒷단(설정에서 온다)과 그중 살아 있는 것. 샤드마다 사본 하나를 가지고 락 없이 읽는다.
// link 스레드가 생존 변화를 모든 샤드에 post하고, 샤드가 set_alive를 부른다(gateway_shard::on_backend_up,
// on_backend_down).

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "wirecore/link/link_hub.h"
#include "wirecore/lpn/wire.h"

namespace wirecore
{

class backend_table
{
public:
    // Every backend starts down until set_alive(sid, true).
    // 모든 뒷단은 set_alive(sid, true)까지 죽은 상태로 시작한다.
    explicit backend_table(const std::vector<link_peer>& peers);

    // The backend for a tunnel opened with `requested`, or 0 when there is none.
    // - requested anycast for this tunnel (is_anycast_for): round-robin over the live backends whose sid type is
    //   `tunnel`.
    // - otherwise: `requested` itself, if it is configured, up and of type `tunnel`.
    //
    // `requested`로 여는 터널의 뒷단. 없으면 0.
    // - 이 터널의 anycast(is_anycast_for): sid type이 `tunnel`인 살아 있는 뒷단을 round-robin으로 고른다.
    // - 그 밖: `requested` 자신. 설정에 있고, 살아 있고, type이 `tunnel`일 때만.
    std::uint64_t pick(std::uint8_t tunnel, std::uint64_t requested);

    void set_alive(std::uint64_t sid, bool alive);
    bool alive(std::uint64_t sid) const;

    // Whether `requested` asks for any backend of `tunnel`: its id is 0 and its type is 0 or `tunnel`.
    // Domain and idc are not looked at.
    //
    // `requested`가 `tunnel`의 아무 뒷단이나 요청하는지: id가 0이고 type이 0이거나 `tunnel`이다.
    // domain과 idc는 보지 않는다.
    static bool is_anycast_for(std::uint8_t tunnel, std::uint64_t requested);

private:
    struct backend
    {
        std::uint64_t sid = 0;
        bool alive = false;
    };

    backend* find(std::uint64_t sid);
    const backend* find(std::uint64_t sid) const;

    std::vector<backend> backends_;
    // tunnel id -> indexes into backends_ of that type, in configuration order
    // 터널 id -> 그 type인 backends_의 인덱스. 설정 순서다
    std::array<std::vector<std::size_t>, lpn::TUNNEL_COUNT> by_tunnel_;
    // tunnel id -> where the next round-robin pick starts in by_tunnel_
    // 터널 id -> 다음 round-robin 선택이 by_tunnel_에서 시작하는 자리
    std::array<std::size_t, lpn::TUNNEL_COUNT> next_{};
};

} // namespace wirecore
