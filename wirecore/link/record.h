#pragma once

// Byte layout of the server-to-server link. A message is known by its length (classify_message):
//   connection notice : empty
//   PING              : 00
//   PONG              : 01
//   batch             : [u32 len][record] [u32 len][record] ...  len = bytes of the record, integers big-endian
//   client record     : control(u8) tunnel(u8) ctx(u32) payload
//   MULTICAST         : control(u8) tunnel(u8) count(u16) ctx(u32) * count payload
//
// 서버 간 link의 바이트 배치. 메시지는 길이로 구분한다(classify_message):
//   연결 알림         : 빈 메시지
//   PING              : 00
//   PONG              : 01
//   묶음              : [u32 len][record] [u32 len][record] ...  len = 레코드의 바이트 수, 정수는 big-endian
//   클라이언트 레코드 : control(u8) tunnel(u8) ctx(u32) payload
//   MULTICAST         : control(u8) tunnel(u8) count(u16) ctx(u32) * count payload

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "wirecore/link/wire.h"
#include "wirecore/lpn/wire.h"

namespace wirecore::link
{

// A batch whose lengths do not add up.
// 길이가 맞지 않는 묶음.
struct protocol_error : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// One decoded record. Only the fields of its kind are set. The spans point into the batch.
// 디코드한 레코드 하나. 그 종류의 필드만 채운다. span은 묶음 안을 가리킨다.
struct record
{
    control c{};
    std::uint8_t tunnel = 0;        // client, MULTICAST / 클라이언트, MULTICAST
    std::uint32_t ctx = 0;          // client / 클라이언트
    std::span<const char> payload;  // client, MULTICAST / 클라이언트, MULTICAST
    std::uint16_t count = 0;        // MULTICAST
    std::span<const char> ctx_list; // MULTICAST: count big-endian u32 / big-endian u32 count개

    // The i-th ctx of a MULTICAST. i < count.
    // MULTICAST의 i번째 ctx. i < count.
    std::uint32_t multicast_ctx(std::size_t i) const
    {
        return lpn::get_u32(ctx_list.data() + i * sizeof(std::uint32_t));
    }
};

// Grows the batch by one record of `size` bytes, writes its length and returns where the record starts.
// 묶음에 `size`바이트 레코드 자리를 늘리고 길이를 쓴 뒤 레코드의 시작 위치를 반환한다.
inline char* append_record(std::vector<char>& batch, std::size_t size)
{
    const std::size_t at = batch.size();
    batch.resize(at + RECORD_LEN_SIZE + size);
    lpn::put_u32(batch.data() + at, static_cast<std::uint32_t>(size));
    return batch.data() + at + RECORD_LEN_SIZE;
}

// The bytes a client record with a `payload`-byte payload adds to a batch, its length field included.
// 페이로드가 `payload`바이트인 클라이언트 레코드가 묶음에 더하는 바이트 수. 길이 필드를 포함한다.
inline constexpr std::size_t client_record_size(std::size_t payload) noexcept
{
    return RECORD_LEN_SIZE + CLIENT_HEADER_SIZE + payload;
}

// The bytes a MULTICAST to `count` ctxs with a `payload`-byte payload adds to a batch, its length field included.
// ctx `count`개에게 가는, 페이로드가 `payload`바이트인 MULTICAST가 묶음에 더하는 바이트 수. 길이 필드를 포함한다.
inline constexpr std::size_t multicast_record_size(std::size_t count, std::size_t payload) noexcept
{
    return RECORD_LEN_SIZE + MULTICAST_HEADER_SIZE + count * sizeof(std::uint32_t) + payload;
}

// Appends a client record. MULTICAST has its own function.
// 클라이언트 레코드를 덧붙인다. MULTICAST는 따로 함수가 있다.
inline void append_client(std::vector<char>& batch, control c, std::uint8_t tunnel, std::uint32_t ctx,
                          std::span<const char> payload = {})
{
    switch (c)
    {
    case control::connect:
    case control::disconnect:
    case control::data:
    case control::failed:
    case control::keepalive:
    case control::close:
    {
        break;
    }
    default:
    {
        throw std::invalid_argument("not a client record control");
    }
    }

    char* p = append_record(batch, CLIENT_HEADER_SIZE + payload.size());
    p[0] = static_cast<char>(c);
    p[1] = static_cast<char>(tunnel);
    lpn::put_u32(p + 2, ctx);
    std::copy(payload.begin(), payload.end(), p + CLIENT_HEADER_SIZE);
}

// Appends one payload for 1..MAX_MULTICAST ctxs.
// ctx 1..MAX_MULTICAST개에게 보낼 페이로드 하나를 덧붙인다.
inline void append_multicast(std::vector<char>& batch, std::uint8_t tunnel, std::span<const std::uint32_t> ctxs,
                             std::span<const char> payload)
{
    if (ctxs.empty() || ctxs.size() > MAX_MULTICAST)
    {
        throw std::invalid_argument("MULTICAST needs 1..65535 ctxs");
    }

    char* p = append_record(batch, MULTICAST_HEADER_SIZE + ctxs.size() * sizeof(std::uint32_t) + payload.size());
    p[0] = static_cast<char>(control::multicast);
    p[1] = static_cast<char>(tunnel);
    lpn::put_u16(p + 2, static_cast<std::uint16_t>(ctxs.size()));
    p += MULTICAST_HEADER_SIZE;
    for (const std::uint32_t ctx : ctxs)
    {
        lpn::put_u32(p, ctx);
        p += sizeof(std::uint32_t);
    }
    std::copy(payload.begin(), payload.end(), p);
}

// Calls f(const record&) for every record of the batch, in order. A record with an unknown control is not passed
// to f; the return value is the number of those, for the caller to log.
// A bad length throws protocol_error. Each record is checked just before its call, so the records before the bad
// one have already been delivered.
//
// 묶음의 모든 레코드에 순서대로 f(const record&)를 부른다. control을 모르는 레코드는 f에 넘기지 않는다.
// 반환값은 그런 레코드의 수이고 호출자가 로그를 남긴다.
// 길이가 잘못되면 protocol_error를 던진다. 레코드는 호출 직전에 하나씩 검사하므로 잘못된 레코드 앞의
// 레코드는 이미 전달된 뒤다.
template <class F>
std::size_t for_each_record(std::span<const char> batch, F&& f)
{
    std::size_t skipped = 0;
    while (!batch.empty())
    {
        if (batch.size() < RECORD_LEN_SIZE)
        {
            throw protocol_error("truncated record length");
        }
        const std::size_t size = lpn::get_u32(batch.data());
        batch = batch.subspan(RECORD_LEN_SIZE);
        if (size == 0 || size > batch.size())
        {
            throw protocol_error("bad record length");
        }
        const std::span<const char> body = batch.first(size);
        batch = batch.subspan(size);

        record r;
        r.c = static_cast<control>(static_cast<unsigned char>(body[0]));
        switch (r.c)
        {
        case control::connect:
        case control::disconnect:
        case control::data:
        case control::failed:
        case control::keepalive:
        case control::close:
        {
            if (body.size() < CLIENT_HEADER_SIZE)
            {
                throw protocol_error("short client record");
            }
            r.tunnel = static_cast<std::uint8_t>(body[1]);
            r.ctx = lpn::get_u32(body.data() + 2);
            r.payload = body.subspan(CLIENT_HEADER_SIZE);
            break;
        }
        case control::multicast:
        {
            if (body.size() < MULTICAST_HEADER_SIZE)
            {
                throw protocol_error("short MULTICAST record");
            }
            r.tunnel = static_cast<std::uint8_t>(body[1]);
            r.count = lpn::get_u16(body.data() + 2);
            const std::size_t list_size = r.count * sizeof(std::uint32_t);
            if (r.count == 0 || list_size > body.size() - MULTICAST_HEADER_SIZE)
            {
                throw protocol_error("bad MULTICAST count");
            }
            r.ctx_list = body.subspan(MULTICAST_HEADER_SIZE, list_size);
            r.payload = body.subspan(MULTICAST_HEADER_SIZE + list_size);
            break;
        }
        default:
        {
            ++skipped;
            continue;
        }
        }
        f(static_cast<const record&>(r));
    }
    return skipped;
}

// The kind of a ZeroMQ message.
// ZeroMQ 메시지의 종류.
enum class message_kind : std::uint8_t
{
    connection_notice, // empty: a new connection of that peer / 빈 메시지: 그 상대의 새 연결
    ping,
    pong,
    batch,
    malformed,
};

// The kind of a message, from its length and, for one byte, its value. A batch is only sized here: its records
// are checked by for_each_record.
//
// 메시지의 종류. 길이로, 1바이트면 그 값으로 정한다. 묶음은 여기서 크기만 본다. 레코드는 for_each_record가
// 검사한다.
inline message_kind classify_message(std::span<const char> msg) noexcept
{
    if (msg.empty())
    {
        return message_kind::connection_notice;
    }
    if (msg.size() == 1)
    {
        if (msg[0] == PING_BYTE)
        {
            return message_kind::ping;
        }
        if (msg[0] == PONG_BYTE)
        {
            return message_kind::pong;
        }
        return message_kind::malformed;
    }
    if (msg.size() < MIN_BATCH_MESSAGE_SIZE)
    {
        return message_kind::malformed;
    }
    return message_kind::batch;
}

// The routing id of a gateway's DEALER: its sid, big-endian.
// gateway DEALER의 routing id: 그 sid, big-endian.
inline std::array<char, ROUTING_ID_SIZE> routing_id(std::uint64_t sid)
{
    std::array<char, ROUTING_ID_SIZE> id{};
    lpn::put_u64(id.data(), sid);
    return id;
}

// The sid in a routing id, or nullopt when it is not ROUTING_ID_SIZE bytes.
// routing id 안의 sid. ROUTING_ID_SIZE 바이트가 아니면 nullopt.
inline std::optional<std::uint64_t> routing_id_sid(std::span<const char> id)
{
    if (id.size() != ROUTING_ID_SIZE)
    {
        return std::nullopt;
    }
    return lpn::get_u64(id.data());
}

} // namespace wirecore::link
