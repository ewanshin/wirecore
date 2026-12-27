#include "wirecore/link/link_sender.h"

#include <cerrno>
#include <cstring>
#include <utility>

#include <zmq.h>

#include "wirecore/logging/server_log.h"

namespace wirecore
{

namespace
{

// Called by ZeroMQ when the last copy of the message is released, on whichever thread that is.
// 메시지의 마지막 사본이 풀릴 때 ZeroMQ가 부른다. 어느 스레드에서든 부를 수 있다.
void free_batch(void*, void* hint)
{
    delete static_cast<std::vector<char>*>(hint);
}

} // namespace

link_sender::link_sender(void* socket)
    : socket_(socket)
{}

link_sender::link_sender(link_sender&& other) noexcept
    : socket_(std::exchange(other.socket_, nullptr))
{}

link_sender& link_sender::operator=(link_sender&& other) noexcept
{
    socket_ = std::exchange(other.socket_, nullptr);
    return *this;
}

void link_sender::send(std::uint64_t peer, std::uint32_t generation, std::vector<char>&& batch)
{
    if (batch.empty())
    {
        return;
    }
    if (socket_ == nullptr)
    {
        server_log.error("[link] send on an empty link_sender");
        return;
    }

    auto* owned = new std::vector<char>(std::move(batch));
    zmq_msg_t message;
    if (zmq_msg_init_data(&message, owned->data(), owned->size(), free_batch, owned) != 0)
    {
        delete owned;
        const int e = zmq_errno();
        server_log.error("[link] inproc message failed: ", zmq_strerror(e), " (", e, ")");
        return;
    }

    char head[HEAD_SIZE];
    std::memcpy(head, &peer, sizeof(peer));
    std::memcpy(head + sizeof(peer), &generation, sizeof(generation));
    if (zmq_send(socket_, head, sizeof(head), ZMQ_SNDMORE) < 0)
    {
        const int e = zmq_errno();
        server_log.error("[link] inproc send failed: ", zmq_strerror(e), " (", e, ")");
        zmq_msg_close(&message);
        return;
    }
    if (zmq_msg_send(&message, socket_, 0) < 0)
    {
        const int e = zmq_errno();
        server_log.error("[link] inproc send failed: ", zmq_strerror(e), " (", e, ")");
        zmq_msg_close(&message);
    }
}

} // namespace wirecore
