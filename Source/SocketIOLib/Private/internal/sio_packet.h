// Modifications Copyright 2018-current Getnamo. All Rights Reserved
//
//  sio_packet.h
//
//  Created by Melo Yao on 3/19/15.
//

#ifndef SIO_PACKET_H
#define SIO_PACKET_H
#include "sio_message.h"
#include <functional>
#include <optional>

namespace sio
{
    using namespace std;

    class packet
    {
    public:
        enum frame_type
        {
            frame_open = 0,
            frame_close = 1,
            frame_ping = 2,
            frame_pong = 3,
            frame_message = 4,
            frame_upgrade = 5,
            frame_noop = 6
        };

        enum type
        {
            type_min = 0,
            type_connect = 0,
            type_disconnect = 1,
            type_event = 2,
            type_ack = 3,
            type_error = 4,
            type_binary_event = 5,
            type_binary_ack = 6,
            type_max = 6,
            type_undetermined = 0x10 //undetermined mask bit
        };
    private:
        frame_type _frame;
        int _type;
        string _nsp;
        int _pack_id;
        message::ptr _message;
        unsigned _pending_buffers;
        string _binary_json;
        message::ptr _single_event_name;
        vector<shared_ptr<const string> > _buffers;
    public:
        packet(string const& nsp, message::ptr const& msg, int pack_id = -1, bool isAck = false);//message type constructor.

        packet(frame_type frame);

        packet(type type, string const& nsp = string(), message::ptr const& msg = message::ptr());//other message types constructor.
        //empty constructor for parse.
        packet();

        frame_type get_frame() const;

        type get_type() const;

        message::ptr const& single_event_name() const { return _single_event_name; }
        bool incomplete() const { return _pending_buffers != 0; }

        // One validated event shape per connection. Never retain its binary payload.
        struct binary_shape
        {
            string json;
            message::ptr name;
        };
        bool parse(string& payload, const binary_shape& last);
        void append_buffer(string&& payload, binary_shape& last);

        // Encode connected events directly from the caller's arguments.
        static void encode_event(const string& nsp, const string& name, const message::list& args,
                                 int id, string& header, vector<shared_ptr<const string>>& buffers);

        bool accept(string& payload_ptr, vector<shared_ptr<const string> >& buffers); //return true if has binary buffers.

        string const& get_nsp() const;

        message::ptr const& get_message() const;

        int get_pack_id() const;

    };

    class packet_manager
    {
    public:
        typedef  function<void(packet const&)> decode_callback_function;

        void set_decode_callback(decode_callback_function const& decode_callback);

        bool put_payload(string&& payload, bool binary);
        bool incomplete() const { return m_partial_packet.has_value(); }

        void reset();

    private:
        decode_callback_function m_decode_callback;

        std::optional<packet> m_partial_packet;
        packet::binary_shape m_last_binary;
        size_t m_partial_bytes = 0;
    };
}
#endif
