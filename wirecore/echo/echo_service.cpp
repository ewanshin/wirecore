#include "wirecore/echo/echo_service.h"

#include <algorithm>
#include <cassert>
#include <tuple>

#include "wirecore/backend/backend_shard.h"
#include "wirecore/link/wire.h"
#include "wirecore/logging/server_log.h"

namespace wirecore
{

namespace
{

// The order of a group's members.
// 그룹 구성원의 순서.
bool member_before(const session_key& a, const session_key& b)
{
    return std::tie(a.gateway, a.tunnel, a.ctx) < std::tie(b.gateway, b.tunnel, b.ctx);
}

} // namespace

echo_options read_echo_options(const wirecore::config::echo_config& c, std::vector<std::string>& problems)
{
    echo_options out;
    if (c.has_mode())
    {
        if (c.mode() == "echo")
        {
            out.mode = echo_mode::echo;
        }
        else if (c.mode() == "sink")
        {
            out.mode = echo_mode::sink;
        }
        else if (c.mode() == "multicast")
        {
            out.mode = echo_mode::multicast;
        }
        else
        {
            problems.push_back("mode: expected echo|sink|multicast, got '" + c.mode() + "'");
        }
    }
    if (c.group_size() > link::MAX_MULTICAST)
    {
        problems.push_back("group_size: must be 1.." + std::to_string(link::MAX_MULTICAST) + ", got " +
                           std::to_string(c.group_size()));
    }
    else if (c.group_size() != 0)
    {
        out.group_size = c.group_size();
    }
    return out;
}

std::optional<shard_hash> read_shard_hash(const wirecore::config::echo_config& c, std::vector<std::string>& problems)
{
    if (!c.has_shard_hash())
    {
        return std::nullopt;
    }
    if (c.shard_hash() == "mixed")
    {
        return shard_hash::mixed;
    }
    if (c.shard_hash() == "identity")
    {
        return shard_hash::identity;
    }
    problems.push_back("shard_hash: expected mixed|identity, got '" + c.shard_hash() + "'");
    return std::nullopt;
}

echo_service::echo_service(echo_mode mode, std::size_t group_size, std::size_t shard_index)
    : mode_(mode),
      group_size_(group_size),
      shard_index_(shard_index)
{}

echo_service::~echo_service()
{
    server_log.info("echo: shard ", shard_index_, " data records received=", data_records_);
}

std::unique_ptr<service_session> echo_service::on_open(backend_shard&, const session_key& k)
{
    if (mode_ != echo_mode::multicast)
    {
        return nullptr;
    }
    if (!last_ || last_->members.size() >= group_size_)
    {
        last_ = std::make_shared<group>();
    }
    auto& members = last_->members;
    members.insert(std::lower_bound(members.begin(), members.end(), k, member_before), k);
    auto made = std::make_unique<membership>();
    made->of = last_;
    return made;
}

void echo_service::on_data(backend_shard& shard, const session_key& k, service_session* s,
                           std::span<const char> payload)
{
    ++data_records_;
    switch (mode_)
    {
    case echo_mode::echo:
    {
        shard.send_data(k, payload);
        break;
    }
    case echo_mode::sink:
    {
        break;
    }
    case echo_mode::multicast:
    {
        send_to_group(shard, *static_cast<membership*>(s)->of, payload);
        break;
    }
    }
}

void echo_service::on_close(backend_shard&, const session_key& k, service_session* s, close_reason)
{
    if (s == nullptr)
    {
        return;
    }
    // Only multicast keeps something per session. on_open put the key in its group, so it is there; the check keeps
    // a broken table from erasing another member.
    //
    // multicast만 세션마다 보관하는 것이 있다. on_open이 키를 그룹에 넣었으므로 키는 거기 있다. 검사는 깨진 표가
    // 다른 구성원을 지우지 않게 한다.
    auto& members = static_cast<membership*>(s)->of->members;
    const auto it = std::lower_bound(members.begin(), members.end(), k, member_before);
    const bool found = it != members.end() && *it == k;
    assert(found);
    if (found)
    {
        members.erase(it);
    }
}

// send_multicast calls no callback, so the members stay as they are while this walks them.
// send_multicast는 콜백을 부르지 않으므로 여기서 구성원을 도는 동안 그대로다.
void echo_service::send_to_group(backend_shard& shard, const group& g, std::span<const char> payload)
{
    const std::vector<session_key>& members = g.members;
    std::size_t next = 0;
    while (next < members.size())
    {
        const session_key& first = members[next];
        ctxs_.clear();
        while (next < members.size() && members[next].gateway == first.gateway && members[next].tunnel == first.tunnel)
        {
            ctxs_.push_back(members[next].ctx);
            ++next;
        }
        shard.send_multicast(first.gateway, first.tunnel, ctxs_, payload);
    }
}

} // namespace wirecore
