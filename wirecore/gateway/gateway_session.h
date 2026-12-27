#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

#include <asio.hpp>

#include "wirecore/lpn/frame.h"
#include "wirecore/lpn/frame_io.h"
#include "wirecore/lpn/wire.h"

namespace wirecore
{

class gateway_shard;

// What every session needs to know about the gateway it belongs to. Owned by `gateway_server`.
// 모든 세션이 자신이 속한 gateway에 대해 알아야 하는 것. `gateway_server`가 소유한다.
struct gateway_context
{
    // drop a connection after this long without any packet
    // 이 시간 동안 패킷이 하나도 없으면 연결을 끊는다
    std::chrono::milliseconds session_timeout;
};

// One client TCP connection. It lives on one shard (home()) for its whole life, and every member is touched only on
// that shard's thread.
// It keeps the per-connection tunnel table: which backend each tunnel goes to. The gateway does not open the DATA
// payload; it moves it between the client and that backend as records (docs/protocol.md section 17).
//
// 클라이언트 TCP 연결 하나. 평생 샤드 하나(home())에 살고, 모든 멤버는 그 샤드의 스레드에서만 만진다.
// 연결별 터널 표를 가진다. 각 터널이 어느 뒷단으로 가는지다. gateway는 DATA 페이로드를 열지 않는다. 클라이언트와
// 그 뒷단 사이에서 레코드로 옮긴다(docs/protocol.md 17절).
class gateway_session : public std::enable_shared_from_this<gateway_session>
{
public:
    using executor_type = asio::io_context::executor_type;
    using socket_type = asio::basic_stream_socket<asio::ip::tcp, executor_type>;

    // A session whose queue would pass MAX_SEND_QUEUE_BYTES is closed (a slow reader). Bytes, not frames: a burst of
    // small broadcasts must not close a client that reads, and memory is what the limit protects.
    // MAX_SEND_QUEUE_FRAMES only bounds the recursion of writes that complete inside the call
    // (MAX_SEND_QUEUE_FRAMES / MAX_WRITE_BATCH = 64 levels); 1 MiB of 256-byte chat frames is 4096.
    //
    // 큐가 MAX_SEND_QUEUE_BYTES를 넘게 될 세션은 닫는다(느린 수신자). 프레임이 아니라 바이트다: 작은 브로드캐스트가
    // 몰려도 읽고 있는 클라이언트를 닫으면 안 되고, 한도가 지키는 것은 메모리다. MAX_SEND_QUEUE_FRAMES는 호출 안에서
    // 끝나는 쓰기의 재귀만 제한한다(MAX_SEND_QUEUE_FRAMES / MAX_WRITE_BATCH = 64단계). 256바이트 채팅 프레임으로
    // 1 MiB는 4096개다.
    static constexpr std::size_t MAX_SEND_QUEUE_BYTES = 1024 * 1024;
    static constexpr std::size_t MAX_SEND_QUEUE_FRAMES = 4096;
    // Most frames one async_write takes from the queue. 64 is the most buffers asio passes to one
    // writev/WSASend, so a larger batch would be split anyway.
    //
    // async_write 한 번이 큐에서 꺼내는 최대 프레임 수. 64는 asio가 writev/WSASend 한 번에 넘기는
    // 최대 버퍼 수이므로, 더 크게 잡아도 어차피 나뉜다.
    static constexpr std::size_t MAX_WRITE_BATCH = 64;
    // A write that fails with no_buffer_space (ENOBUFS: the kernel has no memory for socket data,
    // seen on macOS loopback under load) is tried again after WRITE_RETRY_DELAY. The session closes
    // when it still fails WRITE_RETRY_LIMIT after the first failure.
    //
    // no_buffer_space(ENOBUFS: 커널에 소켓 데이터를 담을 메모리가 없다. 부하 중인 macOS loopback에서
    // 보였다)로 실패한 쓰기는 WRITE_RETRY_DELAY 뒤에 다시 시도한다. 첫 실패부터 WRITE_RETRY_LIMIT가
    // 지나도 실패하면 세션을 닫는다.
    static constexpr std::chrono::milliseconds WRITE_RETRY_DELAY{10};
    static constexpr std::chrono::milliseconds WRITE_RETRY_LIMIT{1000};

    // One entry of the tunnel table. `backend` is set while the tunnel is opening or open.
    // - opening: the CONNECT record went to `backend`, its answer has not come back. DATA already goes there.
    // - open: `backend` answered CONNECT and the client got LPN CONNECT with its sid.
    //
    // 터널 표의 항목 하나. 터널이 열리는 중이거나 열려 있는 동안 `backend`가 정해져 있다.
    // - opening: CONNECT 레코드가 `backend`로 갔고 답이 아직 오지 않았다. DATA는 이미 거기로 간다.
    // - open: `backend`가 CONNECT로 답했고 클라이언트는 그 sid로 LPN CONNECT를 받았다.
    struct tunnel_slot
    {
        std::uint64_t backend = 0;
        enum class state : std::uint8_t
        {
            closed,
            opening,
            open,
        } st = state::closed;
    };

    // socket must already run on home's io_context
    // socket은 이미 home의 io_context 위에 있어야 한다
    gateway_session(socket_type socket, gateway_shard& home, const gateway_context& context);

    // Spawns the receive loop and the timeout watchdog. Called once by gateway_shard::add(), on the shard, after it
    // gave the session its ctx and registered it.
    //
    // 수신 루프와 타임아웃 워치독을 띄운다. gateway_shard::add()가 샤드에서, ctx를 주고 등록한 뒤 한 번만 부른다.
    void start(std::uint32_t ctx);

    // Shard thread only. Queues an encoded packet for the shard's next flush; disconnects on queue overflow.
    // 샤드 스레드 전용. 인코딩된 패킷을 샤드의 다음 flush를 위해 큐에 넣는다. 큐가 넘치면 연결을 끊는다.
    void send(lpn::shared_buffer buf);
    // Shard thread only. Encodes and queues one frame.
    // 샤드 스레드 전용. 프레임 하나를 인코딩해 큐에 넣는다.
    void send_frame(const lpn::frame& f);
    // Shard thread only. Idempotent. Sends a DISCONNECT record for every tunnel that is opening or open.
    // 샤드 스레드 전용. 멱등이다. 열리는 중이거나 열린 모든 터널에 DISCONNECT 레코드를 보낸다.
    void close(std::string_view reason);
    // Shard thread only, called by gateway_shard::flush(): starts writing what is queued.
    // 샤드 스레드 전용, gateway_shard::flush()가 부른다: 큐에 쌓인 것을 쓰기 시작한다.
    void flush();

    // Records from a backend, shard thread only. Each is ignored (debug log) unless the tunnel is opening or open
    // toward `backend`: a record of a closed tunnel, or of an older one, is stale.
    //
    // 뒷단에서 온 레코드. 샤드 스레드 전용. 터널이 `backend`로 열리는 중이거나 열려 있지 않으면 무시한다(debug
    // 로그). 닫힌 터널이나 예전 터널의 레코드는 오래된 것이다.
    //
    // CONNECT: opening -> open, and LPN CONNECT with the backend's sid.
    // CONNECT: opening -> open, 그리고 뒷단의 sid로 LPN CONNECT.
    void on_backend_connect(std::uint64_t backend, std::uint8_t tunnel_id);
    // DATA: LPN DATA with the backend's sid and the payload as it is.
    // DATA: 뒷단의 sid와 받은 그대로의 페이로드로 LPN DATA.
    void on_backend_data(std::uint64_t backend, std::uint8_t tunnel_id, std::span<const char> payload);
    // DISCONNECT: the tunnel closes and the client gets LPN DISCONNECT. Nothing goes back to the backend.
    // DISCONNECT: 터널이 닫히고 클라이언트는 LPN DISCONNECT를 받는다. 뒷단에는 아무것도 돌려보내지 않는다.
    void on_backend_disconnect(std::uint64_t backend, std::uint8_t tunnel_id);
    // FAILED: an opening tunnel closes with LPN FAILED. On an open tunnel it is taken as DISCONNECT (warn log).
    // FAILED: 열리는 중인 터널은 LPN FAILED로 닫힌다. 열린 터널에서는 DISCONNECT로 받는다(warn 로그).
    void on_backend_failed(std::uint64_t backend, std::uint8_t tunnel_id);
    // CLOSE: the whole connection closes. The backends of the other tunnels get DISCONNECT records; the one that
    // sent CLOSE does not.
    //
    // CLOSE: 연결 전체를 닫는다. 다른 터널의 뒷단은 DISCONNECT 레코드를 받고, CLOSE를 보낸 뒷단은 받지 않는다.
    void on_backend_close(std::uint64_t backend, std::uint8_t tunnel_id);

    // Shard thread only, when `backend` went down. Every tunnel bound to it closes without a record to it: an open
    // one with LPN DISCONNECT, an opening one with LPN FAILED.
    //
    // 샤드 스레드 전용. `backend`가 죽었을 때. 거기에 바인딩된 모든 터널을 그 뒷단에 레코드 없이 닫는다. 열린 것은
    // LPN DISCONNECT, 열리는 중인 것은 LPN FAILED로.
    void on_backend_down(std::uint64_t backend);

    // Whether `tunnel_id` is opening or open toward `backend`. Shard thread only.
    // `tunnel_id`가 `backend`로 열리는 중이거나 열려 있는지. 샤드 스레드 전용.
    bool bound_to(std::uint8_t tunnel_id, std::uint64_t backend) const noexcept;
    // The tunnel table entry; a closed one for tunnel_id >= TUNNEL_COUNT.
    // 터널 표 항목. tunnel_id >= TUNNEL_COUNT이면 닫힌 항목.
    tunnel_slot tunnel(std::uint8_t tunnel_id) const noexcept;

    // the executor of home()'s io_context
    // home()의 io_context의 executor
    executor_type executor()
    {
        return socket_.get_executor();
    }
    gateway_shard& home() noexcept
    {
        return home_;
    }
    // (shard index << 24) | slot; 0 until start()
    // (샤드 번호 << 24) | slot. start() 전에는 0
    std::uint32_t ctx() const noexcept
    {
        return ctx_;
    }
    bool is_open() const noexcept
    {
        return open_;
    }

private:
    // receive loop until closed: async_read_some into reader_ -> every complete frame to on_frame
    // 닫힐 때까지의 수신 루프: reader_로 async_read_some -> 완성된 프레임마다 on_frame
    asio::awaitable<void> run();
    // writes up to MAX_WRITE_BATCH queued frames in one async_write; no write may be in flight
    // 큐의 프레임을 async_write 한 번에 최대 MAX_WRITE_BATCH개 쓴다. 진행 중인 쓰기가 없어야 한다
    void start_write();
    // one async_write of views_; completes in on_write()
    // views_를 async_write 한 번으로 쓴다. on_write()에서 완료된다
    void write_views();
    // completion of write_views(): retries on no_buffer_space, closes on any other error, else writes
    // what was queued meanwhile
    //
    // write_views()의 완료: no_buffer_space면 재시도하고, 다른 오류면 닫고, 아니면 그 사이에 쌓인 것을 쓴다
    void on_write(std::error_code ec, std::size_t written);
    // drops the bytes already written from views_ and writes the rest after WRITE_RETRY_DELAY
    // 이미 쓴 바이트를 views_에서 빼고, 나머지를 WRITE_RETRY_DELAY 뒤에 쓴다
    void retry_write(std::size_t written);
    // closes the session after session_timeout without input
    // session_timeout 동안 입력이 없으면 세션을 닫는다
    asio::awaitable<void> watchdog();

    void on_frame(const lpn::frame& f);
    void on_heartbeat(const lpn::frame& f);
    void on_connect(std::uint8_t tunnel_id, std::uint64_t requested_sid);
    void on_disconnect(std::uint8_t tunnel_id, std::uint64_t server_sid);
    void on_data(const lpn::frame& f);
    // Picks a backend for a closed tunnel and sends its CONNECT record. Answers LPN FAILED and returns false when
    // there is none.
    //
    // 닫힌 터널의 뒷단을 고르고 CONNECT 레코드를 보낸다. 없으면 LPN FAILED로 답하고 false를 돌려준다.
    bool open_tunnel(std::uint8_t tunnel_id, std::uint64_t requested_sid);
    // Whether a record `what` from `backend` is for a tunnel bound to it; logs the ignored ones at debug.
    // `backend`가 보낸 레코드 `what`이 거기에 바인딩된 터널의 것인지. 무시하는 것은 debug로 로그한다.
    bool accepts_record(const char* what, std::uint64_t backend, std::uint8_t tunnel_id) const;
    // Closes the tunnel on the backend's word and tells the client with `reply` (DISCONNECT or FAILED). No record.
    // 뒷단의 말로 터널을 닫고 `reply`(DISCONNECT 또는 FAILED)로 클라이언트에 알린다. 레코드는 없다.
    void end_tunnel(std::uint8_t tunnel_id, lpn::packet_type reply, std::string_view why);

    // its executor is home_'s io_context
    // executor가 home_의 io_context이다
    socket_type socket_;
    // the shard this session lives on
    // 이 세션이 사는 샤드
    gateway_shard& home_;
    // shared, read-only gateway settings
    // 공유하는 읽기 전용 gateway 설정
    const gateway_context& context_;
    std::uint32_t ctx_ = 0; // set by start() / start()가 정한다
    // cleared by close(); every loop checks it
    // close()가 지운다. 모든 루프가 이 값을 확인한다
    bool open_ = true;
    std::array<tunnel_slot, lpn::TUNNEL_COUNT> tunnels_{};
    // refreshed by every read that completed at least one frame
    // 프레임을 하나 이상 완성한 읽기마다 갱신한다
    std::chrono::steady_clock::time_point last_recv_;
    // bytes read from the socket and not yet handed to on_frame; run() only
    // 소켓에서 읽었지만 아직 on_frame에 넘기지 않은 바이트. run()만 쓴다
    lpn::frame_reader reader_;
    // drives watchdog(); cancelled by close()
    // watchdog()을 움직인다. close()가 취소한다
    asio::steady_timer watchdog_timer_;
    // encoded packets waiting for the next write
    // 다음 쓰기를 기다리는 인코딩된 패킷
    std::deque<lpn::shared_buffer> send_queue_;
    // total size of the frames in send_queue_
    // send_queue_에 있는 프레임 크기의 합
    std::size_t queued_bytes_ = 0;
    // an async_write is in flight
    // async_write가 진행 중이다
    bool writing_ = false;
    // on the shard's flush list
    // 샤드의 flush 목록에 있다
    bool flush_pending_ = false;
    // the frames in flight, owned until the write completes, and the views into them
    // 전송 중인 프레임. 쓰기가 끝날 때까지 소유한다. 그리고 그 안을 가리키는 뷰
    std::vector<lpn::shared_buffer> batch_;
    std::vector<asio::const_buffer> views_;
    // waits WRITE_RETRY_DELAY before a retried write; cancelled by close()
    // 재시도하는 쓰기 전에 WRITE_RETRY_DELAY를 기다린다. close()가 취소한다
    asio::steady_timer retry_timer_;
    // when the current run of no_buffer_space failures began; empty when the last write succeeded
    // 지금 이어지는 no_buffer_space 실패가 시작된 시각. 마지막 쓰기가 성공했으면 비어 있다
    std::optional<std::chrono::steady_clock::time_point> retry_since_;
};

} // namespace wirecore
