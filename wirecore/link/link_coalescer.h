#pragma once

// Plans how the batches of one drain are joined: per peer, in arrival order, up to link::MAX_BATCH_BYTES per
// message. It holds only indices and sizes; the caller keeps the bytes. Joined batches are still one batch on the
// wire: `[u32 len][record]...` twice is `[u32 len][record]...` (docs/protocol.md section 17.1).
// Used by the link thread only (docs/architecture.md, "LinkLib").
//
// 한 번 비울 때의 묶음을 어떻게 합칠지 정한다. 상대마다, 도착 순서대로, 메시지 하나에 link::MAX_BATCH_BYTES까지.
// 인덱스와 크기만 가진다. 바이트는 호출자가 가진다. 합친 묶음도 와이어에서는 묶음 하나다.
// `[u32 len][record]...` 둘을 이으면 `[u32 len][record]...`다(docs/protocol.md 17.1절).
// link 스레드만 쓴다(docs/architecture.md, "LinkLib").

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace wirecore
{

class link_coalescer
{
public:
    struct group
    {
        std::uint64_t peer = 0;
        std::vector<std::size_t> items; // the caller's indices, in arrival order / 호출자의 인덱스, 도착 순서대로
        std::size_t bytes = 0;          // sum of their sizes / 그 크기의 합
    };

    // Adds item `index` of `size` bytes for `peer`. If it would take that peer's open group past MAX_BATCH_BYTES,
    // the open group closes first. An item of MAX_BATCH_BYTES or more is a group alone.
    //
    // `peer`에게 갈 `size`바이트짜리 항목 `index`를 더한다. 그 상대의 열린 묶음이 MAX_BATCH_BYTES를 넘게 되면 열린
    // 묶음을 먼저 닫는다. MAX_BATCH_BYTES 이상인 항목은 혼자 묶음이 된다.
    void add(std::uint64_t peer, std::size_t index, std::size_t size);

    // Drops every group of `peer`, closed or open (it died or changed generation).
    // `peer`의 모든 묶음을 닫혔든 열렸든 버린다(죽었거나 generation이 바뀌었다).
    void drop(std::uint64_t peer);

    // Closes every open group and returns all groups: per peer in arrival order, peers in the order each was
    // first added. Leaves the coalescer empty.
    //
    // 열린 묶음을 모두 닫고 모든 묶음을 반환한다. 상대마다 도착 순서대로이고, 상대는 처음 더해진 순서대로다.
    // coalescer는 비워진다.
    std::vector<group> take();

private:
    // One peer's groups. The last is open while `open` is true.
    // 상대 하나의 묶음들. `open`이 참이면 마지막 것이 열려 있다.
    struct peer_groups
    {
        std::uint64_t peer = 0;
        std::vector<group> groups;
        bool open = false;
    };

    std::vector<peer_groups> peers_;                    // in first-add order / 처음 더한 순서대로
    std::unordered_map<std::uint64_t, std::size_t> at_; // peer → index in peers_ / 상대 → peers_ 안의 인덱스
};

} // namespace wirecore
