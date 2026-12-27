#pragma once

// The sessions of a backend. A backend has no connection per client, only records, so a session is named by
// (gateway sid, tunnel, ctx). It is made by CONNECT and removed by DISCONNECT, by silence (expire) or with its
// gateway (drop_gateway). One thread uses a table.
//
// 뒷단의 세션. 뒷단에는 클라이언트마다의 연결이 없고 레코드만 있으므로 세션의 이름은 (gateway sid, tunnel, ctx)다.
// CONNECT로 생기고 DISCONNECT, 조용함(expire), gateway와 함께(drop_gateway) 사라진다. 표 하나는 스레드 하나가
// 쓴다.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wirecore
{

struct session_key
{
    std::uint64_t gateway; // the gateway's sid / gateway의 sid
    std::uint8_t tunnel;
    std::uint32_t ctx; // names the client connection at that gateway / 그 gateway에서 클라이언트 연결을 가리킨다

    friend bool operator==(const session_key&, const session_key&) = default;
};

struct session_key_hash
{
    std::size_t operator()(const session_key& k) const noexcept;
};

// How a session key picks its shard.
// 세션 키가 샤드를 고르는 방법.
enum class shard_hash
{
    mixed, // session_key_hash (splitmix64); the default / session_key_hash(splitmix64). 기본값
    // the hash before f6ab009: std::hash<std::uint64_t> of the same word, which returns the word itself in libstdc++
    // and libc++ but not in MSVC; for measurement only
    //
    // f6ab009 이전의 해시: 같은 워드의 std::hash<std::uint64_t>. libstdc++와 libc++에서는 워드를 그대로 돌려주고
    // MSVC에서는 아니다. 측정 전용
    identity,
};

// The shard of `k` among `shards` (at least 1). It does not change session_key_hash, which keys the session maps.
// `shards`(1 이상)개 중 `k`의 샤드. 세션 map의 키인 session_key_hash는 바뀌지 않는다.
std::size_t shard_index(const session_key& k, std::size_t shards, shard_hash h) noexcept;

// T is what the backend keeps per session; it is default constructed.
// T는 뒷단이 세션마다 보관하는 것이다. 기본 생성한다.
template <class T>
class backend_sessions
{
public:
    explicit backend_sessions(std::chrono::milliseconds timeout)
        : timeout_(timeout)
    {}

    // A new session. An existing one under the key is removed first: the same key again is a new session.
    // The pointer stays valid until the session is removed.
    //
    // 새 세션. 그 키의 기존 세션은 먼저 지운다. 같은 키를 다시 열면 새 세션이다.
    // 포인터는 세션이 지워질 때까지 유효하다.
    T* open(const session_key& k)
    {
        sessions_.erase(k);
        entry& e = sessions_[k];
        e.last_seen = std::chrono::steady_clock::now();
        return &e.value;
    }

    // nullptr when there is none. Finding a session counts as hearing from it.
    // 없으면 nullptr. 세션을 찾으면 그 세션에게서 들은 것으로 센다.
    T* find(const session_key& k)
    {
        const auto it = sessions_.find(k);
        if (it == sessions_.end())
        {
            return nullptr;
        }
        it->second.last_seen = std::chrono::steady_clock::now();
        return &it->second.value;
    }

    bool close(const session_key& k)
    {
        return sessions_.erase(k) != 0;
    }

    // Removes the session and returns its value, or nullopt when there is none. The value outlives the entry, so
    // the caller can finish the session after it is out of the table.
    //
    // 세션을 지우고 그 값을 반환한다. 없으면 nullopt. 값은 항목보다 오래 살아서, 호출자는 세션이 표에서 빠진 뒤에
    // 그것을 마무리할 수 있다.
    std::optional<T> take(const session_key& k)
    {
        const auto it = sessions_.find(k);
        if (it == sessions_.end())
        {
            return std::nullopt;
        }
        std::optional<T> value(std::move(it->second.value));
        sessions_.erase(it);
        return value;
    }

    using taken = std::vector<std::pair<session_key, T>>;

    // Removes every session of one gateway and returns them.
    // gateway 하나의 세션을 모두 지우고 그것들을 반환한다.
    taken take_gateway(std::uint64_t gateway)
    {
        return take_where(
            [gateway](const session_key& k, const auto&)
            {
                return k.gateway == gateway;
            });
    }

    // Removes every session not heard from for `timeout` at `now` and returns them.
    // `now` 기준으로 `timeout` 동안 들은 것이 없는 세션을 모두 지우고 그것들을 반환한다.
    taken take_expired(std::chrono::steady_clock::time_point now)
    {
        return take_where(
            [&](const session_key&, const entry& e)
            {
                return now - e.last_seen >= timeout_;
            });
    }

    // Removes every session and returns them.
    // 모든 세션을 지우고 그것들을 반환한다.
    taken take_all()
    {
        return take_where(
            [](const session_key&, const auto&)
            {
                return true;
            });
    }

    // Removes every session of one gateway and returns how many there were.
    // gateway 하나의 세션을 모두 지우고 그 수를 반환한다.
    std::size_t drop_gateway(std::uint64_t gateway)
    {
        return take_gateway(gateway).size();
    }

    // Removes every session not heard from for `timeout` at `now` and returns their keys.
    // `now` 기준으로 `timeout` 동안 들은 것이 없는 세션을 모두 지우고 그 키들을 반환한다.
    std::vector<session_key> expire(std::chrono::steady_clock::time_point now)
    {
        std::vector<session_key> keys;
        for (auto& [k, value] : take_expired(now))
        {
            keys.push_back(k);
        }
        return keys;
    }

    std::size_t size() const
    {
        return sessions_.size();
    }

private:
    struct entry
    {
        T value{};
        std::chrono::steady_clock::time_point last_seen;
    };

    template <class Pred>
    taken take_where(Pred&& pick)
    {
        taken out;
        for (auto it = sessions_.begin(); it != sessions_.end();)
        {
            if (pick(it->first, it->second))
            {
                out.emplace_back(it->first, std::move(it->second.value));
                it = sessions_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        return out;
    }

    std::chrono::milliseconds timeout_;
    std::unordered_map<session_key, entry, session_key_hash> sessions_;
};

} // namespace wirecore
