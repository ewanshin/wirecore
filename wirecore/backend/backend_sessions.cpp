#include "wirecore/backend/backend_sessions.h"

#include <functional>

namespace wirecore
{

namespace
{

// tunnel and ctx share one 64-bit word; the odd multiplier spreads the gateway sid over it.
// tunnel과 ctx는 64비트 한 워드를 나눠 쓴다. 홀수 곱셈이 gateway sid를 그 위에 흩는다.
std::uint64_t key_word(const session_key& k) noexcept
{
    return ((std::uint64_t{k.tunnel} << 32) | k.ctx) ^ (k.gateway * 0x9E3779B97F4A7C15ull);
}

} // namespace

// The splitmix64 finalizer over key_word mixes every bit into every other. The shard is this hash modulo the thread
// count, and the gateway hands out sequential ctx values round-robin over its backends, so the low bits must not
// follow the ctx: std::hash is the identity for integers in libstdc++ and libc++. The result is the same on every
// platform.
//
// key_word에 splitmix64 finalizer를 걸어 모든 비트를 서로 섞는다. 샤드는 이 해시를 스레드 수로 나눈 나머지다.
// gateway는 차례로 늘어나는 ctx를 뒷단들에 round-robin으로 나눠 주므로 낮은 비트가 ctx를 따라가면 안 된다.
// libstdc++와 libc++에서 정수의 std::hash는 항등 함수다. 결과는 모든 플랫폼에서 같다.
std::size_t session_key_hash::operator()(const session_key& k) const noexcept
{
    std::uint64_t x = key_word(k);
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<std::size_t>(x);
}

std::size_t shard_index(const session_key& k, std::size_t shards, shard_hash h) noexcept
{
    const std::size_t hash =
        h == shard_hash::identity ? std::hash<std::uint64_t>{}(key_word(k)) : session_key_hash{}(k);
    return hash % shards;
}

} // namespace wirecore
