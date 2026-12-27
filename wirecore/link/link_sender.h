#pragma once

// The shard end of the link: hands batches to the link thread over inproc. link_hub::make_sender() makes one per
// shard before start(). One shard thread uses it; it is move only.
// The hub owns the socket, so a sender is usable from start() until link_hub::exit_instance().
//
// link의 샤드 쪽 끝: 묶음을 inproc으로 link 스레드에 넘긴다. link_hub::make_sender()가 start() 전에 샤드마다
// 하나씩 만든다. 샤드 스레드 하나가 쓰고, 이동만 가능하다.
// 소켓은 hub가 가지므로 sender는 start()부터 link_hub::exit_instance()까지 쓸 수 있다.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace wirecore
{

class link_hub;

class link_sender
{
public:
    link_sender() = default;
    link_sender(link_sender&& other) noexcept;
    link_sender& operator=(link_sender&& other) noexcept;
    link_sender(const link_sender&) = delete;
    link_sender& operator=(const link_sender&) = delete;
    ~link_sender() = default;

    // Hands `batch` for `peer` to the link thread without copying it. `generation` is the one on_peer_up gave for
    // the connection the batch was made for. The link thread drops the batch if the peer is not up or is up on
    // another connection; the shard learns of that through on_peer_down. An empty batch is not sent.
    //
    // `peer`에게 갈 `batch`를 복사하지 않고 link 스레드에 넘긴다. `generation`은 묶음을 만든 대상 연결에 대해
    // on_peer_up이 준 값이다. 상대가 살아 있지 않거나 다른 연결로 살아 있으면 link 스레드가 묶음을 버린다. 샤드는
    // 그것을 on_peer_down으로 안다. 빈 묶음은 보내지 않는다.
    void send(std::uint64_t peer, std::uint32_t generation, std::vector<char>&& batch);

private:
    friend class link_hub;
    explicit link_sender(void* socket);

    // The first frame of an inproc message: the peer sid, then the generation, in host byte order (it never leaves
    // the process). The second frame is the batch.
    //
    // inproc 메시지의 첫 프레임: 상대 sid, 그다음 generation. 호스트 바이트 순서다(프로세스를 떠나지 않는다). 둘째
    // 프레임은 묶음이다.
    static constexpr std::size_t HEAD_SIZE = sizeof(std::uint64_t) + sizeof(std::uint32_t);

    void* socket_ = nullptr; // inproc PUSH, owned by the hub / inproc PUSH, hub가 가진다
};

} // namespace wirecore
