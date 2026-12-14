/*
 * Copyright (c) 2015, Peter Thorson. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of the WebSocket++ Project nor the
 *       names of its contributors may be used to endorse or promote products
 *       derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL PETER THORSON BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 */

#ifndef WEBSOCKETPP_COMMON_ASIO_HPP
#define WEBSOCKETPP_COMMON_ASIO_HPP

// Standalone-only adaptation of WebSocket++ 0.8.2 common/asio.hpp.
// The plugin's existing Asio fork deliberately avoids the global asio namespace.
// Keep this private include ahead of the upstream headers in all three modules.
#if !defined(ASIO_STANDALONE) || !defined(_WEBSOCKETPP_CPP11_STL_)
#error SocketIOClient requires standalone Asio and the C++ standard library
#endif

#include <asio.hpp>
#include <asio/steady_timer.hpp>
#include <websocketpp/common/chrono.hpp>
#include <websocketpp/version.hpp>

static_assert(websocketpp::major_version == 0 && websocketpp::minor_version == 8 &&
    websocketpp::patch_version == 2, "Review the standalone Asio adapter when upgrading WebSocket++");

namespace websocketpp { namespace lib { namespace asio {
    using namespace ::asio_sockio;
    using std::errc;

    template <typename T>
    bool is_neg(T duration) { return duration.count() < 0; }

    inline lib::chrono::milliseconds milliseconds(long duration)
    {
        return lib::chrono::milliseconds(duration);
    }
}}}

#endif
