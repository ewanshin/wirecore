#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <asio.hpp>

#include "wirecore/backend/backend_sessions.h"
#include "wirecore/backend/shard_service.h"
#include "wirecore/link/link_sender.h"
#include "wirecore/link/record.h"

namespace wirecore
{

// What one shard did, counted since it was constructed.
// 샤드 하나가 한 일. 생성된 뒤로 센다.
struct shard_stats
{
    std::uint64_t batches_in = 0; // on_link_batch calls / on_link_batch 호출
    std::uint64_t records_in = 0;
    std::uint64_t flushes = 0;     // flush() runs that sent at least one batch / 묶음을 하나 이상 보낸 flush()
    std::uint64_t batches_out = 0; // send_batch calls that handed a batch to the sender / sender에 묶음을 넘긴 횟수
    std::uint64_t records_out = 0; // records appended to outgoing batches / 나가는 묶음에 덧붙인 레코드
};

// One worker thread's share of a backend: an io_context run by exactly that thread, the sessions whose key hashes
// here, the shard_service, and a batch for each gateway. backend_server posts the records, ups and downs from the
// link thread. Everything below except executor(), io(), index(), session_count(), set_sender() and stats() runs only
// on the shard's own thread, so none of it needs a lock.
//
// 뒷단에서 워커 스레드 하나의 몫: 그 스레드 하나만 돌리는 io_context, 키의 해시가 여기로 오는 세션들,
// shard_service, gateway마다의 묶음. backend_server가 link 스레드에서 레코드, up, down을 post한다. executor(),
// io(), index(), session_count(), set_sender(), stats()를 뺀 아래의 모든 것은 샤드 자신의 스레드에서만 돈다. 그래서 락이
// 필요 없다.
class backend_shard
{
public:
    // A session silent for `session_timeout` gets DISCONNECT and on_close(timeout). With `linger` above 0 a
    // DISCONNECT record detaches the session for that long, and then on_close(linger_ended).
    //
    // `session_timeout` 동안 조용한 세션은 DISCONNECT와 on_close(timeout)를 받는다. `linger`가 0보다 크면 DISCONNECT
    // 레코드는 세션을 그 시간 동안 detach하고, 그 뒤에 on_close(linger_ended)다.
    backend_shard(std::size_t index, std::chrono::milliseconds session_timeout, std::chrono::milliseconds linger,
                  std::unique_ptr<shard_service> service);

    backend_shard(const backend_shard&) = delete;
    backend_shard& operator=(const backend_shard&) = delete;

    std::size_t index() const noexcept
    {
        return index_;
    }
    // Any thread. Post here to reach the shard.
    // 어느 스레드에서든. 샤드에 닿으려면 여기로 post한다.
    asio::any_io_executor executor()
    {
        return io_.get_executor();
    }
    asio::io_context& io() noexcept
    {
        return io_;
    }
    // Any thread. The open sessions, detached ones included; exact on the shard thread, a recent value elsewhere.
    // 어느 스레드에서든. 열린 세션 수(detach된 것 포함). 샤드 스레드에서는 정확하고, 다른 곳에서는 최근 값이다.
    std::size_t session_count() const noexcept
    {
        return count_.load(std::memory_order_relaxed);
    }
    // The shard's service: on the shard thread, or once the shard thread has ended (tests).
    // 샤드의 서비스. 샤드 스레드에서, 또는 샤드 스레드가 끝난 뒤에(테스트) 쓴다.
    shard_service& service() noexcept
    {
        return *service_;
    }

    // Only once the shard thread has ended (or before it starts): the thread owns the counters.
    // 샤드 스레드가 끝난 뒤에만(또는 시작하기 전에) 부른다. 카운터는 그 스레드가 가진다.
    shard_stats stats() const noexcept
    {
        return stats_;
    }

    // Before the shard thread starts. The sender must not be used after link_hub::exit_instance().
    // 샤드 스레드가 시작하기 전에. sender는 link_hub::exit_instance() 뒤에 쓰면 안 된다.
    void set_sender(link_sender sender);

    // Appends a DATA record for k to the batch of k's gateway. The batch goes at the next flush. A record for a
    // gateway that is not up, or for a detached session, is dropped.
    //
    // k의 gateway로 갈 묶음에 k의 DATA 레코드를 덧붙인다. 묶음은 다음 flush에 간다. 살아 있지 않은 gateway로 가거나
    // detach된 세션으로 가는 레코드는 버린다.
    void send_data(const session_key& k, std::span<const char> payload);
    // One MULTICAST record per link::MAX_MULTICAST ctxs. ctxs ascending.
    // link::MAX_MULTICAST개의 ctx마다 MULTICAST 레코드 하나. ctx는 오름차순.
    void send_multicast(std::uint64_t gateway, std::uint8_t tunnel, std::span<const std::uint32_t> ctxs,
                        std::span<const char> payload);
    // CLOSE record, then on_close(closed_by_service); a detached session gets no record. Nothing if k is not open.
    // CLOSE 레코드, 그다음 on_close(closed_by_service). detach된 세션에는 레코드가 없다. k가 열려 있지 않으면 아무것도
    // 하지 않는다.
    void close_session(const session_key& k);
    // DISCONNECT record, then on_close(closed_by_service); a detached session gets no record. Nothing if k is not
    // open.
    //
    // DISCONNECT 레코드, 그다음 on_close(closed_by_service). detach된 세션에는 레코드가 없다. k가 열려 있지 않으면
    // 아무것도 하지 않는다.
    void disconnect_session(const session_key& k);

    // Posted by backend_server. `batch` holds the records from `gateway` whose key hashes here.
    // backend_server가 post한다. `batch`는 `gateway`에서 온 레코드 중 키의 해시가 여기로 오는 것이다.
    void on_link_batch(std::uint64_t gateway, std::span<const char> batch);
    // Posted by backend_server: every batch to `gateway` from now on carries `generation`.
    // backend_server가 post한다. 이제부터 `gateway`로 가는 묶음은 모두 `generation`을 단다.
    void on_gateway_up(std::uint64_t gateway, std::uint32_t generation);
    // Posted by backend_server: the records waiting for `gateway` are dropped, then every session of it gets
    // on_close(gateway_down).
    //
    // backend_server가 post한다. `gateway`를 기다리던 레코드를 버리고, 그다음 그 gateway의 모든 세션이
    // on_close(gateway_down)를 받는다.
    void on_gateway_down(std::uint64_t gateway);

    // Before the shard thread starts: arms the expiry timer.
    // 샤드 스레드가 시작하기 전에: 만료 타이머를 건다.
    void start_expiry();
    // Posted by backend_server::stop(). Every session gets on_close(gateway_down), the batches go to the sender,
    // and the io_context stops: what is posted after this never runs.
    //
    // backend_server::stop()이 post한다. 모든 세션이 on_close(gateway_down)를 받고, 묶음은 sender로 가고,
    // io_context가 멈춘다. 이 뒤에 post된 것은 실행되지 않는다.
    void close_all();

private:
    struct gateway_state
    {
        bool up = false;
        std::uint32_t generation = 0; // named by the last on_gateway_up / 마지막 on_gateway_up이 알린 것
        std::vector<char> batch;      // records waiting for the next flush / 다음 flush를 기다리는 레코드
    };

    // A session whose tunnel closed, kept until `deadline`.
    // 터널이 닫힌 세션. `deadline`까지 보관한다.
    struct detached_session
    {
        std::unique_ptr<service_session> session;
        std::chrono::steady_clock::time_point deadline;
    };
    using detached_map = std::unordered_map<session_key, detached_session, session_key_hash>;

    void on_record(std::uint64_t gateway, const link::record& r);
    void open(const session_key& k);
    // Takes k out of the table, then calls on_close. False if k was not open.
    // k를 표에서 꺼낸 뒤 on_close를 부른다. k가 열려 있지 않았으면 false.
    bool end(const session_key& k, close_reason why);
    // Moves the open session k to the detached table, then calls on_detach. Nothing if k is not open.
    // 열린 세션 k를 detach 표로 옮긴 뒤 on_detach를 부른다. k가 열려 있지 않으면 아무것도 하지 않는다.
    void detach(const session_key& k);
    // Back to the table, the CONNECT answer, then on_reattach. False if k is not detached.
    // 표로 되돌리고, CONNECT에 답하고, on_reattach를 부른다. k가 detach되어 있지 않으면 false.
    bool reattach(const session_key& k);
    // end() for a detached session.
    // detach된 세션의 end().
    bool end_detached(const session_key& k, close_reason why);
    // Takes every detached session that `pick` chooses out of the table.
    // `pick`이 고른 detach된 세션을 모두 표에서 꺼낸다.
    template <class Pred>
    std::vector<std::pair<session_key, std::unique_ptr<service_session>>> take_detached(Pred pick);
    void reply(const session_key& k, link::control c, std::span<const char> payload = {});
    // The batch of a gateway that is up with room for a record of `size` bytes, or nullptr.
    // 살아 있는 gateway의 묶음으로 `size`바이트 레코드가 들어갈 자리가 있는 것. 없으면 nullptr.
    gateway_state* batch_for(std::uint64_t gateway, std::size_t size);
    void appended(std::uint64_t gateway, gateway_state& g);
    void send_batch(std::uint64_t gateway, gateway_state& g);
    void request_flush();
    void flush();
    void arm_expiry();
    void expire();
    void count_changed();

    // concurrency hint 1: only one thread runs it
    // 동시성 힌트 1: 스레드 하나만 돌린다
    asio::io_context io_{1};
    asio::steady_timer expiry_;
    std::size_t index_;
    std::chrono::milliseconds linger_;
    std::chrono::milliseconds sweep_interval_;
    link_sender sender_;
    std::unique_ptr<shard_service> service_;
    // declared after service_, so the sessions' data goes before the service
    // service_ 뒤에 선언한다. 그래서 세션의 데이터가 서비스보다 먼저 사라진다
    backend_sessions<std::unique_ptr<service_session>> sessions_;
    detached_map detached_; // no key is in both tables / 두 표에 같이 있는 키는 없다
    std::atomic<std::size_t> count_{0};
    std::unordered_map<std::uint64_t, gateway_state> gateways_;
    bool flush_posted_ = false;
    bool closed_ = false; // close_all() ran / close_all()이 돌았다
    shard_stats stats_;
    // records dropped for a gateway that is not up, since the last log line
    // 마지막 로그 줄 뒤로, 살아 있지 않은 gateway로 가서 버린 레코드 수
    std::size_t dropped_records_ = 0;
    // on_link_batch's parsed records, kept for their capacity; the spans point into that call's batch
    // on_link_batch가 파싱한 레코드. 용량을 다시 쓰려고 보관한다. span은 그 호출의 묶음 안을 가리킨다
    std::vector<link::record> parsed_;
};

} // namespace wirecore
