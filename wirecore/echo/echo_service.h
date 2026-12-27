#pragma once

// The shard_service of EchoServer. Its mode says what happens to a DATA payload. The records themselves are handled
// by backend_shard (docs/architecture.md, "backend"):
//
//   CONNECT    -> the framework answers CONNECT; multicast puts the session into a group
//   DATA       -> echo: answers DATA with the same payload
//                 sink: no answer
//                 multicast: MULTICAST records with the payload to the sender's group, the sender among them
//   KEEPALIVE, DISCONNECT, expiry -> the framework alone; multicast takes a closed session out of its group
//
// EchoServer의 shard_service. mode가 DATA 페이로드를 어떻게 할지 정한다. 레코드 자체는 backend_shard가 처리한다
// (docs/architecture.md, "backend"):
//
//   CONNECT    -> 프레임워크가 CONNECT로 답한다. multicast는 세션을 그룹에 넣는다
//   DATA       -> echo: 같은 페이로드를 DATA로 답한다
//                 sink: 답하지 않는다
//                 multicast: 보낸 쪽의 그룹(보낸 쪽 포함)에게 그 페이로드를 MULTICAST 레코드로 보낸다
//   KEEPALIVE, DISCONNECT, 만료 -> 프레임워크만 처리한다. multicast는 닫힌 세션을 그룹에서 뺀다

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "wirecore/backend/backend_sessions.h"
#include "wirecore/backend/shard_service.h"
#include "echo_config.pb.h"

namespace wirecore
{

enum class echo_mode
{
    echo,
    sink,
    multicast,
};

// The service's part of echo_config, checked.
// echo_config에서 서비스의 몫을 검사한 것.
struct echo_options
{
    echo_mode mode = echo_mode::echo;
    std::size_t group_size = 100; // 1..link::MAX_MULTICAST
};

// Reads mode and group_size. An absent key, and a group_size of 0, keep the default. Each wrong value adds a line to
// `problems` and keeps the default too.
//
// mode와 group_size를 읽는다. 없는 키와 0인 group_size는 기본값을 유지한다. 잘못된 값은 `problems`에 한 줄씩 더하고
// 그것도 기본값을 유지한다.
echo_options read_echo_options(const wirecore::config::echo_config& c, std::vector<std::string>& problems);

// Reads shard_hash, a key for measurement only. nullopt when the key is absent, and when its value is wrong, which
// also adds a line to `problems`.
//
// 측정 전용 키인 shard_hash를 읽는다. 키가 없으면 nullopt. 값이 틀려도 nullopt이고 `problems`에 한 줄을 더한다.
std::optional<shard_hash> read_shard_hash(const wirecore::config::echo_config& c, std::vector<std::string>& problems);

// One per shard. The destructor logs `echo: shard <i> data records received=<n>` (info): the DATA records that
// reached on_data, in every mode. A consumer's benchmark script adds these lines up, e.g. one that drives the gateway
// with a dummy client.
//
// 샤드마다 하나. 소멸자가 `echo: shard <i> data records received=<n>`(info)을 로그한다. 모든 mode에서 on_data에 닿은
// DATA 레코드 수다. 사용처의 벤치마크 스크립트(예: 더미 클라이언트로 gateway에 부하를 거는 것)가 이 줄들을
// 더한다.
class echo_service : public shard_service
{
public:
    // `group_size` 1..link::MAX_MULTICAST, used by multicast. `shard_index` only names the shard in the log.
    // `group_size`는 1..link::MAX_MULTICAST이고 multicast가 쓴다. `shard_index`는 로그에서 샤드를 가리킬 뿐이다.
    echo_service(echo_mode mode, std::size_t group_size, std::size_t shard_index = 0);
    ~echo_service() override;

    std::unique_ptr<service_session> on_open(backend_shard& shard, const session_key& k) override;
    void on_data(backend_shard& shard, const session_key& k, service_session* s,
                 std::span<const char> payload) override;
    void on_close(backend_shard& shard, const session_key& k, service_session* s, close_reason why) override;

    // The count the destructor logs. On the shard thread, or once it has ended (tests).
    // 소멸자가 로그하는 수. 샤드 스레드에서, 또는 그 스레드가 끝난 뒤에(테스트) 읽는다.
    std::uint64_t data_records() const noexcept
    {
        return data_records_;
    }

private:
    // Sorted by (gateway, tunnel, ctx): one MULTICAST record is a run of one (gateway, tunnel), ctxs ascending.
    // (gateway, tunnel, ctx) 순으로 정렬한다. MULTICAST 레코드 하나는 (gateway, tunnel)이 같은 구간이고 ctx는
    // 오름차순이다.
    struct group
    {
        std::vector<session_key> members;
    };
    // What a session keeps in multicast mode.
    // multicast mode에서 세션이 보관하는 것.
    struct membership : service_session
    {
        std::shared_ptr<group> of;
    };

    void send_to_group(backend_shard& shard, const group& g, std::span<const char> payload);

    echo_mode mode_;
    std::size_t group_size_;
    std::size_t shard_index_;
    std::uint64_t data_records_ = 0;
    // The group new sessions join while it has room. An earlier group lives as long as it has members, and its free
    // places stay free.
    //
    // 자리가 있는 동안 새 세션이 들어가는 그룹. 앞선 그룹은 구성원이 있는 동안 살고, 그 빈자리는 비어 있다.
    std::shared_ptr<group> last_;
    // ctxs of the record being built, kept for their capacity
    // 만드는 중인 레코드의 ctx. 용량을 다시 쓰려고 보관한다
    std::vector<std::uint32_t> ctxs_;
};

} // namespace wirecore
