// Modifications Copyright 2018-current Getnamo. All Rights Reserved

//
//  sio_packet.cpp
//
//  Created by Melo Yao on 3/22/15.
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

#include "sio_packet.h"
#include <rapidjson/document.h>
#include <rapidjson/encodedstream.h>
#include <rapidjson/writer.h>
#include <cassert>

#define kBIN_PLACE_HOLDER "_placeholder"

#include <climits>
#include <cmath>

namespace sio
{
    using namespace rapidjsonsocketio;
    using namespace std;
    // Give small packets a local scratch area. Larger documents automatically
    // spill to RapidJSON's allocator and release that storage after conversion.
    using scratch_pool = MemoryPoolAllocator<>;
    using scratch_buffer = GenericStringBuffer<UTF8<>, scratch_pool>;
    using packet_writer = Writer<scratch_buffer, UTF8<>, UTF8<>, scratch_pool>;

    // Write the tree once. Binary placeholders refer to separate WebSocket messages.
    static void write_message(const message::ptr& msg, packet_writer& writer,
                              vector<shared_ptr<const string>>& buffers)
    {
        if (!msg) { writer.Null(); return; }
        switch (msg->get_flag())
        {
        case message::flag_integer: writer.Int64(msg->get_int()); break;
        case message::flag_double:
            if (std::isfinite(msg->get_double())) writer.Double(msg->get_double());
            else writer.Null();
            break;
        case message::flag_boolean: writer.Bool(msg->get_bool()); break;
        case message::flag_null: writer.Null(); break;
        case message::flag_string:
        {
            const auto& value = msg->get_string();
            writer.String(value.data(), static_cast<SizeType>(value.size()));
            break;
        }
        case message::flag_binary:
            if (!msg->get_binary()) { writer.Null(); break; }
            writer.StartObject();
            writer.Key(kBIN_PLACE_HOLDER);
            writer.Bool(true);
            writer.Key("num");
            writer.Uint(static_cast<unsigned>(buffers.size()));
            writer.EndObject();
            buffers.push_back(msg->get_binary());
            break;
        case message::flag_array:
            writer.StartArray();
            for (const auto& value : msg->get_vector()) write_message(value, writer, buffers);
            writer.EndArray();
            break;
        case message::flag_object:
            writer.StartObject();
            for (const auto& field : msg->get_map())
            {
                writer.Key(field.first.data(), static_cast<SizeType>(field.first.size()));
                write_message(field.second, writer, buffers);
            }
            writer.EndObject();
            break;
        }
    }

    message::ptr from_json(Value const& value, vector<shared_ptr<const string> > const& buffers)
    {
        if (value.IsInt64())
        {
            return int_message::create(value.GetInt64());
        }
        else if (value.IsUint64())
        {
            // Preserve legacy handling of out-of-range integer fields. Callers
            // inspect the value type before accepting IDs and timer settings.
            return null_message::create();
        }
        else if (value.IsDouble())
        {
            return double_message::create(value.GetDouble());
        }
        else if (value.IsString())
        {
            string str(value.GetString(), value.GetStringLength());
            return string_message::create(std::move(str));
        }
        else if (value.IsArray())
        {
            message::ptr ptr = array_message::create();
            ptr->get_vector().reserve(value.Size());
            for (SizeType i = 0; i < value.Size(); ++i) {
                auto child = from_json(value[i], buffers);
                if (!child) return nullptr;
                ptr->get_vector().push_back(std::move(child));
            }
            return ptr;
        }
        else if (value.IsObject())
        {
            //binary placeholder
            auto mem_it = buffers.empty() ? value.MemberEnd() : value.FindMember(kBIN_PLACE_HOLDER);
            if (mem_it != value.MemberEnd() && mem_it->value.IsBool() && mem_it->value.GetBool()) {

                if (!value.HasMember("num") || !value["num"].IsInt()) return nullptr;
                int num = value["num"].GetInt();
                if (num >= 0 && num < static_cast<int>(buffers.size()))
                {
                    return binary_message::create(buffers[num]);
                }
                return message::ptr();
            }
            //real object message.
            message::ptr ptr = object_message::create();
            for (auto it = value.MemberBegin(); it != value.MemberEnd(); ++it)
            {
                if (it->name.IsString())
                {
                    string key(it->name.GetString(), it->name.GetStringLength());
                    auto child = from_json(it->value, buffers);
                    if (!child) return nullptr;
                    ptr->get_map()[std::move(key)] = std::move(child);
                }
            }
            return ptr;
        }
        else if (value.IsBool())
        {
            return bool_message::create(value.GetBool());
        }
        else if (value.IsNull())
        {
            return null_message::create();
        }
        return message::ptr();
    }

    packet::packet(string const& nsp, message::ptr const& msg, int pack_id, bool isAck) :
        _frame(frame_message),
        _type((isAck ? type_ack : type_event) | type_undetermined),
        _nsp(nsp),
        _pack_id(pack_id),
        _message(msg),
        _pending_buffers(0)
    {
        assert((!isAck
            || (isAck && pack_id >= 0)));
    }

    packet::packet(type type, string const& nsp, message::ptr const& msg) :
        _frame(frame_message),
        _type(type),
        _nsp(nsp),
        _pack_id(-1),
        _message(msg),
        _pending_buffers(0)
    {

    }

    packet::packet(packet::frame_type frame) :
        _frame(frame),
        _type(type_undetermined),
        _pack_id(-1),
        _pending_buffers(0)
    {

    }

    packet::packet() :
        _type(type_undetermined),
        _pack_id(-1),
        _pending_buffers(0)
    {

    }


    void packet::append_buffer(string&& payload, binary_shape& last)
    {
        auto bytes = make_shared<string>(std::move(payload));
        --_pending_buffers;
        // Most binary streams repeat exactly [eventName, placeholder(0)].
        // Compare the entire JSON with a previously decoded single-attachment
        // event. Namespace and ACK ID are parsed separately on every packet.
        const bool single = _type == type_binary_event && !_pending_buffers && _buffers.empty();
        if (_single_event_name)
        {
            _message = binary_message::create(bytes);
            return;
        }

        _buffers.push_back(std::move(bytes));
        if (_pending_buffers) return;
        Document doc;
        doc.Parse<0>(_binary_json.data(), _binary_json.size());
        if (!doc.HasParseError()) _message = from_json(doc, _buffers);
        _buffers.clear();
        if (single && _binary_json.size() <= 512 && _message && _message->get_flag() == message::flag_array)
        {
            const auto& args = _message->get_vector();
            if (args.size() == 2 && args[0]->get_flag() == message::flag_string &&
                args[1]->get_flag() == message::flag_binary)
            {
                last.json = std::move(_binary_json);
                last.name = args[0];
            }
        }
    }

    // Parse the decimal fields without allocating substrings or accepting partial IDs.
    static bool read_number(const string& text, size_t& pos, int& result)
    {
        const size_t start = pos;
        result = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
        {
            const int digit = text[pos++] - '0';
            if (result > (INT_MAX - digit) / 10) return false;
            result = result * 10 + digit;
        }
        return start != pos;
    }

    bool packet::parse(string& text, const binary_shape& last)
    {
        if (text.empty() || text[0] < '0' || text[0] > '6') return false;
        _frame = static_cast<frame_type>(text[0] - '0');
        size_t pos = 1;
        _nsp = "/";
        if (_frame == frame_message)
        {
            if (pos == text.size()) return false;
            _type = text[pos++] - '0';
            if (_type < type_min || _type > type_max) return false;
            if (_type == type_binary_event || _type == type_binary_ack)
            {
                int count;
                if (!read_number(text, pos, count) || count < 1 || count > 10 ||
                    pos == text.size() || text[pos++] != '-') return false;
                _pending_buffers = count;
            }
            if (pos < text.size() && text[pos] == '/')
            {
                const size_t comma = text.find(',', pos);
                _nsp = text.substr(pos, comma - pos);
                pos = comma == string::npos ? text.size() : comma + 1;
            }
            if (pos < text.size() && text[pos] >= '0' && text[pos] <= '9' &&
                !read_number(text, pos, _pack_id)) return false;
        }
        else if (_frame != frame_open)
        {
            return true; // Engine.IO control packets carry no Socket.IO JSON.
        }

        if (pos == text.size())
            return _frame == frame_message && !incomplete();
        if ((_type == type_ack || _type == type_binary_ack) && _pack_id < 0) return false;
        if (incomplete())
        {
            // A hit needs neither a copy of the JSON nor an array wrapper.
            if (_type == type_binary_event && _pending_buffers == 1 && last.name &&
                text.compare(pos, string::npos, last.json) == 0)
                _single_event_name = last.name;
            else
                _binary_json.assign(text, pos, string::npos);
            return true;
        }
        // The frame is ours to consume. In-situ decoding unescapes strings
        // in the frame, then from_json copies values into owning messages.
        // Binary headers above stay byte-exact for attachment matching.
        if (text.find('\0', pos) != string::npos) return false;
        alignas(16) unsigned char storage[2048];
        scratch_pool pool(storage, sizeof(storage));
        // Keep the parser stack separate so that growing a large array
        // can release the previous stack block while the DOM is still live.
        CrtAllocator stack;
        Document doc(&pool, 256, &stack);
        doc.ParseInsitu<0>(text.data() + pos);
        if (doc.HasParseError()) return false;
        if (_type == type_event && doc.IsArray() && doc.Size() == 2 && doc[0].IsString())
        {
            _single_event_name = from_json(doc[0], {});
            _message = from_json(doc[1], {});
        }
        else _message = from_json(doc, {});
        return _message != nullptr;
    }

    static void append_header(string& out, int type, const string& nsp, int id,
                              size_t count, const scratch_buffer& json)
    {
        out.reserve(out.size() + json.GetSize() + nsp.size() + 16);
        out.push_back(static_cast<char>('0' + type));
        if (count)
        {
            out += std::to_string(count);
            out.push_back('-');
        }
        if (!nsp.empty() && nsp != "/")
        {
            out += nsp;
            out.push_back(',');
        }
        if (id >= 0) out += std::to_string(id);
        if (json.GetSize()) out.append(json.GetString(), json.GetSize());
    }

    void packet::encode_event(const string& nsp, const string& name, const message::list& args,
                              int id, string& header, vector<shared_ptr<const string>>& buffers)
    {
        alignas(16) unsigned char storage[1024];
        scratch_pool pool(storage, sizeof(storage), 1024);
        scratch_buffer json(&pool);
        packet_writer writer(json, &pool, 8);
        writer.StartArray();
        writer.String(name.data(), static_cast<SizeType>(name.size()));
        for (size_t i = 0; i < args.size(); ++i) write_message(args[i], writer, buffers);
        writer.EndArray();
        header.push_back('0' + frame_message);
        append_header(header, buffers.empty() ? type_event : type_binary_event, nsp, id, buffers.size(), json);
    }

    bool packet::accept(string& out, vector<shared_ptr<const string>>& buffers)
    {
        out.push_back(static_cast<char>('0' + _frame));
        if (_frame != frame_message) return false;
        alignas(16) unsigned char storage[1024];
        scratch_pool pool(storage, sizeof(storage), 1024);
        scratch_buffer json(&pool);
        if (_message)
        {
            packet_writer writer(json, &pool, 8);
            write_message(_message, writer, buffers);
        }
        _type &= ~type_undetermined;
        if (!buffers.empty())
        {
            if (_type == type_event) _type = type_binary_event;
            else if (_type == type_ack) _type = type_binary_ack;
        }
        append_header(out, _type, _nsp, _pack_id, buffers.size(), json);
        return !buffers.empty();
    }

    packet::frame_type packet::get_frame() const
    {
        return _frame;
    }

    packet::type packet::get_type() const
    {
        assert((_type & type_undetermined) == 0);
        return (type)_type;
    }

    string const& packet::get_nsp() const
    {
        return _nsp;
    }

    message::ptr const& packet::get_message() const
    {
        return _message;
    }

    int packet::get_pack_id() const
    {
        return _pack_id;
    }


    void packet_manager::set_decode_callback(function<void(packet const&)> const& decode_callback)
    {
        m_decode_callback = decode_callback;
    }

    void packet_manager::reset()
    {
        m_partial_packet.reset();
        m_last_binary = {};
        m_partial_bytes = 0;
    }

    bool packet_manager::put_payload(string&& payload, bool binary)
    {
        // Engine.IO on WebSocket uses the opcode. Every byte value, including
        // ASCII '4', and a zero-length message are legitimate attachments.
        if (binary)
        {
            constexpr size_t MaxAssemblyBytes = 32000000;
            if (!incomplete() || m_partial_bytes > MaxAssemblyBytes ||
                payload.size() > MaxAssemblyBytes - m_partial_bytes) return false;
            m_partial_bytes += payload.size();
            m_partial_packet->append_buffer(std::move(payload), m_last_binary);
            if (!m_partial_packet->incomplete())
            {
                // Clear the assembly before calling user code, which may disconnect.
                packet ready = std::move(*m_partial_packet);
                m_partial_packet.reset();
                if (!ready.get_message()) return false;
                if (m_decode_callback) m_decode_callback(ready);
            }
            return true;
        }

        packet incoming;
        if (!incoming.parse(payload, m_last_binary)) return false;
        // Ignore an empty EVENT/ACK without consuming an outstanding callback.
        // An ACK carrying [] is valid and still reaches the socket.
        if (incoming.get_frame() == packet::frame_message &&
            (incoming.get_type() == packet::type_ack || incoming.get_type() == packet::type_event) &&
            !incoming.single_event_name() &&
            (!incoming.get_message() || incoming.get_message()->get_flag() != message::flag_array))
            return true;
        // Engine.IO controls (especially PING) may arrive between attachments.
        if (incomplete() && incoming.get_frame() == packet::frame_message) return false;
        if (incoming.incomplete())
        {
            m_partial_bytes = payload.size();
            m_partial_packet.emplace(std::move(incoming));
        }
        else if (m_decode_callback)
        {
            m_decode_callback(incoming);
        }
        return true;
    }
}
