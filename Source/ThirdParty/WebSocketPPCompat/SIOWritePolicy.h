// Copyright 2026-current Getnamo. All Rights Reserved
#pragma once

#include <websocketpp/transport/asio/endpoint.hpp>
#include <atomic>
#include <functional>
#include <memory>

// Both plugin clients serialize sends and completion handlers on one I/O thread.
// The policy works on already framed and masked messages, including over TLS.
namespace sio_transport
{
    namespace transport = websocketpp::transport;

    template<class Config>
    class WriteConnection : public transport::asio::connection<Config>
    {
        using Base = transport::asio::connection<Config>;
        bool sending = false;
        bool write_posted = false;
        std::string joined;
        std::shared_ptr<std::atomic<size_t>> outstanding;
        size_t pending_bytes = 0;
        std::function<void()> resume;

    public:
        using Base::Base;

        // Frames already batch in write_frame. Do not hold a following small
        // event until the peer acknowledges the preceding TCP segment.
        void enable_low_latency()
        {
            websocketpp::lib::asio::error_code ec;
            this->get_raw_socket().set_option(websocketpp::lib::asio::ip::tcp::no_delay(true), ec);
        }

        // Called on the network thread before submitting an entire event.
        // Each WebSocket++ write drains all currently queued data frames.
        void account_event(const std::shared_ptr<std::atomic<size_t>>& counter, size_t bytes)
        {
            if (!outstanding) outstanding = counter;
            pending_bytes += bytes;
        }

        // Only the Socket.IO drain parks here. The connection's I/O thread
        // serializes registration, completion and teardown.
        void resume_after_write(std::function<void()> fn)
        {
            resume = std::move(fn);
        }

        // Restrict deduplication to dispatches made synchronously by send().
        // In particular, pause/resume, close and control dispatches must still run.
        template<class Connection, class... Args>
        static websocketpp::lib::error_code send_data(Connection& connection, Args&&... args)
        {
            struct SendScope
            {
                bool& active;
                explicit SendScope(bool& flag) : active(flag) { active = true; }
                ~SendScope() { active = false; }
            } scope(connection.sending);
            return connection.send(std::forward<Args>(args)...);
        }

    protected:
        websocketpp::lib::error_code dispatch(transport::dispatch_handler handler)
        {
            // WebSocket++ 0.8.2 posts write_frame for every send until the first
            // handler actually runs. That handler takes the entire pending queue.
            if (sending && write_posted) return {};
            if (sending) write_posted = true;
            return Base::dispatch(std::move(handler));
        }

        using Base::async_write;
        void async_write(const std::vector<transport::buffer>& buffers, transport::write_handler handler)
        {
            write_posted = false;
            if (pending_bytes)
            {
                // Keep the counter tied to this session. A late completion must
                // never return credit to a replacement connection.
                handler = [this, counter = outstanding, bytes = pending_bytes, done = std::move(handler)]
                    (const websocketpp::lib::error_code& ec)
                {
                    counter->fetch_sub(bytes, std::memory_order_relaxed);
                    // Asio holds the connection until this handler returns.
                    // Only a successful write can wake the parked drain.
                    if (!ec && resume)
                    {
                        auto next = std::move(resume);
                        resume = nullptr;
                        Base::dispatch(std::move(next));
                    }
                    done(ec);
                };
                pending_bytes = 0;
            }
            // Fit a 64-event burst of 1 KiB attachments plus framing in one
            // Asio buffer. Bulk frames stay on scatter/gather. WebSocket++
            // permits only one active write, so joined stays valid until completion.
            constexpr size_t MaxPackedBytes = 80 * 1024;
            if (buffers.size() >= 8)
            {
                size_t total = 0;
                for (const auto& part : buffers)
                {
                    if (part.len > 16 * 1024 || part.len > MaxPackedBytes - total)
                        return Base::async_write(buffers, std::move(handler));
                    total += part.len;
                }
                joined.clear();
                joined.reserve(total);
                for (const auto& part : buffers)
                    if (part.len) joined.append(part.buf, part.len);
                return Base::async_write(joined.data(), joined.size(), std::move(handler));
            }
            Base::async_write(buffers, std::move(handler));
        }
    };

    template<class Config>
    struct WriteEndpoint : transport::asio::endpoint<Config>
    {
        using transport_con_type = WriteConnection<Config>;
    };

    template<class Config>
    struct WriteConfig : Config
    {
        // Allow one read to hold a 64 KiB attachment plus WebSocket and
        // Socket.IO headers. Asio still completes as soon as bytes arrive.
        static constexpr size_t connection_read_buffer_size = 64 * 1024 + 512;
        using transport_type = WriteEndpoint<typename Config::transport_config>;
    };
}
