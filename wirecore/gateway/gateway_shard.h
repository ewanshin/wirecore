#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include <asio.hpp>

#include "wirecore/gateway/backend_table.h"
#include "wirecore/link/link_hub.h"
#include "wirecore/link/link_sender.h"
#include "wirecore/link/record.h"
#include "wirecore/link/wire.h"

namespace wirecore
{

class gateway_session;

// What the sessions of one shard did on their client sockets, counted since the shard was constructed.
// 샤드 하나의 세션들이 클라이언트 소켓에서 한 일. 샤드가 생성된 뒤로 센다.
struct gateway_shard_stats
{
    std::uint64_t reads = 0;      // async_read_some completions with bytes / 바이트가 온 async_read_some 완료
    std::uint64_t frames_in = 0;  // frames handed to on_frame / on_frame에 넘긴 프레임
    std::uint64_t writes = 0;     // client async_write completions / 클라이언트 async_write 완료
    std::uint64_t frames_out = 0; // frames in those writes / 그 쓰기에 든 프레임
};

// One worker thread's share of the gateway: an io_context run by exactly that thread, the sessions that live on it,
// its copy of the backend table and its batch for each backend. Everything below except executor(), io(),
// set_sender() and stats() is called only on the shard's own thread, so none of it needs a lock and a session needs no
// strand.
//
// gateway에서 워커 스레드 하나의 몫: 그 스레드 하나만 돌리는 io_context, 그 위에 사는 세션들, 뒷단 표의 사본,
// 뒷단마다의 묶음. executor(), io(), set_sender(), stats()를 뺀 아래의 모든 것은 샤드 자신의 스레드에서만 부른다.
// 그래서 락이 필요 없고 세션에 strand가 필요 없다.
class gateway_shard
{
public:
    using executor_type = asio::io_context::executor_type;

    // The most shards: the shard index is the top 8 bits of a ctx.
    // 최대 샤드 수: 샤드 번호는 ctx의 상위 8비트다.
    static constexpr std::size_t MAX_SHARDS = 256;
    static constexpr unsigned CTX_SHARD_SHIFT = 24;
    static constexpr std::uint32_t CTX_SLOT_MASK = (1u << CTX_SHARD_SHIFT) - 1;

    // The shard a ctx belongs to.
    // ctx가 속한 샤드.
    static constexpr std::size_t shard_of(std::uint32_t ctx)
    {
        return ctx >> CTX_SHARD_SHIFT;
    }

    // live counts every session on every shard; the accept loop raises it, remove() lowers it.
    // index is this shard's position in gateway_server, below MAX_SHARDS.
    //
    // live는 모든 샤드의 세션을 센다. accept 루프가 올리고 remove()가 내린다.
    // index는 gateway_server 안에서 이 샤드의 자리이며 MAX_SHARDS보다 작다.
    gateway_shard(std::atomic<std::size_t>& live, std::size_t index, const std::vector<link_peer>& backends);

    gateway_shard(const gateway_shard&) = delete;
    gateway_shard& operator=(const gateway_shard&) = delete;

    asio::io_context& io() noexcept
    {
        return io_;
    }
    executor_type executor() noexcept
    {
        return io_.get_executor();
    }
    std::size_t index() const noexcept
    {
        return index_;
    }

    // Before the shard thread starts. The sender must not be used after link_hub::exit_instance().
    // 샤드 스레드가 시작하기 전에. sender는 link_hub::exit_instance() 뒤에 쓰면 안 된다.
    void set_sender(link_sender sender);

    // Shard thread only. Gives s a ctx, registers it and starts it. The map holds the one strong reference that
    // keeps a live session alive.
    //
    // 샤드 스레드 전용. s에 ctx를 주고 등록하고 시작한다. 맵이 살아 있는 세션을 살려 두는 강한 참조 하나를 쥔다.
    void add(std::shared_ptr<gateway_session> s);
    // Shard thread only. Called by gateway_session::close(); safe in the middle of a loop over the sessions.
    // 샤드 스레드 전용. gateway_session::close()가 부른다. 세션을 도는 루프 도중에도 안전하다.
    void remove(std::uint32_t ctx);
    // Shard thread only. The session with this ctx, or nullptr.
    // 샤드 스레드 전용. 이 ctx의 세션. 없으면 nullptr.
    gateway_session* find(std::uint32_t ctx);
    std::size_t size() const noexcept
    {
        return sessions_.size();
    }

    // Shard thread only. Closes every session here, then sends the batches at once: the DISCONNECT records of the
    // closed sessions reach the sender before the shard thread ends.
    //
    // 샤드 스레드 전용. 여기 있는 모든 세션을 닫고 묶음을 바로 보낸다. 닫힌 세션의 DISCONNECT 레코드가 샤드
    // 스레드가 끝나기 전에 sender에 닿는다.
    void close_all_local();

    // Shard thread only. s has frames queued and no write in flight: it is written at the next
    // flush, which runs after the handlers already queued on this io_context.
    //
    // 샤드 스레드 전용. s에 큐에 쌓인 프레임이 있고 진행 중인 쓰기가 없다. 다음 flush에서 쓴다.
    // flush는 이 io_context에 이미 쌓인 핸들러들 뒤에 실행된다.
    void want_flush(std::shared_ptr<gateway_session> s);

    // Shard thread only. Appends a client record to the batch for `backend`. The batch goes at the next flush, or at
    // once when the record would take it past link::MAX_BATCH_BYTES.
    //
    // 샤드 스레드 전용. `backend`로 갈 묶음에 클라이언트 레코드를 덧붙인다. 묶음은 다음 flush에, 그 레코드로
    // link::MAX_BATCH_BYTES를 넘게 되면 바로 간다.
    void to_backend(std::uint64_t backend, link::control c, std::uint8_t tunnel, std::uint32_t ctx,
                    std::span<const char> payload = {});

    // Shard thread only. This shard's copy of the backend table.
    // 샤드 스레드 전용. 이 샤드의 뒷단 표 사본.
    backend_table& backends() noexcept
    {
        return backends_;
    }

    // Shard thread only, called by the sessions: one read that brought bytes, one frame handed to on_frame, one
    // completed write of `frames` frames.
    //
    // 샤드 스레드 전용, 세션이 부른다: 바이트를 가져온 읽기 하나, on_frame에 넘긴 프레임 하나, 프레임 `frames`개를
    // 담아 끝난 쓰기 하나.
    void count_read() noexcept
    {
        ++stats_.reads;
    }
    void count_frame_in() noexcept
    {
        ++stats_.frames_in;
    }
    void count_write(std::size_t frames) noexcept
    {
        ++stats_.writes;
        stats_.frames_out += frames;
    }
    // Only once the shard thread has ended (or before it starts): the thread owns the counters.
    // 샤드 스레드가 끝난 뒤에만(또는 시작하기 전에) 부른다. 카운터는 그 스레드가 가진다.
    gateway_shard_stats stats() const noexcept
    {
        return stats_;
    }

    // Shard thread only, posted by gateway_link. `batch` holds the records from `backend` whose ctx belongs here.
    // 샤드 스레드 전용, gateway_link가 post한다. `batch`는 `backend`에서 온 레코드 중 ctx가 여기 속한 것이다.
    void on_link_batch(std::uint64_t backend, std::span<const char> batch);
    // Shard thread only, posted by gateway_link::on_peer_up: `backend` can take new tunnels. Every batch to it from
    // now on carries `generation`, the name of its new connection.
    //
    // 샤드 스레드 전용, gateway_link::on_peer_up이 post한다. `backend`가 새 터널을 받을 수 있다. 이제부터 그
    // 뒷단으로 가는 묶음은 모두 새 연결의 이름인 `generation`을 단다.
    void on_backend_up(std::uint64_t backend, std::uint32_t generation);
    // Shard thread only, posted by gateway_link::on_peer_down: `backend` takes no new tunnel, every session here
    // closes its tunnels to it (gateway_session::on_backend_down), and the records waiting for it are dropped.
    //
    // 샤드 스레드 전용, gateway_link::on_peer_down이 post한다. `backend`는 새 터널을 받지 않고, 여기 있는 모든 세션이
    // 그 뒷단으로 가는 터널을 닫고(gateway_session::on_backend_down), 그 뒷단을 기다리던 레코드는 버린다.
    void on_backend_down(std::uint64_t backend);

private:
    void request_flush();
    void flush();
    void flush_backends();
    void send_batch(std::uint64_t backend, std::vector<char>& batch);
    void drop_removed();
    std::uint32_t next_ctx();
    void on_record(std::uint64_t backend, const link::record& r);
    void on_multicast(std::uint64_t backend, const link::record& r);

    // concurrency hint 1: only one thread runs it
    // 동시성 힌트 1: 스레드 하나만 돌린다
    asio::io_context io_{1};
    std::atomic<std::size_t>& live_;
    std::size_t index_;
    backend_table backends_;
    link_sender sender_;
    std::unordered_map<std::uint32_t, std::shared_ptr<gateway_session>> sessions_;
    // the slot of the last ctx handed out; the next one is the next free slot after it
    // 마지막으로 준 ctx의 slot. 다음은 그 뒤의 빈 slot이다
    std::uint32_t last_slot_ = 0;
    // set while a loop walks sessions_ or a link batch is handled; remove() then defers the erase to removed_
    // 루프가 sessions_를 돌거나 link 묶음을 처리하는 동안 켜진다. 그때 remove()는 지우기를 removed_로 미룬다
    bool iterating_ = false;
    std::vector<std::uint32_t> removed_;
    // sessions waiting for the next flush, and whether that flush is already posted
    // 다음 flush를 기다리는 세션들, 그리고 그 flush가 이미 post됐는지
    std::vector<std::shared_ptr<gateway_session>> dirty_;
    bool flush_posted_ = false;
    // backend sid -> records waiting for the next flush
    // 뒷단 sid -> 다음 flush를 기다리는 레코드
    std::unordered_map<std::uint64_t, std::vector<char>> batches_;
    // backend sid -> the generation of its connection, from the last on_backend_up
    // 뒷단 sid -> 마지막 on_backend_up에서 온 그 연결의 generation
    std::unordered_map<std::uint64_t, std::uint32_t> generations_;
    gateway_shard_stats stats_;
};

} // namespace wirecore
