// Modifications Copyright 2018-current Getnamo. All Rights Reserved

//
//  sio_client_impl.cpp
//  SioChatDemo
//
//  Created by Melo Yao on 4/3/15.
//  Copyright (c) 2015 Melo Yao. All rights reserved.
//

/* This disables two things:
   1) error 4503 where MSVC complains about
	  decorated names being too long. There's no way around
	  this.
   2) We also disable a security error triggered by
	  websocketpp not using checked iterators.
*/
#ifdef _MSC_VER
#pragma warning(disable : 4503)
#define _SCL_SECURE_NO_WARNINGS
#endif

/* For this code, we will use standalone ASIO
   and websocketpp in C++11 mode only */
#define ASIO_STANDALONE
#define _WEBSOCKETPP_CPP11_STL_

#include "sio_client_impl.h"
#include <sstream>
#include <mutex>
#include <cmath>
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if SIO_TLS
#include "Modules/ModuleManager.h"
#include "SslModule.h"
#include "Interfaces/ISslCertificateManager.h"

THIRD_PARTY_INCLUDES_START
#define UI UI_ST
#include <asio/ssl/rfc2818_verification.hpp>
#include <openssl/x509.h>
#undef UI
THIRD_PARTY_INCLUDES_END
#endif

// Comment this out to disable handshake logging to stdout
#define SIO_LIB_DEBUG 0

using namespace std;

#if defined(SIO_LIB_DEBUG) && SIO_LIB_DEBUG
#define DEBUG_LOG(CategoryName, Verbosity, Format, ...) UE_LOG(CategoryName, Verbosity, Format, ##__VA_ARGS__)
#else
#define DEBUG_LOG(CategoryName, Verbosity, Format, ...)
#endif

#define LOG(x)

using std::chrono::milliseconds;

namespace sio
{
    /*************************public:*************************/
    template<typename client_type>
    client_impl<client_type>::client_impl() :
        m_ping_interval(0),
        m_ping_timeout(0),
        m_network_thread(),
        m_con_state(con_closed),
        m_reconn_delay(5000),
        m_reconn_delay_max(25000),
        m_reconn_attempts(0xFFFFFFFF),
        m_reconn_made(0),
        m_path("socket.io")
    {
        using websocketpp::log::alevel;
#ifndef DEBUG
        m_client.clear_access_channels(alevel::all);
        m_client.set_access_channels(alevel::connect | alevel::disconnect | alevel::app);
#endif
        // Initialize the Asio transport policy
        m_client.init_asio();

        // Bind the clients we are using
        using std::placeholders::_1;
        using std::placeholders::_2;

        m_client.set_open_handler(std::bind(&client_impl<client_type>::on_open, this, _1));
        m_client.set_close_handler(std::bind(&client_impl<client_type>::on_close, this, _1));
        m_client.set_fail_handler(std::bind(&client_impl<client_type>::on_fail, this, _1));
        m_client.set_message_handler(std::bind(&client_impl<client_type>::on_message, this, _1, _2));
        m_packet_mgr.set_decode_callback(std::bind(&client_impl<client_type>::on_decode, this, _1));
        template_init();
    }

    template<typename client_type>
    client_impl<client_type>::~client_impl()
    {
        this->sockets_invoke_void(socket_on_close());
        sync_close();
    }

    template<typename client_type>
    void client_impl<client_type>::connect(const string& uri, const map<string, string>& query, const map<string, string>& headers, const message::ptr& auth, const std::string& path /*= "socket.io"*/)
    {
        const unsigned close_requests = m_close_requests;
        lock_guard<mutex> thread_guard(m_thread_mutex);

        if (m_reconn_timer)
        {
            m_reconn_timer->cancel();
            m_reconn_timer.reset();
        }
        if (m_network_thread)
        {
            if (m_con_state == con_closing || m_con_state == con_closed)
            {
                //if client is closing, join to wait.
                //if client is closed, still need to join,
                //but in closed case,join will return immediately.
                m_network_thread->join();
                m_network_thread.reset();//defensive
            }
            else
            {
                //if we are connected, do nothing.
                return;
            }
        }
        if (m_close_requests != close_requests)
        {
            //closed while we waited for the previous connection
            m_con_state = con_closed;
            return;
        }
        m_con_state = con_opening;
        m_reconn_made = 0;

#if SIO_TLS && WITH_SSL
        //The handshake runs on the network thread, look the module up here
        if (!m_certificate_manager)
        {
            if (FSslModule* SslModule = FModuleManager::GetModulePtr<FSslModule>(TEXT("SSL")))
            {
                m_certificate_manager = &SslModule->GetCertificateManager();
            }
        }
#endif

        if (!uri.empty())
        {
            m_base_url = uri;
        }

        set_query(query);

        m_http_headers = headers;
		m_auth = auth;
        for (std::map<const std::string, socket::ptr>::iterator it = m_sockets.begin(); it != m_sockets.end(); ++it)
        {
            it->second.get()->set_auth(m_auth);
            it->second->connect();  //explicit connect clears a previous rejection, sent once the transport opens
        }

        if (path != ""){
            m_path = path;
        }

        this->reset_states();
        m_client.get_io_service().dispatch(std::bind(&client_impl<client_type>::connect_impl, this, m_base_url));
        m_network_thread.reset(new thread(std::bind(&client_impl<client_type>::run_loop, this)));//uri lifecycle?

        if (m_close_requests != close_requests)
        {
            //a close() since the check above may have been overwritten by con_opening
            request_close();
        }
    }

    template<typename client_type>
    socket::ptr const& client_impl<client_type>::socket(string const& nsp)
    {
        lock_guard<mutex> guard(m_socket_mutex);
        return find_or_create_socket(nsp);
    }

    template<typename client_type>
    socket::ptr client_impl<client_type>::socket_shared(string const& nsp)
    {
        // Copied under the lock, the network thread can erase the map entry socket() refers to
        lock_guard<mutex> guard(m_socket_mutex);
        return find_or_create_socket(nsp);
    }

    // Caller holds m_socket_mutex
    template<typename client_type>
    socket::ptr const& client_impl<client_type>::find_or_create_socket(string const& nsp)
    {
        string aux;
        if (nsp == "")
        {
            aux = "/";
        }
        else if (nsp[0] != '/')
        {
            aux.append("/", 1);
            aux.append(nsp);
        }
        else
        {
            aux = nsp;
        }

        auto it = m_sockets.find(aux);
        if (it != m_sockets.end())
        {
            it->second->set_auth(m_auth);
            return it->second;
        }
        else
        {
            shared_ptr<sio::socket> newSocket = shared_ptr<sio::socket>(new sio::socket(this, aux, m_auth));
            pair<const string, socket::ptr> p(aux, newSocket);
            return (m_sockets.insert(p).first)->second;
        }
    }

    template<typename client_type>
    void client_impl<client_type>::close()
    {
        ++m_close_requests;
        request_close();
    }

    template<typename client_type>
    void client_impl<client_type>::request_close()
    {
        m_con_state = con_closing;
        this->sockets_invoke_void(&sio::socket::close);
        m_client.get_io_service().dispatch(std::bind(&client_impl<client_type>::close_impl, this, close::status::normal, "End by user"));
    }

    template<typename client_type>
    void client_impl<client_type>::sync_close()
    {
        // Outside the lock, a connect() holding it may be waiting for this very close
        close();

        {
            lock_guard<mutex> thread_guard(m_thread_mutex);
            if (m_con_state == con_opening || m_con_state == con_opened)
            {
                // A later connect() took the lock first, joining it would wait for a live connection
                request_close();
            }
            if (m_network_thread)
            {
                m_network_thread->join();
                m_network_thread.reset();
            }
        }

        // The network thread may have ended before it got to a socket's close
        this->sockets_invoke_void(socket_finish_close());
    }

    template<typename client_type>
    void client_impl<client_type>::set_logs_default()
    {
        m_client.clear_access_channels(websocketpp::log::alevel::all);
        m_client.set_access_channels(websocketpp::log::alevel::connect | websocketpp::log::alevel::disconnect | websocketpp::log::alevel::app);
    }

    template<typename client_type>
    void client_impl<client_type>::set_logs_quiet()
    {
        m_client.clear_access_channels(websocketpp::log::alevel::all);
    }

    template<typename client_type>
    void client_impl<client_type>::set_logs_verbose()
    {
        m_client.set_access_channels(websocketpp::log::alevel::all);
    }

    /*************************protected:*************************/
    template<typename client_type>
    sio::socket::queue_stats client_impl<client_type>::queue_stats()
    {
        lock_guard<mutex> guard(m_outgoing_mutex);
        sio::socket::queue_stats result;
        result.queued_bytes = m_queued_bytes;
        result.writing_bytes = m_writing->load(std::memory_order_relaxed);
        result.queued_events = m_outgoing.size();
        if (!m_outgoing.empty())
            result.oldest_ms = std::chrono::duration_cast<milliseconds>(
                std::chrono::steady_clock::now() - m_outgoing.front().queued).count();
        return result;
    }

    template<typename client_type>
    void client_impl<client_type>::send(packet& p)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(SocketIO_EncodeAndQueue);
        // Snapshot mutable application messages before returning to the caller.
        outgoing_packet item;
        p.accept(item.header, item.attachments);
        enqueue(std::move(item), SIZE_MAX);
    }

    template<typename client_type>
    bool client_impl<client_type>::send_event(const string& nsp, const string& name,
                                              const message::list& args, int id, size_t max_bytes)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(SocketIO_EncodeAndQueue);
        outgoing_packet item;
        packet::encode_event(nsp, name, args, id, item.header, item.attachments);
        return enqueue(std::move(item), max_bytes);
    }

    template<typename client_type>
    void client_impl<client_type>::send_binary(const string& header, string&& bytes)
    {
        outgoing_packet item;
        item.header = header;
        item.owned_binary.emplace(std::move(bytes));
        enqueue(std::move(item), SIZE_MAX);
    }

    template<typename client_type>
    void client_impl<client_type>::send_binary(const string& header, const shared_ptr<const string>& data)
    {
        outgoing_packet item;
        item.header = header;
        item.attachments.push_back(data);
        enqueue(std::move(item), SIZE_MAX);
    }

    template<typename client_type>
    bool client_impl<client_type>::enqueue(outgoing_packet&& item, size_t max_bytes)
    {
        item.bytes = item.header.size() + (item.owned_binary ? item.owned_binary->size() : 0);
        for (const auto& data : item.attachments) item.bytes += data->size();

        {
            lock_guard<mutex> guard(m_outgoing_mutex);
            if (!opened() || item.bytes > max_bytes || m_queued_bytes > max_bytes - item.bytes ||
                m_writing->load(std::memory_order_relaxed) > max_bytes - item.bytes - m_queued_bytes) return false;
            item.queued = std::chrono::steady_clock::now();
            m_queued_bytes += item.bytes;
            m_outgoing.emplace_back(std::move(item));
            if (m_drain_scheduled) return true;
            m_drain_scheduled = true;
        }
        get_io_service().post([this] { drain_outgoing(); });
        return true;
    }

    template<typename client_type>
    void client_impl<client_type>::remove_socket(string const& nsp)
    {
        lock_guard<mutex> guard(m_socket_mutex);
        auto it = m_sockets.find(nsp);
        if (it != m_sockets.end())
        {
            m_sockets.erase(it);
        }
    }

    template<typename client_type>
    asio_sockio::io_service& client_impl<client_type>::get_io_service()
    {
        return m_client.get_io_service();
    }

    template<typename client_type>
    void client_impl<client_type>::on_socket_closed(string const& nsp)
    {
        if (m_socket_close_listener)m_socket_close_listener(nsp);
    }

    template<typename client_type>
    void client_impl<client_type>::on_socket_opened(string const& nsp)
    {
        if (m_socket_open_listener)m_socket_open_listener(nsp);
    }

    /*************************private:*************************/
    template<typename client_type>
    void client_impl<client_type>::run_loop()
    {

        m_client.run();
        m_client.reset();
        m_client.get_alog().write(websocketpp::log::alevel::devel,
            "run loop end");
    }

    template<typename client_type>
    void client_impl<client_type>::connect_impl(const string& uri)
    {
        do {
            websocketpp::uri uo(uri);
            if (!uo.get_valid())
            {
                // is_tls() throws on an unknown scheme, and nothing catches on this thread
                m_client.get_alog().write(websocketpp::log::alevel::app, "Invalid uri: " + uri);
                break;
            }
            ostringstream ss;

            if (is_tls(uri))
            {
                // This requires SIO_TLS to have been compiled in.
                ss << "wss://";
            }
            else
            {
                ss << "ws://";
            }

            const std::string host(uo.get_host());
            // As per RFC2732, literal IPv6 address should be enclosed in "[" and "]".
            if (host.find(':') != std::string::npos) {
                ss << "[" << uo.get_host() << "]";
            }
            else {
                ss << uo.get_host();
            }

            // If a resource path was included in the URI, use that, otherwise
            // use the default /socket.io/.
            
            std::string path(uo.get_resource() == "/" ? "/socket.io/" : uo.get_resource());
			
            //override if m_path is set
			if (m_path != "socket.io")
			{
                path = "/" + m_path + "/";
			}

            ss << ":" << uo.get_port() << path << "?EIO=4&transport=websocket";
            if (m_sid.size() > 0) {
                ss << "&sid=" << m_sid;
            }
            // Read right before each attempt dials, so a query replaced after connect() reaches reconnections too
            ss << "&t=" << time(NULL) << get_query_string();

#if SIO_TLS
            //get_connection already runs on_tls_init, which needs the host
            m_tls_host = host;
            m_tls_verify_error.clear();
#endif

            lib::error_code ec;
            typename client_type::connection_ptr con = m_client.get_connection(ss.str(), ec);
            if (ec) {
                m_client.get_alog().write(websocketpp::log::alevel::app,
                    "Get Connection Error: " + ec.message());
                break;
            }

            for (auto&& header : m_http_headers) {
                con->replace_header(header.first, header.second);
            }

            m_client.connect(con);
            return;
        }         while (0);
        m_con_state = con_closed;   // left at con_opening, every later connect() would be ignored
        if (m_fail_listener)
        {
            m_fail_listener();
        }
    }

    template<typename client_type>
    void client_impl<client_type>::close_impl(close::status::value const& code, string const& reason)
    {
        DEBUG_LOG(LogTemp, Log, TEXT("Close by reason: %s"), *FString(reason.c_str()));
        if (m_reconn_timer)
        {
            m_reconn_timer->cancel();
            m_reconn_timer.reset();
        }
        clear_timers();
        if (m_con.expired())
        {
            DEBUG_LOG(LogTemp, Warning, TEXT("close_impl::Error: No active session: %s"), *FString(reason.c_str()));
        }
        else
        {
            // What was emitted before the close goes out ahead of the close frame
            while (send_burst()) {}
            lib::error_code ec;
            m_client.close(m_con, code, reason, ec);
        }
    }

    template<typename client_type>
    void client_impl<client_type>::discard_outgoing()
    {
        lock_guard<mutex> guard(m_outgoing_mutex);
        m_outgoing.clear();
        m_queued_bytes = 0;
        m_writing = std::make_shared<std::atomic<size_t>>(0);
        m_drain_scheduled = false;
    }

    template<typename client_type>
    void client_impl<client_type>::drain_outgoing()
    {
        if (send_burst()) get_io_service().post([this] { drain_outgoing(); });
    }

    template<typename client_type>
    bool client_impl<client_type>::send_burst()
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(SocketIO_DrainOutgoing);
        lib::error_code ec;
        auto connection = m_client.get_con_from_hdl(m_con, ec);
        // Not opened(), a close() clears that before the network thread gets here
        if (ec || !connection || connection->get_state() != session::state::open)
        {
            discard_outgoing();
            return false;
        }

        // A header and its attachments are one queue item. Never interleave
        // producers, and yield between bounded bursts for reads and heartbeats.
        constexpr int32 BurstEvents = 64;
        constexpr size_t BurstBytes = 256 * 1024;
        constexpr size_t MaxPreparedBytes = 8 * BurstBytes;
        // WebSocket++ 0.8.2 prepares a separate masked frame synchronously.
        // Reuse only its unprepared input for this burst, never an in-flight frame.
        auto input = connection->get_message(frame::opcode::text, 0);
        input->set_compressed(true);
        auto send_owned = [&](frame::opcode::value opcode, string& payload)
        {
            input->set_opcode(opcode);
            input->get_raw_payload().swap(payload);
            auto result = connection->send_data(*connection, input);
            // A subsequent swap would leave this allocation in the next
            // queue item's header until the whole burst is destroyed.
            if (input->get_payload().capacity() > 16 * 1024)
                string().swap(input->get_raw_payload());
            return result;
        };
        TArray<outgoing_packet, TInlineAllocator<BurstEvents>> batch;
        size_t bytes = 0;
        while (batch.Num() < BurstEvents && bytes < BurstBytes)
        {
            const int32 start = batch.Num();
            {
                lock_guard<mutex> guard(m_outgoing_mutex);
                if (m_outgoing.empty())
                {
                    m_drain_scheduled = false;
                    return false;
                }
                const size_t writing = m_writing->load(std::memory_order_relaxed);
                if (writing >= MaxPreparedBytes)
                {
                    connection->resume_after_write([this, session = m_writing]
                    {
                        if (session == m_writing && opened()) drain_outgoing();
                    });
                    return false;
                }
                // Transfer ready events and their admission credit together.
                // The event crossing either limit stays whole, even for a
                // single large attachment. Never hold the lock while framing.
                size_t taken = 0;
                do
                {
                    taken += m_outgoing.front().bytes;
                    batch.Add(std::move(m_outgoing.front()));
                    m_outgoing.pop_front();
                } while (!m_outgoing.empty() && batch.Num() < BurstEvents &&
                         bytes + taken < BurstBytes && writing + taken < MaxPreparedBytes);
                m_queued_bytes -= taken;
                m_writing->fetch_add(taken, std::memory_order_relaxed);
                connection->account_event(m_writing, taken);
                bytes += taken;
            }
            for (int32 i = start; i < batch.Num(); ++i)
            {
                auto& item = batch[i];
                ec = send_owned(frame::opcode::text, item.header);
                if (!ec && item.owned_binary)
                    ec = send_owned(frame::opcode::binary, *item.owned_binary);
                for (const auto& attachment : item.attachments)
                {
                    if (ec) break;
                    ec = connection->send_data(*connection, *attachment, frame::opcode::binary);
                }
                if (ec)
                {
                    discard_outgoing();
                    protocol_error("Failed to send Socket.IO packet");
                    return false;
                }
            }
        }
        return true;
    }

    template<typename client_type>
    void client_impl<client_type>::arm_watchdog(milliseconds delay)
    {
        if (!m_ping_timeout_timer)
            m_ping_timeout_timer.reset(new asio_sockio::steady_timer(get_io_service()));
        asio_sockio::error_code error;
        m_ping_timeout_timer->expires_from_now(delay, error);
        m_ping_timeout_timer->async_wait([this](const asio_sockio::error_code& ec)
        {
            if (!ec && m_ping_timeout_timer && m_ping_timeout_timer->expiry() <= std::chrono::steady_clock::now())
                protocol_error(opened() ? "Ping timeout" : "Handshake timeout");
        });
    }

    template<typename client_type>
    void client_impl<client_type>::protocol_error(const char* reason)
    {
        if (m_con_state != con_opening && m_con_state != con_opened) return;
        m_packet_mgr.reset();
        close_impl(close::status::policy_violation, reason);
    }

    template<typename client_type>
    void client_impl<client_type>::timeout_reconnect(asio_sockio::error_code const& ec)
    {
        if (ec)
        {
            return;
        }
        if (m_con_state == con_closed)
        {
            m_con_state = con_opening;
            m_reconn_made++;
            this->reset_states();
            LOG("Reconnecting..." << endl);
            if (m_reconnecting_listener) m_reconnecting_listener();
            m_client.get_io_service().dispatch(std::bind(&client_impl<client_type>::connect_impl, this, m_base_url));
        }
    }

    template<typename client_type>
    void client_impl<client_type>::set_query(const map<string, string>& query)
    {
        string query_str = build_query_string(query);
        lock_guard<mutex> guard(m_query_mutex);
        m_query_string = std::move(query_str);
    }

    template<typename client_type>
    string client_impl<client_type>::get_query_string()
    {
        if (m_query_provider)
        {
            return build_query_string(m_query_provider());
        }
        lock_guard<mutex> guard(m_query_mutex);
        return m_query_string;
    }

    template<typename client_type>
    string client_impl<client_type>::build_query_string(const map<string, string>& query)
    {
        string query_str;
        for (map<string, string>::const_iterator it = query.begin(); it != query.end(); ++it) {
            query_str.append("&");
            query_str.append(it->first);
            query_str.append("=");
            string query_str_value = encode_query_string(it->second);
            query_str.append(query_str_value);
        }
        return query_str;
    }

    template<typename client_type>
    unsigned client_impl<client_type>::next_delay() const
    {
        //no jitter, fixed power root.
        unsigned reconn_made = min<unsigned>(m_reconn_made, 32);//protect the pow result to be too big.
        return static_cast<unsigned>(min<double>(m_reconn_delay * pow(1.5, reconn_made), m_reconn_delay_max));
    }

    template<typename client_type>
    socket::ptr client_impl<client_type>::get_socket_locked(string const& nsp)
    {
        lock_guard<mutex> guard(m_socket_mutex);
        auto it = m_sockets.find(nsp);
        if (it != m_sockets.end())
        {
            return it->second;
        }
        else
        {
            return socket::ptr();
        }
    }

    template<typename client_type>
    void client_impl<client_type>::sockets_invoke_void(void (sio::socket::* fn)(void))
    {
        map<const string, socket::ptr> socks;
        {
            lock_guard<mutex> guard(m_socket_mutex);
            socks.insert(m_sockets.begin(), m_sockets.end());
        }
        for (auto it = socks.begin(); it != socks.end(); ++it) {
            ((*(it->second)).*fn)();
        }
    }

    // websocketpp only shuts the TCP socket down. When the peer stops answering, the reads and
    // writes still pending on it never complete and keep the run loop, and whoever joins it, waiting.
    template<typename client_type>
    void client_impl<client_type>::close_transport(connection_hdl con)
    {
        lib::error_code ec;
        if (auto connection = m_client.get_con_from_hdl(con, ec))
        {
            asio_sockio::error_code ignored;
            connection->get_raw_socket().close(ignored);
        }
    }

    template<typename client_type>
    void client_impl<client_type>::on_fail(connection_hdl con)
    {
        close_transport(con);

        if (m_con_state == con_closing) {
            LOG("Connection failed while closing." << endl);
            this->request_close();
            return;
        }

#if SIO_TLS
        if (!m_tls_verify_error.empty() && m_tls_error_listener)
        {
            m_tls_error_listener(m_tls_verify_error);
        }
#endif

        m_con.reset();
        m_con_state = con_closed;
        this->sockets_invoke_void(socket_on_disconnect());
        LOG("Connection failed." << endl);
        if (m_reconn_made < m_reconn_attempts)
        {
            LOG("Reconnect for attempt:" << m_reconn_made << endl);
            unsigned delay = this->next_delay();
            if (m_reconnect_listener) m_reconnect_listener(m_reconn_made, delay);
            m_reconn_timer.reset(new asio_sockio::steady_timer(m_client.get_io_service()));
            asio_sockio::error_code ec;
            m_reconn_timer->expires_from_now(milliseconds(delay), ec);
            m_reconn_timer->async_wait(std::bind(&client_impl<client_type>::timeout_reconnect, this, std::placeholders::_1));
        }
        else
        {
            if (m_fail_listener)m_fail_listener();
        }
    }

    template<typename client_type>
    void client_impl<client_type>::on_open(connection_hdl con)
    {
        if (m_con_state == con_closing) {
            LOG("Connection opened while closing." << endl);
            m_con = con;    // close_impl() only closes m_con, without this the connection stays open
            this->request_close();
            return;
        }

        // A WebSocket upgrade alone does not establish an Engine.IO session.
        m_con = con;
        lib::error_code ec;
        if (auto connection = m_client.get_con_from_hdl(con, ec)) connection->enable_low_latency();
        arm_watchdog(milliseconds(20000));
    }

    template<typename client_type>
    void client_impl<client_type>::on_close(connection_hdl con)
    {
        LOG("Client Disconnected." << endl);
        con_state m_con_state_was = m_con_state;
        m_con_state = con_closed;
        lib::error_code ec;
        close::status::value code = close::status::normal;
        typename client_type::connection_ptr conn_ptr = m_client.get_con_from_hdl(con, ec);
        if (ec) {
            LOG("OnClose get conn failed" << ec << endl);
        }
        else
        {
            code = conn_ptr->get_local_close_code();
        }
        close_transport(con);

        m_con.reset();
        discard_outgoing();
        this->clear_timers();
        m_packet_mgr.reset();
        client::close_reason reason;

        // If we initiated the close, no matter what the close status was,
        // we'll consider it a normal close. (When using TLS, we can
        // sometimes get a TLS Short Read error when closing.)
        if (code == close::status::normal || m_con_state_was == con_closing)
        {
            this->sockets_invoke_void(socket_on_disconnect());
            reason = client::close_reason_normal;
        }
        else
        {
            this->sockets_invoke_void(socket_on_disconnect());
            if (m_reconn_made < m_reconn_attempts)
            {
                LOG("Reconnect for attempt:" << m_reconn_made << endl);
                unsigned delay = this->next_delay();
                if (m_reconnect_listener) m_reconnect_listener(m_reconn_made, delay);
                m_reconn_timer.reset(new asio_sockio::steady_timer(m_client.get_io_service()));
                asio_sockio::error_code ec2;
                m_reconn_timer->expires_from_now(milliseconds(delay), ec2);
                m_reconn_timer->async_wait(std::bind(&client_impl<client_type>::timeout_reconnect, this, std::placeholders::_1));
                return;
            }
            reason = client::close_reason_drop;
        }

        if (m_close_listener)
        {
            m_close_listener(reason);
        }
    }

    template<typename client_type>
    void client_impl<client_type>::on_message(connection_hdl, message_ptr msg)
    {
        if (m_con_state == con_closing || m_con_state == con_closed || !m_ping_timeout_timer) return;
        TRACE_CPUPROFILER_EVENT_SCOPE(SocketIO_DecodeAndDispatch);
        const bool binary = msg->get_opcode() == frame::opcode::binary;
        const auto& payload = msg->get_payload();
        if (m_con_state == con_opening && (binary || payload.empty() || payload[0] != '0'))
            return protocol_error("Expected Engine.IO OPEN");
        const bool was_incomplete = m_packet_mgr.incomplete();
        if (!m_packet_mgr.put_payload(std::move(msg->get_raw_payload()), binary))
            return protocol_error("Invalid Socket.IO packet");

        if (!was_incomplete && m_packet_mgr.incomplete())
        {
            // Keep one outstanding wait across a burst. A completed event should
            // not allocate, cancel and post another Asio handler for every header.
            m_attachment_deadline = std::chrono::steady_clock::now() + milliseconds(30000);
            if (!m_attachment_timer)
            {
                m_attachment_timer.reset(new asio_sockio::steady_timer(get_io_service()));
                wait_for_attachments();
            }
        }
    }

    template<typename client_type>
    void client_impl<client_type>::wait_for_attachments()
    {
        m_attachment_timer->expires_at(m_attachment_deadline);
        m_attachment_timer->async_wait([this](const asio_sockio::error_code& ec)
        {
            if (ec || !m_attachment_timer) return;
            if (!m_packet_mgr.incomplete()) m_attachment_timer.reset();
            else if (std::chrono::steady_clock::now() < m_attachment_deadline) wait_for_attachments();
            else protocol_error("Incomplete binary event");
        });
    }

    template<typename client_type>
    void client_impl<client_type>::on_handshake(message::ptr const& message)
    {
        if (m_con_state != con_opening || !message || message->get_flag() != message::flag_object)
            return protocol_error("Invalid Engine.IO OPEN");
        const auto& values = message->get_map();
        const auto sid = values.find("sid");
        if (sid == values.end() || !sid->second || sid->second->get_flag() != message::flag_string ||
            sid->second->get_string().empty()) return protocol_error("Missing session ID");

        auto duration = [&values](const char* key, unsigned fallback) -> unsigned
        {
            auto it = values.find(key);
            if (it == values.end()) return fallback;
            if (!it->second || it->second->get_flag() != message::flag_integer) return fallback;
            auto n = it->second->get_int();
            return n > 0 && n <= INT_MAX ? static_cast<unsigned>(n) : fallback;
        };
        m_ping_interval = duration("pingInterval", 25000);
        m_ping_timeout = duration("pingTimeout", 20000);

        m_sid = sid->second->get_string();
        con_state expected = con_opening;
        if (!m_con_state.compare_exchange_strong(expected, con_opened)) return;
        m_reconn_made = 0;
        arm_watchdog(milliseconds(m_ping_interval) + milliseconds(m_ping_timeout));
        this->sockets_invoke_void(socket_on_open());
        this->socket("");
        if (m_open_listener) m_open_listener();
    }

    template<typename client_type>
    void client_impl<client_type>::on_ping()
    {
        if (!opened()) return;
        // A PONG racing teardown must not throw from the network thread.
        lib::error_code ec;
        m_client.send(m_con, "3", frame::opcode::text, ec);
        arm_watchdog(milliseconds(m_ping_interval) + milliseconds(m_ping_timeout));
    }

    template<typename client_type>
    void client_impl<client_type>::on_decode(packet const& p)
    {
        switch (p.get_frame())
        {
        case packet::frame_message:
        {
            socket::ptr so_ptr = get_socket_locked(p.get_nsp());
            if (so_ptr)socket_on_message_packet(so_ptr, p);
            break;
        }
        case packet::frame_open:
            this->on_handshake(p.get_message());
            break;
        case packet::frame_close:
            this->close_impl(close::status::going_away, "End by server");
            break;
        case packet::frame_ping:
            this->on_ping();
            break;

        default:
            break;
        }
    }

    template<typename client_type>
    void client_impl<client_type>::clear_timers()
    {
        m_attachment_timer.reset();
        asio_sockio::error_code ec;
        if (m_ping_timeout_timer)
        {
            m_ping_timeout_timer->cancel(ec);
            m_ping_timeout_timer.reset();
        }
    }

    template<typename client_type>
    void client_impl<client_type>::reset_states()
    {
        m_client.reset();
        m_sid.clear();
        m_packet_mgr.reset();
    }

    template<>
    void client_impl<client_type_no_tls>::template_init()
    {
    }

#if SIO_TLS
    typedef websocketpp::lib::shared_ptr<asio_sockio::ssl::context> context_ptr;

    /** The chain against the trusted roots, then the server's own certificate against the host and the engine's pinning */
    struct certificate_verifier
    {
        asio_sockio::ssl::rfc2818_verification host_check;
        std::string host;
        const ISslCertificateManager* certificate_manager;
        std::string* out_error;

        bool operator()(bool preverified, asio_sockio::ssl::verify_context& ctx)
        {
            X509_STORE_CTX* store = ctx.native_handle();
            if (!preverified)
            {
                if (out_error->empty())
                {
                    *out_error = X509_verify_cert_error_string(X509_STORE_CTX_get_error(store));
                }
                return false;
            }

            //The rest only applies to the server's own certificate
            if (X509_STORE_CTX_get_error_depth(store) > 0)
            {
                return true;
            }

            if (!host_check(preverified, ctx))
            {
                *out_error = "certificate does not match host " + host;
                return false;
            }

#if WITH_SSL
            if (certificate_manager && !certificate_manager->VerifySslCertificates(store, FString(UTF8_TO_TCHAR(host.c_str()))))
            {
                *out_error = "certificate rejected by the engine's certificate pinning";
                return false;
            }
#endif
            return true;
        }
    };

    template<typename client_type>
    context_ptr client_impl<client_type>::on_tls_init(connection_hdl)
    {
        context_ptr ctx = context_ptr(new asio_sockio::ssl::context(asio_sockio::ssl::context::sslv23_client));
        asio_sockio::error_code ec;

        //TLS 1.2 and up
        ctx->set_options(asio_sockio::ssl::context::default_workarounds |
            asio_sockio::ssl::context::no_sslv2 |
            asio_sockio::ssl::context::no_sslv3 |
            asio_sockio::ssl::context::no_tlsv1 |
            asio_sockio::ssl::context::no_tlsv1_1, ec);
        if (ec)
        {
            UE_LOG(LogTemp, Warning, TEXT("SocketIO TLS init failed: %s"), UTF8_TO_TCHAR(ec.message().c_str()));
        }

        if (verify_mode != asio_sockio::ssl::verify_peer)
        {
            ctx->set_verify_mode(asio_sockio::ssl::verify_none, ec);
            return ctx;
        }

#if WITH_SSL
        if (m_certificate_manager)
        {
            m_certificate_manager->AddCertificatesToSslContext(ctx->native_handle());
        }
        else
#endif
        {
            UE_LOG(LogTemp, Warning, TEXT("SocketIO: SSL module isn't loaded, no trusted certificates to verify the server with"));
        }

        ctx->set_verify_mode(asio_sockio::ssl::verify_peer, ec);
        ctx->set_verify_callback(certificate_verifier{ asio_sockio::ssl::rfc2818_verification(m_tls_host), m_tls_host, m_certificate_manager, &m_tls_verify_error }, ec);
        return ctx;
    }

    template<typename client_type>
    void client_impl<client_type>::set_verify_mode(int mode)
    {
        verify_mode = mode;
    }

    template<>
    void client_impl<client_type_tls>::template_init()
    {
        //on_tls_init reads verify_mode when each connection is created
        m_client.set_tls_init_handler(std::bind(&client_impl<client_type_tls>::on_tls_init, this, std::placeholders::_1));
    }
#endif

    bool client_impl_base::is_tls(const string& uri)
    {
        websocketpp::uri uo(uri);
        if (uo.get_scheme() == "http" || uo.get_scheme() == "ws")
        {
            return false;
        }
        else if (uo.get_scheme() == "https" || uo.get_scheme() == "wss")
        {
#if SIO_TLS
            return true;
#else
            return false;
#endif
        }
        else
        {
            throw std::runtime_error("unsupported URI scheme");
        }
    }

    socket* client_impl_base::new_socket(const string& nsp,const message::ptr& auth)
    {
        return new sio::socket(this, nsp, auth);
    }

    void client_impl_base::socket_on_message_packet(socket::ptr& s, const packet& p)
    {
        s->on_message_packet(p);
    }

    template class client_impl<client_type_no_tls>;
#if SIO_TLS
    template class client_impl<client_type_tls>;
#endif

    template<typename client_type>
    std::string client_impl<client_type>::encode_query_string(const std::string& query) {
        ostringstream ss;
        ss << std::hex;
        // Percent-encode (RFC3986) non-alphanumeric characters.
        for (const char c : query) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                ss << c;
            }
            else {
                ss << '%' << std::uppercase << std::setw(2) << int((unsigned char)c) << std::nouppercase;
            }
        }
        ss << std::dec;
        return ss.str();
    }
}
