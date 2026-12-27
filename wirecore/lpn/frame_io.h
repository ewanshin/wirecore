#pragma once

// asio helpers that move whole LPN frames over a stream.
// 스트림 위로 LPN 프레임을 통째로 옮기는 asio 헬퍼다.

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <asio.hpp>

#include "wirecore/lpn/frame.h"
#include "wirecore/lpn/wire.h"

namespace wirecore::lpn
{

// The L1 length check shared by read_frame and frame_reader. Throws protocol_error.
// read_frame과 frame_reader가 함께 쓰는 L1 길이 검사다. protocol_error를 던진다.
inline void check_frame_len(std::uint32_t frame_len)
{
    if (frame_len > MAX_FRAME_SIZE)
        throw protocol_error("frame_len " + std::to_string(frame_len) + " exceeds MAX_FRAME_SIZE");
    if (frame_len < LPN_HEADER_SIZE)
        throw protocol_error("frame_len shorter than the LPN header");
}

// Reads exactly one frame. Throws std::system_error on I/O error and protocol_error on a bad frame.
// The L1 length is checked against MAX_FRAME_SIZE before anything is allocated.
//
// 정확히 프레임 하나를 읽는다. I/O 오류에는 std::system_error를, 잘못된 프레임에는 protocol_error를 던진다.
// 무엇이든 할당하기 전에 L1 길이를 MAX_FRAME_SIZE와 비교한다.
template <class AsyncReadStream>
asio::awaitable<frame> read_frame(AsyncReadStream& stream)
{
    char len_buf[FRAME_LEN_SIZE];
    co_await asio::async_read(stream, asio::buffer(len_buf), asio::use_awaitable);

    const std::uint32_t frame_len = get_u32(len_buf);
    check_frame_len(frame_len);

    std::vector<char> body(frame_len);
    co_await asio::async_read(stream, asio::buffer(body), asio::use_awaitable);
    co_return decode_body(body);
}

// A receive buffer that turns whatever a read returned into whole frames. The caller reads into prepare(), commits
// what arrived, then takes next() until it returns nullopt. One read can then hold many frames, or part of one.
// The buffer starts at INITIAL_CAPACITY. It grows only when a header announces a frame that does not fit, to exactly
// that frame. It shrinks back to INITIAL_CAPACITY once every byte has been taken. When next() returns nullopt, the
// partial frame left over is at the front. Nothing here touches a socket.
//
// 읽기가 돌려준 것을 통째인 프레임으로 바꾸는 수신 버퍼다. 호출자는 prepare()로 읽고, 도착한 만큼 commit하고,
// next()가 nullopt를 돌려줄 때까지 꺼낸다. 그래서 읽기 한 번에 프레임 여럿이나 프레임의 일부가 들어 있을 수 있다.
// 버퍼는 INITIAL_CAPACITY에서 시작한다. 헤더가 들어가지 않는 프레임을 알릴 때만 정확히 그 프레임 크기로 자란다.
// 모든 바이트를 꺼내면 INITIAL_CAPACITY로 다시 줄어든다. next()가 nullopt를 돌려줄 때 남은 부분 프레임은 앞에
// 있다. 여기서는 소켓을 만지지 않는다.
class frame_reader
{
public:
    static constexpr std::size_t INITIAL_CAPACITY = 1024;

    frame_reader()
        : buf_(INITIAL_CAPACITY)
    {}

    // The free space after the buffered bytes; never empty when next() returned nullopt since the last commit().
    // A partial frame at the end of the buffer is moved to the front first.
    //
    // 버퍼에 든 바이트 뒤의 빈 자리다. 마지막 commit() 뒤 next()가 nullopt를 돌려줬다면 비어 있지 않다.
    // 버퍼 끝에 걸친 부분 프레임은 먼저 앞으로 옮긴다.
    asio::mutable_buffer prepare()
    {
        if (end_ == buf_.size())
        {
            compact();
        }
        assert(end_ < buf_.size());
        return asio::buffer(buf_.data() + end_, buf_.size() - end_);
    }

    // n bytes were written into prepare()'s buffer.
    // prepare()의 버퍼에 n바이트를 썼다.
    void commit(std::size_t n)
    {
        assert(n <= buf_.size() - end_);
        end_ += n;
    }

    // The next complete frame, or nullopt when the buffered bytes do not hold one yet. Throws protocol_error on a
    // bad length (as soon as its 4 bytes are in, before the buffer grows for it) or a bad body (decode_body).
    //
    // 다음 완성된 프레임. 버퍼의 바이트가 아직 프레임 하나를 담지 못하면 nullopt. 길이가 잘못됐으면(4바이트가 들어온
    // 즉시, 버퍼가 그만큼 자라기 전에) 또는 본문이 잘못됐으면(decode_body) protocol_error를 던진다.
    std::optional<frame> next()
    {
        if (buffered() < FRAME_LEN_SIZE)
        {
            compact();
            return std::nullopt;
        }
        const std::uint32_t frame_len = get_u32(buf_.data() + begin_);
        check_frame_len(frame_len);
        const std::size_t total = FRAME_LEN_SIZE + frame_len;
        if (buffered() < total)
        {
            make_room(total);
            return std::nullopt;
        }
        const std::span<const char> body(buf_.data() + begin_ + FRAME_LEN_SIZE, frame_len);
        frame f = decode_body(body);
        begin_ += total;
        if (begin_ == end_)
        {
            reset();
        }
        return f;
    }

    // bytes held, complete or not
    // 들고 있는 바이트. 완성됐든 아니든
    std::size_t buffered() const noexcept
    {
        return end_ - begin_;
    }

    std::size_t capacity() const noexcept
    {
        return buf_.size();
    }

private:
    // Every byte was taken: start again at the front, at INITIAL_CAPACITY.
    // 모든 바이트를 꺼냈다. 앞에서, INITIAL_CAPACITY로 다시 시작한다.
    void reset()
    {
        begin_ = 0;
        end_ = 0;
        if (buf_.size() > INITIAL_CAPACITY)
        {
            std::vector<char>(INITIAL_CAPACITY).swap(buf_);
        }
    }

    // Moves the buffered bytes to the front.
    // 버퍼에 든 바이트를 앞으로 옮긴다.
    void compact()
    {
        if (begin_ == 0)
        {
            return;
        }
        std::copy(buf_.begin() + static_cast<std::ptrdiff_t>(begin_), buf_.begin() + static_cast<std::ptrdiff_t>(end_),
                  buf_.begin());
        end_ -= begin_;
        begin_ = 0;
    }

    // The partial frame at begin_ is `total` bytes long: move it to the front, into a buffer of exactly `total`
    // bytes when the current one is smaller.
    //
    // begin_의 부분 프레임은 `total`바이트다. 그것을 앞으로 옮긴다. 지금 버퍼가 더 작으면 정확히 `total`바이트인
    // 버퍼로 옮긴다.
    void make_room(std::size_t total)
    {
        if (total <= buf_.size())
        {
            compact();
            return;
        }
        std::vector<char> bigger(total);
        std::copy(buf_.begin() + static_cast<std::ptrdiff_t>(begin_), buf_.begin() + static_cast<std::ptrdiff_t>(end_),
                  bigger.begin());
        end_ -= begin_;
        begin_ = 0;
        buf_.swap(bigger);
    }

    std::vector<char> buf_;
    // first byte not yet taken
    // 아직 꺼내지 않은 첫 바이트
    std::size_t begin_ = 0;
    // one past the last buffered byte
    // 버퍼에 든 마지막 바이트의 다음
    std::size_t end_ = 0;
};

// Encodes and writes one frame. asio::async_write only returns after every byte was accepted, so
// one call never leaves a partial packet on the wire. Callers must not overlap two writes on the
// same stream (the server's session serialises them through its send queue).
//
// 프레임 하나를 인코딩해 쓴다. asio::async_write는 모든 바이트가 받아들여진 뒤에야 반환하므로
// 한 번의 호출이 와이어에 패킷 일부만 남기는 일은 없다. 호출자는 같은 스트림에 두 쓰기를 겹쳐서는
// 안 된다 (서버의 세션은 송신 큐로 쓰기를 직렬화한다).
template <class AsyncWriteStream>
asio::awaitable<void> async_write_frame(AsyncWriteStream& stream, const frame& f)
{
    const std::vector<char> bytes = encode(f);
    co_await asio::async_write(stream, asio::buffer(bytes), asio::use_awaitable);
}

// Blocking variant for the clients, which send little and only from one thread.
// 클라이언트용 블로킹 버전이다. 클라이언트는 조금만 보내고 한 스레드에서만 보낸다.
template <class SyncWriteStream>
void write_frame(SyncWriteStream& stream, const frame& f)
{
    const std::vector<char> bytes = encode(f);
    asio::write(stream, asio::buffer(bytes));
}

// An encoded packet owned by reference count. A broadcast encodes once and hands the same buffer
// to every recipient's send queue; the bytes are freed when the last write completes.
//
// 참조 카운트로 소유하는 인코딩된 패킷이다. 브로드캐스트는 한 번만 인코딩하고 같은 버퍼를
// 모든 수신자의 송신 큐에 넘긴다. 마지막 쓰기가 끝나면 바이트가 해제된다.
using shared_buffer = std::shared_ptr<const std::vector<char>>;

// Encoded packet that can be queued on many sessions without copying.
// 복사 없이 여러 세션에 큐잉할 수 있는 인코딩된 패킷이다.
inline shared_buffer make_shared_buffer(const frame& f)
{
    return std::make_shared<const std::vector<char>>(encode(f));
}

} // namespace wirecore::lpn
