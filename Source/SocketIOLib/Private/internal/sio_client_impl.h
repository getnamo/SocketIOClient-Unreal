// Modifications Copyright 2018-current Getnamo. All Rights Reserved

#ifndef SIO_CLIENT_IMPL_H
#define SIO_CLIENT_IMPL_H

#ifndef SIO_TLS
#define SIO_TLS 0
#endif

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

#include <cstdint>
#define INTIALIZER(__TYPE__)

#include "CoreMinimal.h" 

#if PLATFORM_WINDOWS
//#define WIN32_LEAN_AND_MEAN
#include "Windows/WindowsHWrapper.h"
#include "Windows/AllowWindowsPlatformAtomics.h"
#endif

#include "SIOFrameMask.h"
#include <websocketpp/client.hpp>
#include <asio/system_timer.hpp>

#if defined(DEBUG)
  #if SIO_TLS
    #define UI UI_ST
    THIRD_PARTY_INCLUDES_START
    #include "openssl/hmac.h"
    #include <websocketpp/config/debug_asio.hpp>
    typedef websocketpp::config::debug_asio_tls client_config_tls;
    THIRD_PARTY_INCLUDES_END
    #undef UI
  #endif //SIO_TLS
	#include <websocketpp/config/debug_asio_no_tls.hpp>
	typedef websocketpp::config::debug_asio client_config;
#else
  #if SIO_TLS
    #define UI UI_ST
    THIRD_PARTY_INCLUDES_START
    #include "openssl/hmac.h"
    #include <websocketpp/config/asio_client.hpp>
    typedef websocketpp::config::asio_tls_client client_config_tls;
    THIRD_PARTY_INCLUDES_END
    #undef UI
  #endif //SIO_TLS
	#include <websocketpp/config/asio_no_tls_client.hpp>
	typedef websocketpp::config::asio_client client_config;
#endif //DEBUG
#include <asio/deadline_timer.hpp>
#include "SIOWritePolicy.h"

#include <memory>
#include <map>
#include <thread>
#include <chrono>
#include <atomic>
#include <deque>

#include "sio_client.h"
#include "sio_packet.h"

#if PLATFORM_WINDOWS
#include "Windows/HideWindowsPlatformAtomics.h"
#endif

class ISslCertificateManager;

    namespace sio
    {
        using namespace websocketpp;

        // All Socket.IO frame users run on one connection's I/O thread. The
        // last reference returns storage only after the processor, write queue
        // and asynchronous transport have finished with the frame.
        template<class Message>
        class frame_manager : public std::enable_shared_from_this<frame_manager<Message>>
        {
            static constexpr size_t MaxPayload = 2048;
            static constexpr size_t MaxFrames = 128; // two frames per event in one drain burst
            std::unique_ptr<Message> spare[MaxFrames];
            size_t count = 0;

        public:
            using ptr = std::shared_ptr<frame_manager>;
            using weak_ptr = std::weak_ptr<frame_manager>;
            using frame_ptr = typename Message::ptr;

            frame_ptr get_message(frame::opcode::value opcode = frame::opcode::text, size_t size = 0)
            {
                if (size > MaxPayload)
                    return std::make_shared<Message>(this->shared_from_this(), opcode, size);

                Message* msg;
                if (count)
                {
                    msg = spare[--count].release();
                    msg->set_opcode(opcode);
                    msg->set_compressed(false);
                    msg->set_prepared(false);
                    msg->set_fin(true);
                    msg->set_terminal(false);
                }
                else msg = new Message(this->shared_from_this(), opcode, size);
                return frame_ptr(msg, [](Message* frame)
                {
                    if (!frame->recycle()) delete frame;
                });
            }

            bool recycle(Message* msg)
            {
                // get_message() has no size hint for outgoing masked frames.
                // Check actual capacity here, including after fragmentation.
                if (count == MaxFrames || msg->get_payload().capacity() > MaxPayload) return false;
                msg->get_raw_payload().clear();
                msg->set_header({});
                spare[count++].reset(msg);
                return true;
            }
        };

        template<class Config>
        struct socket_config : sio_transport::WriteConfig<Config>
        {
            // Fit a 256 KiB attachment or four 64 KiB events in one read.
            // Asio still completes as soon as any bytes arrive.
            static constexpr size_t connection_read_buffer_size = 256 * 1024 + 2048;
            using message_type = message_buffer::message<frame_manager>;
            using con_msg_manager_type = frame_manager<message_type>;
            using endpoint_msg_manager_type = message_buffer::alloc::endpoint_msg_manager<con_msg_manager_type>;
        };

        typedef websocketpp::client<socket_config<client_config>> client_type_no_tls;
#if SIO_TLS
        typedef websocketpp::client<socket_config<client_config_tls>> client_type_tls;
#endif

        class client_impl_base {

        public:
            enum con_state
            {
                con_opening,
                con_opened,
                con_closing,
                con_closed
            };

            client_impl_base() {}
            virtual void template_init() {};

            virtual ~client_impl_base() {}

            // listeners and event bindings. (see SYNTHESIS_SETTER below)
            virtual void set_open_listener(client::con_listener const&) {};
            virtual void set_fail_listener(client::con_listener const&) {};
            virtual void set_reconnect_listener(client::reconnect_listener const&) {};
            virtual void set_reconnecting_listener(client::con_listener const&) {};
            virtual void set_close_listener(client::close_listener const&) {};
            virtual void set_socket_open_listener(client::socket_listener const&) {};
            virtual void set_socket_close_listener(client::socket_listener const&) {};
            virtual void set_auth_provider(client::auth_provider const&) {};
            virtual void set_query(const map<string, string>& query) {};
            virtual void set_query_provider(client::query_provider const&) {};
            virtual void set_tls_error_listener(client::tls_error_listener const&) {};

            // used by sio::client
            virtual void clear_con_listeners() {};
            virtual void clear_socket_listeners() {};
            virtual void connect(const string& uri, const map<string, string>& query, const map<string, string>& headers, const message::ptr& auth, const std::string& path = "socket.io") {};

            virtual sio::socket::ptr const& socket(const std::string& nsp) = 0;
            virtual sio::socket::ptr socket_shared(const std::string& nsp) = 0;
            virtual void close() {};
            virtual void sync_close() {};
            virtual bool opened() const { return false; };
            virtual std::string const& get_sessionid() const = 0;
            virtual void set_reconnect_attempts(unsigned attempts) {};
            virtual void set_reconnect_delay(unsigned millis) {};
            virtual void set_reconnect_delay_max(unsigned millis) {};

            // used by sio::socket
            virtual void send(packet& p) = 0;
            virtual bool send_event(const std::string& nsp, const std::string& name, const message::list& args, int id, size_t max_bytes) = 0;
            virtual void send_binary(const std::string& header, std::string&& bytes) = 0;
            virtual void send_binary(const std::string& header, const std::shared_ptr<const std::string>& data) = 0;
            virtual sio::socket::queue_stats queue_stats() = 0;
            virtual void remove_socket(std::string const& nsp) {};
            // Unlike socket(), never creates the socket — returns null if the
            // namespace is not (or no longer) registered.
            virtual sio::socket::ptr find_socket(std::string const& nsp) { return sio::socket::ptr(); }
            virtual asio_sockio::io_service& get_io_service() = 0;
            virtual void on_socket_closed(std::string const& nsp) {};
            virtual void on_socket_opened(std::string const& nsp) {};
            // The auth to send in a namespace connect packet: the auth provider's, if one is set.
            virtual message::ptr resolve_auth(message::ptr const& auth) { return auth; }

            virtual void set_logs_default() {};
            virtual void set_logs_quiet() {};
            virtual void set_logs_verbose() {};

            virtual std::string const& get_current_url() const = 0;

            // used for selecting whether or not to use TLS
            static bool is_tls(const std::string& uri);

#if SIO_TLS
            virtual void set_verify_mode(int mode) {};
#endif

        protected:
            // Wrap protected member functions of sio::socket because only client_impl_base is friended.
            sio::socket* new_socket(std::string const&, message::ptr const&);
            void socket_on_message_packet(sio::socket::ptr&, packet const&);
            typedef void (sio::socket::* socket_void_fn)(void);
            inline socket_void_fn socket_on_close() { return &sio::socket::on_close; }
            inline socket_void_fn socket_on_disconnect() { return &sio::socket::on_disconnect; }
            inline socket_void_fn socket_on_open() { return &sio::socket::on_open; }
            inline socket_void_fn socket_finish_close() { return &sio::socket::finish_close; }
        };

    template<typename client_type>
    class client_impl : public client_impl_base {
    public:
        typedef typename client_type::message_ptr message_ptr;

        client_impl();
        void template_init() override; // template-specific initialization

        ~client_impl();

        //set listeners and event bindings.
        void connect(const std::string& uri, const std::map<std::string, std::string>& queryString,
            const std::map<std::string, std::string>& httpExtraHeaders, const message::ptr& auth, const std::string& path = "socket.io");

        sio::socket::ptr const& socket(const std::string& nsp);

        sio::socket::ptr socket_shared(const std::string& nsp) override;

        // Closes the connection
        void close();

        void sync_close();

        bool opened() const { return m_con_state == con_opened; }

        std::string const& get_sessionid() const { return m_sid; }

        std::string const& get_current_url() const { return m_base_url; }

        void set_reconnect_attempts(unsigned attempts) { m_reconn_attempts = attempts; }

        void set_reconnect_delay(unsigned millis) { m_reconn_delay = millis; if (m_reconn_delay_max < millis) m_reconn_delay_max = millis; }

        void set_reconnect_delay_max(unsigned millis) { m_reconn_delay_max = millis; if (m_reconn_delay > millis) m_reconn_delay = millis; }

        void set_logs_default();

        void set_logs_quiet();

        void set_logs_verbose();

#define SYNTHESIS_SETTER(__TYPE__,__FIELD__) \
        void set_##__FIELD__(__TYPE__ const& l) \
            { m_##__FIELD__ = l;}

            SYNTHESIS_SETTER(client::con_listener, open_listener)

            SYNTHESIS_SETTER(client::con_listener, fail_listener)

            SYNTHESIS_SETTER(client::reconnect_listener, reconnect_listener)

            SYNTHESIS_SETTER(client::con_listener, reconnecting_listener)

            SYNTHESIS_SETTER(client::close_listener, close_listener)

            SYNTHESIS_SETTER(client::socket_listener, socket_open_listener)

            SYNTHESIS_SETTER(client::socket_listener, socket_close_listener)

            SYNTHESIS_SETTER(client::auth_provider, auth_provider)

            SYNTHESIS_SETTER(client::query_provider, query_provider)

            SYNTHESIS_SETTER(client::tls_error_listener, tls_error_listener)
#undef SYNTHESIS_SETTER

#if SIO_TLS
        void set_verify_mode(int mode) override;

        // Called by websocketpp while each connection is created
        std::shared_ptr<asio_sockio::ssl::context> on_tls_init(connection_hdl con);
#endif

    public:
        void send(packet& p) override;
        bool send_event(const std::string& nsp, const std::string& name, const message::list& args, int id, size_t max_bytes) override;
        void send_binary(const std::string& header, std::string&& bytes) override;
        void send_binary(const std::string& header, const std::shared_ptr<const std::string>& data) override;
        sio::socket::queue_stats queue_stats() override;

        void remove_socket(std::string const& nsp);

        sio::socket::ptr find_socket(std::string const& nsp) override { return get_socket_locked(nsp); }

        asio_sockio::io_service& get_io_service();

        void on_socket_closed(std::string const& nsp);

        void on_socket_opened(std::string const& nsp);

        message::ptr resolve_auth(message::ptr const& auth) override { return m_auth_provider ? m_auth_provider() : auth; }

        // Query used by the next connect and automatic reconnects, unless a query provider is set
        void set_query(const std::map<std::string, std::string>& query) override;

    private:
        // The query provider's query if one is set, otherwise the one from set_query/connect
        std::string get_query_string();

        void run_loop();

        void connect_impl(const std::string& uri);

        void close_impl(close::status::value const& code, std::string const& reason);

        // close() without cancelling a waiting connect(), for the network thread
        void request_close();

        struct outgoing_packet
        {
            std::string header;
            std::vector<std::shared_ptr<const std::string>> attachments;
            std::optional<std::string> owned_binary;
            size_t bytes = 0;
            std::chrono::steady_clock::time_point queued;
        };
        std::mutex m_outgoing_mutex;
        std::deque<outgoing_packet> m_outgoing;
        size_t m_queued_bytes = 0;
        std::shared_ptr<std::atomic<size_t>> m_writing = std::make_shared<std::atomic<size_t>>(0);
        bool m_drain_scheduled = false;
        bool enqueue(outgoing_packet&& item, size_t max_bytes);
        void drain_outgoing();
        // Returns whether to go on with another burst
        bool send_burst();
        void discard_outgoing();

        std::chrono::steady_clock::time_point m_attachment_deadline;
        void wait_for_attachments();
        void arm_watchdog(std::chrono::milliseconds delay);
        void protocol_error(const char* reason);

        void timeout_reconnect(asio_sockio::error_code const& ec);

        unsigned next_delay() const;

        socket::ptr get_socket_locked(std::string const& nsp);

        socket::ptr const& find_or_create_socket(std::string const& nsp);

        void sockets_invoke_void(void (sio::socket::* fn)(void));

        void on_decode(packet const& pack);

        //websocket callbacks
        void on_fail(connection_hdl con);

        void on_open(connection_hdl con);

        void on_close(connection_hdl con);

        void on_message(connection_hdl con, message_ptr msg);

        void close_transport(connection_hdl con);

        //socketio callbacks
        void on_handshake(message::ptr const& message);

        void on_ping();

        void reset_states();

        void clear_timers();

        // Percent encode query string
        std::string encode_query_string(const std::string& query);

        // Builds the "&key=value" suffix appended to the handshake URL
        std::string build_query_string(const std::map<std::string, std::string>& query);

        // Connection pointer for client functions.
        connection_hdl m_con;
        client_type m_client;

        // Socket.IO server settings
        std::string m_sid;
        std::string m_base_url;
        std::string m_query_string;
        std::mutex m_query_mutex;
        std::map<std::string, std::string> m_http_headers;
		message::ptr m_auth;

        unsigned int m_ping_interval;
        unsigned int m_ping_timeout;

        std::unique_ptr<std::thread> m_network_thread;

        // Held while m_network_thread is started or joined, connect() and sync_close() can overlap
        std::mutex m_thread_mutex;

        // Bumped by every close(), so a connect() still waiting for the previous connection knows it was cancelled
        std::atomic<unsigned> m_close_requests{0};

        packet_manager m_packet_mgr;

        std::unique_ptr<asio_sockio::steady_timer> m_ping_timeout_timer;

        std::unique_ptr<asio_sockio::steady_timer> m_attachment_timer;
        std::unique_ptr<asio_sockio::steady_timer> m_reconn_timer;

        std::atomic<con_state> m_con_state;

        client::con_listener m_open_listener;
        client::con_listener m_fail_listener;
        client::con_listener m_reconnecting_listener;
        client::reconnect_listener m_reconnect_listener;
        client::close_listener m_close_listener;

        client::socket_listener m_socket_open_listener;
        client::socket_listener m_socket_close_listener;

        client::auth_provider m_auth_provider;

        client::query_provider m_query_provider;

        client::tls_error_listener m_tls_error_listener;

        std::map<const std::string, socket::ptr> m_sockets;

        std::mutex m_socket_mutex;

        unsigned m_reconn_delay;

        unsigned m_reconn_delay_max;

        unsigned m_reconn_attempts;

        unsigned m_reconn_made;

        //passthrough path of plugin
        std::string m_path;

#if SIO_TLS
        int verify_mode = -1;

        // Host of the current attempt, for the certificate check (network thread)
        std::string m_tls_host;

        // Why the current attempt failed the certificate check, empty if it didn't (network thread)
        std::string m_tls_verify_error;

        // Engine CA bundle and pinning, looked up by connect() on the caller's thread
        const ISslCertificateManager* m_certificate_manager = nullptr;
#endif

        friend class sio::client;
        friend class sio::socket;
    };
}
#endif // SIO_CLIENT_IMPL_H