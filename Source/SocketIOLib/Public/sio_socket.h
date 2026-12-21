// Modifications Copyright 2018-current Getnamo. All Rights Reserved

#ifndef SIO_SOCKET_H
#define SIO_SOCKET_H
#include "sio_message.h"
#include "SocketIOLib.h"
#include <functional>
namespace sio
{
    class event_adapter;
    
    class SOCKETIOLIB_API event
    {
    public:
        const std::string& get_nsp() const;
        
        const std::string& get_name() const;
        
        const message::ptr& get_message() const;

        const message::list& get_messages() const;
        
        bool need_ack() const;
        
        void put_ack_message(message::list const& ack_message);
        
        message::list const& get_ack_message() const;
        
    protected:
        event(std::string const& nsp,std::string const& name,message::list const& messages,bool need_ack);
        event(std::string const& nsp,std::string const& name,message::list&& messages,bool need_ack);

        message::list& get_ack_message_impl();
        
    private:
        const std::string m_nsp;
        const std::string m_name;
        const message::list m_messages;
        const bool m_need_ack;
        message::list m_ack_message;
        
        friend class event_adapter;
    };
    
    class client_impl_base;
    class packet;
    
    //The name 'socket' is taken from concept of official socket.io.
    class SOCKETIOLIB_API socket
    {
    public:
        typedef std::function<void(const std::string& name,message::ptr const& message,bool need_ack, message::list& ack_message)> event_listener_aux;
        
        typedef std::function<void(event& event)> event_listener;
        
        typedef std::function<void(message::ptr const& message)> error_listener;
        
        typedef std::shared_ptr<socket> ptr;
        
        ~socket();
        
        void on(std::string const& event_name,event_listener const& func);
        
        void on(std::string const& event_name,event_listener_aux const& func);
        
        void off(std::string const& event_name);
        
        void off_all();
        
        void close();

        // Re-sends the namespace connect if not connected. A connect the server rejected (connect error)
        // is not retried automatically, call this to retry it (like socket.connect() in the JS client).
        void connect();

        void on_error(error_listener const& l);
        
        void off_error();
        
        void set_auth(const sio::message::ptr& auth);

        struct queue_stats
        {
            size_t queued_bytes = 0;   // encoded, waiting for the network thread (all namespaces)
            size_t writing_bytes = 0;  // handed to WebSocket++, awaiting local write completion
            size_t queued_events = 0;
            unsigned long long oldest_ms = 0;
            size_t offline_events = 0; // unencoded, this namespace
            size_t pending_acks = 0;
        };

        queue_stats get_queue_stats() const;
        // Opt-in admission control for replaceable updates. No offline buffering or implicit retries.
        bool try_emit(const std::string& name, const message::list& messages, size_t max_queued_bytes);

        // Transfer one owned binary attachment without an ACK. Offline sends
        // retain the same FIFO semantics as emit().
        void emit_binary(const std::string& name, std::string&& bytes);

        void emit(std::string const& name, message::list const& msglist = nullptr, std::function<void (message::list const&)> const& ack = nullptr);
        
        std::string const& get_namespace() const;

        std::string const& get_socket_id() const;
        
        socket(client_impl_base*,std::string const&,message::ptr const&);

    protected:

        void on_connected();
        
        void on_close();
        
        void on_open();
        
        void on_disconnect();

        void finish_close();
        
        void on_message_packet(packet const& p);
        
        friend class client_impl_base;
        
    private:
        //disable copy constructor and assign operator.
        socket(socket const&){}
        void operator=(socket const&){}

        class impl;
        impl *m_impl;
    };
}
#endif // SIO_SOCKET_H
