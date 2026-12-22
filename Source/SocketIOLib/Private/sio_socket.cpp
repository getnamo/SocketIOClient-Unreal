// Modifications Copyright 2018-current Getnamo. All Rights Reserved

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

#if !defined(LOG)
#define LOG(x)
#endif

/* For this code, we will use standalone ASIO
   and websocketpp in C++11 mode only */
#define ASIO_STANDALONE
#define _WEBSOCKETPP_CPP11_STL_

#include "sio_socket.h"
#include "internal/sio_packet.h"
#include "internal/sio_client_impl.h"
#include <asio/steady_timer.hpp>
#include <asio/error_code.hpp>
#include <queue>
#include <climits>
#include <chrono>
#include <cstdarg>
#include <functional>
#include <atomic>

#if defined(DEBUG) && DEBUG
#define LOG(x) std::cout << x
#else
#define LOG(x)
#endif

#define NULL_GUARD(_x_)  \
    if(_x_ == NULL) return

namespace sio
{
    class event_adapter
    {
    public:
        static inline event create_event(std::string const& nsp,std::string const& name,message::list&& message,bool need_ack)
        {
            return event(nsp,name,std::move(message),need_ack);
        }
    };
    
    const std::string& event::get_nsp() const
    {
        return m_nsp;
    }
    
    const std::string& event::get_name() const
    {
        return m_name;
    }
    
    const message::ptr& event::get_message() const
    {
        if(m_messages.size()>0)
            return m_messages[0];
        else
        {
            static message::ptr null_ptr;
            return null_ptr;
        }
    }

    const message::list& event::get_messages() const
    {
        return m_messages;
    }
    
    bool event::need_ack() const
    {
        return m_need_ack;
    }
    
    void event::put_ack_message(message::list const& ack_message)
    {
        if(m_need_ack)
            m_ack_message = std::move(ack_message);
    }
    
    event::event(std::string const& nsp,std::string const& name,message::list&& messages,bool need_ack):
        m_nsp(nsp),
        m_name(name),
        m_messages(std::move(messages)),
        m_need_ack(need_ack)
    {
    }

    event::event(std::string const& nsp,std::string const& name,message::list const& messages,bool need_ack):
        m_nsp(nsp),
        m_name(name),
        m_messages(messages),
        m_need_ack(need_ack)
    {
    }
    
    message::list const& event::get_ack_message() const
    {
        return m_ack_message;
    }
    
    message::list& event::get_ack_message_impl()
    {
        return m_ack_message;
    }
    
    class socket::impl
    {
    public:
        
        impl(client_impl_base *,std::string const&, message::ptr const&);
        ~impl();
        
        void on(std::string const& event_name,event_listener_aux const& func);
        
        void on(std::string const& event_name,event_listener const& func);
        
        void off(std::string const& event_name);
        
        void off_all();
        
#define SYNTHESIS_SETTER(__TYPE__,__FIELD__) \
    void set_##__FIELD__(__TYPE__ const& l) \
        { m_##__FIELD__ = l;}
        
        SYNTHESIS_SETTER(error_listener, error_listener) //socket io errors
        
#undef SYNTHESIS_SETTER
        
        void on_error(error_listener const& l);
        
        void off_error();
        
        void close();

        void connect();

        queue_stats get_queue_stats();
        bool try_emit(const std::string& name, const message::list& messages, size_t max_bytes);

        void emit_binary(const std::string& name, std::string&& bytes);
        void emit(std::string const& name, message::list const& msglist, std::function<void (message::list const&)> const& ack);
        
        std::string const& get_namespace() const {return m_nsp;}

        std::string const& get_socket_id() const { return m_socket_id; }
        void set_auth(const message::ptr& auth) { m_auth = auth; }
        
    protected:
        void on_connected();
        
        void on_close();
        
        void on_open();
        
        void on_message_packet(packet const& packet);
        
        void on_disconnect();

        void finish_close();
        
    private:
        
        // Message Parsing callbacks.
        void on_socketio_event(const packet& p);
        void on_socketio_ack(int msgId, message::list const& message);
        void on_socketio_error(message::ptr const& err_message);
        
        struct binding
        {
            event_listener full;
            event_listener_aux first;
        };
        using binding_ptr = std::shared_ptr<const binding>;
        binding_ptr get_bind_listener_locked(string const& event);
        
        void ack(int msgId, string const& name, message::list const& ack_message);
        
        void timeout_connection(const lib::error_code &ec);
        
        void send_connect();

        void connect_if_idle();

        void start_close_timer();
        
        void send_packet(packet& p);
        const std::string& binary_header(const std::string& name);
        

        
        // ACK IDs are namespace-local and serialized with the callback map.
        unsigned m_next_ack = 1;
        
        sio::client_impl_base *m_client;
        
        std::atomic<bool> m_connected;
        // Namespace connect was rejected by the server (connect error). Like the JS client, don't
        // re-send it on transport (re)open until connect() is called explicitly.
        std::atomic<bool> m_rejected;
		std::string m_nsp;
		message::ptr m_auth;

        std::string m_socket_id;
        
        std::map<unsigned int, std::function<void (message::list const&)> > m_acks;
        
        std::map<std::string, binding_ptr> m_event_binding;
        
        error_listener m_error_listener;
        
        std::unique_ptr<asio_sockio::system_timer> m_connection_timer;

        // close() is waiting on m_connection_timer for a reply, to its DISCONNECT or to a CONNECT still in flight
        std::atomic<bool> m_close_pending{false};

        // close() was called on a connected socket and its on_close() is still due
        std::atomic<bool> m_leaving{false};

        // on_close() can be reached from the io thread and, once that has ended,
        // from the one closing the client. Only one may run the teardown.
        std::atomic<bool> m_close_invoked;

        std::queue<packet> m_packet_queue;
        // Protected by m_packet_mutex. The namespace is fixed for this socket.
        std::string m_binary_name;
        std::string m_binary_header;
        
        std::mutex m_event_mutex;

		std::mutex m_packet_mutex;
        
        friend class socket;
    };
    
    void socket::impl::on(std::string const& event_name,event_listener_aux const& func)
    {
        auto listener = std::make_shared<binding>();
        listener->first = func;
        std::lock_guard<std::mutex> guard(m_event_mutex);
        m_event_binding[event_name] = std::move(listener);
    }
    
    void socket::impl::on(std::string const& event_name,event_listener const& func)
    {
        auto listener = std::make_shared<binding>();
        listener->full = func;
        std::lock_guard<std::mutex> guard(m_event_mutex);
        m_event_binding[event_name] = std::move(listener);
    }
    
    void socket::impl::off(std::string const& event_name)
    {
        std::lock_guard<std::mutex> guard(m_event_mutex);
        auto it = m_event_binding.find(event_name);
        if(it!=m_event_binding.end())
        {
            m_event_binding.erase(it);
        }
    }
    
    void socket::impl::off_all()
    {
        std::lock_guard<std::mutex> guard(m_event_mutex);
        m_event_binding.clear();
    }
    
    void socket::impl::on_error(error_listener const& l)
    {
        m_error_listener = l;
    }
    
    void socket::impl::off_error()
    {
        m_error_listener = nullptr;
    }
    
    socket::impl::impl(client_impl_base *client,std::string const& nsp, message::ptr const& auth):
        m_client(client),
        m_connected(false),
        m_rejected(false),
        m_nsp(nsp),
        m_auth(auth),
        m_close_invoked(false)
    {
        NULL_GUARD(client);
        if(m_client->opened())
        {
            send_connect();
        }
    }
    
    socket::impl::~impl()
    {
        
    }

    void socket::impl::emit(std::string const& name, message::list const& msglist, std::function<void (message::list const&)> const& ack)
    {
        // Serialize ACK registration with disconnect and offline queue admission.
        std::lock_guard<std::mutex> pending(m_packet_mutex);
        if (!m_client) return;
        int pack_id;
        if(ack)
        {
            std::lock_guard<std::mutex> guard(m_event_mutex);
            do
            {
                pack_id = static_cast<int>(m_next_ack);
                m_next_ack = m_next_ack == INT_MAX ? 0 : m_next_ack + 1;
            } while (m_acks.count(pack_id));
            m_acks[pack_id] = ack;
        }
        else
        {
            pack_id = -1;
        }
        if (m_connected && !ack && msglist.size() == 1 && msglist[0] &&
            msglist[0]->get_flag() == message::flag_binary && msglist[0]->get_binary() &&
            name.size() <= 128 && m_nsp.size() <= 128)
        {
            m_client->send_binary(binary_header(name), msglist[0]->get_binary());
            return;
        }
        if (m_connected) m_client->send_event(m_nsp, name, msglist, pack_id, SIZE_MAX);
        else m_packet_queue.emplace(m_nsp, msglist.to_array_message(name), pack_id);
    }
    
    // m_packet_mutex protects the one-entry cache. Only the placeholder is
    // encoded here. Never keep a reference to the application's attachment.
    const std::string& socket::impl::binary_header(const std::string& name)
    {
        if (m_binary_header.empty() || m_binary_name != name)
        {
            std::vector<std::shared_ptr<const std::string>> unused;
            m_binary_header.clear();
            packet::encode_event(m_nsp, name, message::list(std::make_shared<std::string>()),
                                 -1, m_binary_header, unused);
            m_binary_name = name;
        }
        return m_binary_header;
    }

    void socket::impl::emit_binary(const std::string& name, std::string&& bytes)
    {
        std::lock_guard<std::mutex> guard(m_packet_mutex);
        if (!m_client) return;
        if (m_connected && name.size() <= 128 && m_nsp.size() <= 128)
        {
            m_client->send_binary(binary_header(name), std::move(bytes));
            return;
        }
        message::list args(std::make_shared<std::string>(std::move(bytes)));
        if (m_connected) m_client->send_event(m_nsp, name, args, -1, SIZE_MAX);
        else m_packet_queue.emplace(m_nsp, args.to_array_message(name));
    }

    void socket::impl::send_connect()
    {
        NULL_GUARD(m_client);
        m_close_pending = false;    // a new CONNECT replaces any earlier close
        m_leaving = false;
        packet p(packet::type_connect, m_nsp, m_client->resolve_auth(m_auth));
        m_client->send(p);
        m_connection_timer.reset(new asio_sockio::system_timer(m_client->get_io_service()));
        lib::error_code ec;
        m_connection_timer->expires_from_now(std::chrono::milliseconds(20000), ec);
        // No lifetime pin here: send_connect can run inside client_impl::socket(),
        // which holds m_socket_mutex across construction — a find_socket lookup
        // would relock the held mutex. Cancellation-at-teardown is instead
        // covered by timeout_connection checking ec before touching any member.
        m_connection_timer->async_wait(std::bind(&socket::impl::timeout_connection, this, std::placeholders::_1));
    }
    
    void socket::impl::close()
    {
        // Read once, on_close() clears it on the network thread
        sio::client_impl_base* const client = m_client;
        NULL_GUARD(client);
        if(m_connected)
        {
            packet p(packet::type_disconnect, m_nsp);
            send_packet(p);
            
            // Pin the owning socket so the deferred on_close can never run on
            // a freed impl. If the socket is no longer registered, teardown is
            // already being handled elsewhere — skip the deferred close.
            sio::socket::ptr self = client->find_socket(m_nsp);
            if(!self)
            {
                return;
            }
            m_leaving = true;
            m_close_pending = true;
            // The network thread owns the timer, it may be handling a transport loss right now
            client->get_io_service().post([this, self]
            {
                start_close_timer();
            });
        }
        else if(!m_rejected && !client->opened())
        {
            // The whole client is closing, so a CONNECT still in flight won't be answered either
            m_close_pending = true;
        }
    }
    
    void socket::impl::start_close_timer()
    {
        NULL_GUARD(m_client);
        if(!m_leaving)
        {
            return;
        }
        if(!m_connected)
        {
            // The transport went first, no reply is coming
            on_close();
            return;
        }
        sio::socket::ptr self = m_client->find_socket(m_nsp);
        if(!self)
        {
            return;
        }
        if(!m_connection_timer)
        {
            m_connection_timer.reset(new asio_sockio::system_timer(m_client->get_io_service()));
        }
        lib::error_code ec;
        m_connection_timer->expires_from_now(std::chrono::milliseconds(3000), ec);
        m_connection_timer->async_wait([this, self](const asio_sockio::error_code& timer_ec)
        {
            // Cancelled (connection re-established, or teardown already ran
            // on_close directly) — the deferred close must not fire.
            if(timer_ec)
            {
                return;
            }
            on_close();
        });
    }

    // After the network thread ended, for a close() it never got to. Left alone, the socket
    // would be closed by the next connection's run loop instead.
    void socket::impl::finish_close()
    {
        if(m_leaving)
        {
            on_close();
        }
    }
    
    void socket::impl::connect()
    {
        // Read once, on_close() clears it on the network thread
        sio::client_impl_base* const client = m_client;
        NULL_GUARD(client);
        m_rejected = false;
        // The network thread owns the timer, and may be sending the CONNECT itself right now.
        // Pinned like in close(), a socket no longer registered is already torn down.
        if(sio::socket::ptr self = client->find_socket(m_nsp))
        {
            client->get_io_service().dispatch([this, self]
            {
                connect_if_idle();
            });
        }
    }

    void socket::impl::connect_if_idle()
    {
        NULL_GUARD(m_client);
        // An armed connection timer means a connect is already in flight
        if(!m_connected && !m_connection_timer && m_client->opened())
        {
            send_connect();
        }
    }

    void socket::impl::on_connected()
    {
        if(m_connection_timer)
        {
            m_connection_timer->cancel();
            m_connection_timer.reset();
        }
        {
            std::lock_guard<std::mutex> guard(m_packet_mutex);
            if (m_connected || !m_client) return;
            // Drain before publishing the connection so live emits cannot overtake offline events.
            while (!m_packet_queue.empty())
            {
                m_client->send(m_packet_queue.front());
                m_packet_queue.pop();
            }
            m_connected = true;
        }
        m_client->on_socket_opened(m_nsp);
    }

    void socket::impl::on_close()
    {
        // Teardown is terminal (remove_socket below), so it must run exactly once.
        if(m_close_invoked.exchange(true))
        {
            return;
        }
        NULL_GUARD(m_client);
        sio::client_impl_base *client = m_client;

        if(m_connection_timer)
        {
            m_connection_timer->cancel();
            m_connection_timer.reset();
        }
        decltype(m_acks) expired;
        {
            std::lock_guard<std::mutex> guard(m_packet_mutex);
            m_client = nullptr;
            m_connected = false;
            while (!m_packet_queue.empty()) m_packet_queue.pop();
        }
        {
            std::lock_guard<std::mutex> guard(m_event_mutex);
            expired.swap(m_acks);
        }
        client->on_socket_closed(m_nsp);
        client->remove_socket(m_nsp);
    }
    
    void socket::impl::on_open()
    {
        // A namespace created just after OPEN may already have sent CONNECT.
        if(m_rejected || m_connected || m_connection_timer)
        {
            return;
        }
        send_connect();
    }
    
    void socket::impl::on_disconnect()
    {
        NULL_GUARD(m_client);
        decltype(m_acks) expired;
        bool was_connected = false;
        {
            std::lock_guard<std::mutex> guard(m_packet_mutex);
            was_connected = m_connected.exchange(false);
            if (was_connected)
            {
                // The server cannot ACK events from the lost session.
                std::lock_guard<std::mutex> events(m_event_mutex);
                expired.swap(m_acks);
            }
        }

        // No CONNECT reply can arrive on a lost transport. Cancel its timer but
        // keep the socket and bindings for on_open() to retry on a new transport.
        // Not on a connected socket: it has no CONNECT in flight, only close() uses the timer then.
        if(!was_connected && !m_close_pending)
        {
            m_connection_timer.reset();
        }
        // An explicit close still finishes after the transport callback.
        else if(m_close_pending && m_connection_timer)
        {
            sio::socket::ptr self = m_client->find_socket(m_nsp);
            if(self)
            {
                lib::error_code ec;
                m_connection_timer->expires_from_now(std::chrono::milliseconds(0), ec);
                m_connection_timer->async_wait([this, self](const asio_sockio::error_code& timer_ec)
                {
                    if(!timer_ec)
                    {
                        on_close();
                    }
                });
            }
        }
    }
    
    void socket::impl::on_message_packet(packet const& p)
    {
        NULL_GUARD(m_client);
        if(p.get_nsp() == m_nsp)
        {
            switch (p.get_type())
            {
            // Connect open
            case packet::type_connect:
            {
                LOG("Received Message type (Connect)"<<std::endl);

				const object_message* obj_ptr = (p.get_message() && p.get_message()->get_flag() == message::flag_object) ? static_cast<const object_message*>(p.get_message().get()) : nullptr;
				if(obj_ptr)
                {
                    const map<string, message::ptr>* values = &(obj_ptr->get_map());
                    auto it = values->find("sid");
                    if (it != values->end() && it->second && it->second->get_flag() == message::flag_string) {
                        m_socket_id = static_pointer_cast<string_message>(it->second)->get_string();
                    }
                }

                this->on_connected();
                break;
            }
            case packet::type_disconnect:
            {
                LOG("Received Message type (Disconnect)"<<std::endl);
                this->on_close();
                break;
            }
            case packet::type_event:
            case packet::type_binary_event:
            {
                LOG("Received Message type (Event)"<<std::endl);
                on_socketio_event(p);
                break;
            }
                // Ack
            case packet::type_ack:
            case packet::type_binary_ack:
            {
                LOG("Received Message type (ACK)"<<std::endl);
                const message::ptr ptr = p.get_message();
                if(ptr && ptr->get_flag() == message::flag_array)
                {
					message::list msglist(ptr->get_vector());
					this->on_socketio_ack(p.get_pack_id(),msglist);
                }
				else
				{
					this->on_socketio_ack(p.get_pack_id(),message::list(ptr));
				}
                break;
            }
                // Error
            case packet::type_error:
            {
                LOG("Received Message type (ERROR)"<<std::endl);
                // Connect error (e.g. auth rejected): keep the socket and its bindings instead of letting the
                // connection timeout remove it, but don't retry until connect() is called (JS client behavior).
                if(!m_connected)
                {
                    m_rejected = true;
                    if(m_connection_timer)
                    {
                        m_connection_timer->cancel();
                        m_connection_timer.reset();
                    }
                }
                this->on_socketio_error(p.get_message());
                break;
            }
            default:
                break;
            }
        }
    }
    
    void socket::impl::on_socketio_event(const packet& p)
    {
        const auto& payload = p.get_message();
        const auto& single = p.single_event_name();
        if (!payload) return;
        if (!single && (payload->get_flag() != message::flag_array || payload->get_vector().empty() ||
            !payload->get_vector()[0] || payload->get_vector()[0]->get_flag() != message::flag_string))
            return;

        const auto& name = (single ? single : payload->get_vector()[0])->get_string();
        // Pin the binding through reentrant off()/on() without copying the
        // captured Unreal delegates or holding the mutex during user code.
        auto listener = get_bind_listener_locked(name);
        const int id = p.get_pack_id();
        if (listener && listener->full)
        {
            auto args = single ? message::list(payload) :
                message::list(std::vector<message::ptr>(payload->get_vector().begin() + 1,
                                                        payload->get_vector().end()));
            auto ev = event_adapter::create_event(p.get_nsp(), name, std::move(args), id >= 0);
            listener->full(ev);
            if (id >= 0) ack(id, name, ev.get_ack_message());
            return;
        }

        // The auxiliary API exposes only the first argument. Keep the empty
        // ACK behavior even when no listener is registered.
        message::list response;
        if (listener && listener->first)
        {
            const message::ptr empty;
            const auto& first = single ? payload :
                (payload->get_vector().size() > 1 ? payload->get_vector()[1] : empty);
            listener->first(name, first, id >= 0, response);
        }
        if (id >= 0) ack(id, name, response);
    }

    void socket::impl::ack(int msgId, const string &, const message::list &ack_message)
    {
        packet p(m_nsp, ack_message.to_array_message(),msgId,true);
        send_packet(p);
    }
    
    void socket::impl::on_socketio_ack(int msgId, message::list const& message)
    {
        std::function<void (message::list const&)> l;
        {
            std::lock_guard<std::mutex> guard(m_event_mutex);
            auto it = m_acks.find(msgId);
            if(it!=m_acks.end())
            {
                l = std::move(it->second);
                m_acks.erase(it);
            }
        }
        if(l)l(message);
    }
    
    void socket::impl::on_socketio_error(message::ptr const& err_message)
    {
        if(m_error_listener)m_error_listener(err_message);
    }
    
    void socket::impl::timeout_connection(const lib::error_code &ec)
    {
        // Check the timer result before touching any member: on cancellation
        // during teardown `this` may already be freed (constructor-armed timer
        // has no lifetime pin — see send_connect).
        if(ec)
        {
            return;
        }
        NULL_GUARD(m_client);
        m_connection_timer.reset();
        LOG("Connection timeout,close socket."<<std::endl);
        //Should close socket if no connected message arrive.Otherwise we'll never ask for open again.
        this->on_close();
    }
    
    void socket::impl::send_packet(sio::packet& p)
    {
        std::lock_guard<std::mutex> guard(m_packet_mutex);
        if (!m_client) return;
        if (m_connected) m_client->send(p);
        else m_packet_queue.push(std::move(p));
    }

    bool socket::impl::try_emit(const std::string& name, const message::list& messages, size_t max_bytes)
    {
        std::lock_guard<std::mutex> guard(m_packet_mutex);
        if (!m_client || !m_connected || !max_bytes) return false;
        return m_client->send_event(m_nsp, name, messages, -1, max_bytes);
    }

    socket::queue_stats socket::impl::get_queue_stats()
    {
        std::lock_guard<std::mutex> guard(m_packet_mutex);
        queue_stats result = m_client ? m_client->queue_stats() : queue_stats{};
        result.offline_events = m_packet_queue.size();
        std::lock_guard<std::mutex> events(m_event_mutex);
        result.pending_acks = m_acks.size();
        return result;
    }

    socket::impl::binding_ptr socket::impl::get_bind_listener_locked(const string &event)
    {
        std::lock_guard<std::mutex> guard(m_event_mutex);
        auto it = m_event_binding.find(event);
        if(it!=m_event_binding.end())
        {
            return it->second;
        }
        return {};
    }
    
    socket::socket(client_impl_base* client,std::string const& nsp,message::ptr const& auth):
        m_impl(new impl(client,nsp,auth))
    {
    }
    
    socket::~socket()
    {
        delete m_impl;
    }
    
    void socket::on(std::string const& event_name,event_listener const& func)
    {
        m_impl->on(event_name, func);
    }
    
    void socket::on(std::string const& event_name,event_listener_aux const& func)
    {
        m_impl->on(event_name, func);
    }
    
    void socket::off(std::string const& event_name)
    {
        m_impl->off(event_name);
    }
    
    void socket::off_all()
    {
        m_impl->off_all();
    }
    
    void socket::close()
    {
        m_impl->close();
    }

    void socket::connect()
    {
        m_impl->connect();
    }

    void socket::on_error(error_listener const& l)
    {
        m_impl->on_error(l);
    }
    
    void socket::off_error()
    {
        m_impl->off_error();
    }

    void socket::set_auth(const sio::message::ptr& auth)
    {
        m_impl->set_auth(auth);
    }

    socket::queue_stats socket::get_queue_stats() const
    {
        return m_impl->get_queue_stats();
    }

    bool socket::try_emit(const std::string& name, const message::list& messages, size_t max_bytes)
    {
        return m_impl->try_emit(name, messages, max_bytes);
    }

    void socket::emit_binary(const std::string& name, std::string&& bytes)
    {
        m_impl->emit_binary(name, std::move(bytes));
    }

    void socket::emit(std::string const& name, message::list const& msglist, std::function<void (message::list const&)> const& ack)
    {
        m_impl->emit(name, msglist,ack);
    }
    
    std::string const& socket::get_namespace() const
    {
        return m_impl->get_namespace();
    }
    
	std::string const& socket::get_socket_id() const
	{
        return m_impl->get_socket_id();
	}

	void socket::on_connected()
	{
        m_impl->on_connected();
	}

	void socket::on_close()
    {
        m_impl->on_close();
    }
    
    void socket::on_open()
    {
        m_impl->on_open();
    }
    
    void socket::on_message_packet(packet const& p)
    {
        m_impl->on_message_packet(p);
    }
    
    void socket::on_disconnect()
    {
        m_impl->on_disconnect();
    }

    void socket::finish_close()
    {
        m_impl->finish_close();
    }
}




