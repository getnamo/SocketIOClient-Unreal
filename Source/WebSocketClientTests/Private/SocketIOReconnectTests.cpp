// Copyright 2026-current Getnamo. All Rights Reserved

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "SocketIONative.h"
#include "WebSocketTestServer.h"
#include "WebSocketTestUtils.h"
#include <atomic>
#include <thread>

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOHandshakeShutdownTest, "SocketIOClient.HandshakeShutdown",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOHandshakeShutdownTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false)))
	{
		return false;
	}

	std::atomic<bool> Closed{false};
	std::atomic<int> Events{0};
	sio::client Client(false, false);
	Client.set_reconnect_attempts(0);
	Client.set_close_listener([&](const sio::client::close_reason&) { Closed = true; });
	Client.socket_shared()->on("ready", [&](sio::event&) { ++Events; });
	const std::string Url = TCHAR_TO_UTF8(*Server.GetUrl());
	Client.set_path("bad-handshake");
	Client.connect(Url);
	if (!TestTrue(TEXT("Invalid handshake closed"), WebSocketTest::WaitFor([&]() { return Closed.load(); })))
	{
		return false;
	}
	const double Start = FPlatformTime::Seconds();
	Client.sync_close();
	TestTrue(TEXT("No pending CONNECT timer delays shutdown"), FPlatformTime::Seconds() - Start < 1.0);

	Client.set_path("bindings");
	Client.connect(Url);
	TestTrue(TEXT("Retry retains the original binding"), WebSocketTest::WaitFor([&]() { return Events == 1; }));
	Client.sync_close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOReconnectBindingsTest, "SocketIOClient.ReconnectBindings",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOReconnectBindingsTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false)))
	{
		return false;
	}

	int32 Disconnects = 0;
	int32 RootEvents = 0;
	int32 RoomEvents = 0;
	auto Native = MakeShared<FSocketIONative>();
	Native->ClearAllCallbacks();
	Native->VerboseLog = false;
	Native->MaxReconnectionAttempts = 0;
	Native->URLParams.Path = TEXT("bindings");
	Native->OnEvent(TEXT("ready"), [&](const FString&, const TSharedPtr<FJsonValue>&) { ++RootEvents; });
	Native->OnEvent(TEXT("ready"), [&](const FString&, const TSharedPtr<FJsonValue>&) { ++RoomEvents; }, TEXT("/room"));
	Native->OnDisconnectedCallback = [&](ESIOConnectionCloseReason) { ++Disconnects; };

	for (int32 Cycle = 1; Cycle <= 3; ++Cycle)
	{
		Native->Connect(Server.GetUrl());
		if (!TestTrue(TEXT("First event arrives on both namespaces"), WebSocketTest::WaitFor([&]()
		{
			return RootEvents == Cycle && RoomEvents == Cycle;
		}, 5.f, true)))
		{
			break;
		}
		if (Cycle == 1)
		{
			Native->Disconnect();
			if (!TestTrue(TEXT("Async disconnect completed"), WebSocketTest::WaitFor([&]() { return Disconnects == 1; }, 5.f, true)))
			{
				break;
			}
		}
		else
		{
			Native->SyncDisconnect();
		}
	}
	Native->SyncShutdown();
	WebSocketTest::Settle(0.05f, true);
	TestEqual(TEXT("One root event per connection"), RootEvents, 3);
	TestEqual(TEXT("One room event per connection"), RoomEvents, 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOBinaryDeliveryTest, "SocketIOClient.BinaryDelivery",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOBinaryDeliveryTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	TArray<TArray<uint8>> Expected;
	for (int32 Size : {65537, 0, 32, 1, 262145, 0, 1024, 65536})
	{
		auto& Bytes = Expected.AddDefaulted_GetRef();
		Bytes.SetNumUninitialized(Size);
		for (int32 I = 0; I < Size; ++I) Bytes[I] = uint8(I + Size + 19);
	}
	for (bool OnGameThread : {false, true})
	{
		std::atomic<int> Replies{0}, Errors{0};
		std::atomic<bool> Ready{false};
		auto Native = MakeShared<FSocketIONative>();
		Native->ClearAllCallbacks();
		Native->VerboseLog = false;
		Native->MaxReconnectionAttempts = 0;
		Native->URLParams.Path = TEXT("bindings");
		Native->bCallbackOnGameThread = OnGameThread;
		Native->OnEvent(TEXT("ready"), [&](const FString&, const TSharedPtr<FJsonValue>&) { Ready = true; });
		Native->OnRawBinaryEvent(TEXT("stream"), [&](const FString& Name, const TArray<uint8>& Bytes)
		{
			const int Index = Replies.load();
			if (IsInGameThread() != OnGameThread || Name != TEXT("stream") ||
				!Expected.IsValidIndex(Index) || Expected[Index] != Bytes) ++Errors;
			++Replies;
		});
		Native->Connect(Server.GetUrl());
		if (TestTrue(TEXT("Stream ready"), WebSocketTest::WaitFor([&] { return Ready.load(); }, 5.f, true)))
		{
			for (const auto& Bytes : Expected) Native->Emit(TEXT("stream"), Bytes);
			TestTrue(TEXT("All callbacks delivered"), WebSocketTest::WaitFor([&]
			{
				return Replies == Expected.Num();
			}, 5.f, true));
		}
		Native->SyncShutdown();
		WebSocketTest::Settle(0.05f, true);
		TestEqual(TEXT("Correct bytes, order and callback thread"), Errors.load(), 0);
		TestEqual(TEXT("No extra callbacks"), Replies.load(), Expected.Num());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOPingTimeoutTest, "SocketIOClient.HeartbeatTimeout",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOPingTimeoutTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	std::atomic<int> Opens{0}, Drops{0}, Retries{0};
	sio::client Client(false, false);
	Client.set_path("silent");
	Client.set_reconnect_attempts(1);
	Client.set_reconnect_delay(50);
	Client.set_socket_open_listener([&](const std::string&) { ++Opens; });
	Client.set_reconnect_listener([&](unsigned, unsigned) { ++Retries; });
	Client.set_close_listener([&](const auto& Reason) { if (Reason == sio::client::close_reason_drop) ++Drops; });
	// A successful OPEN resets the retry budget. Disable retries on the second attempt.
	Client.set_reconnecting_listener([&]() { Client.set_reconnect_attempts(0); });
	Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
	TestTrue(TEXT("Silent peer expires again after reconnect"), WebSocketTest::WaitFor([&] { return Drops == 1; }, 3.f));
	Client.sync_close();
	TestEqual(TEXT("Two namespace handshakes"), Opens.load(), 2);
	TestEqual(TEXT("One retry"), Retries.load(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOBinaryOrderTest, "SocketIOClient.BinaryAndQueue",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOBinaryOrderTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	std::atomic<int> Received{0}, Errors{0}, Markers{0};
	int Next[2] = {};
	sio::client Client(false, false);
	Client.set_path("bindings");
	Client.set_reconnect_attempts(0);
	auto Socket = Client.socket_shared();
	Socket->on("marker", [&](sio::event&) { ++Markers; });
	Socket->on("pair", [&](sio::event& Event)
	{
		const auto& Args = Event.get_messages();
		if (Args.size() != 3 || !Args[0] || !Args[1] || !Args[2] ||
			Args[0]->get_flag() != sio::message::flag_integer ||
			Args[1]->get_flag() != sio::message::flag_binary ||
			Args[2]->get_flag() != sio::message::flag_binary)
		{
			++Errors;
			return;
		}
		const int64 Id = Args[0]->get_int();
		if (Id < 0 || Id > 511 || Next[Id / 256]++ != Id % 256 ||
			*Args[1]->get_binary() != std::string(1, static_cast<char>(Id & 255)) ||
			!Args[2]->get_binary()->empty()) ++Errors;
		++Received;
	});
	TestFalse(TEXT("TryEmit rejects offline work"), Socket->try_emit("marker", nullptr, 64));
	Socket->emit("marker");
	TestEqual(TEXT("Legacy Emit buffers offline"), int32(Socket->get_queue_stats().offline_events), 1);
	Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
	if (!TestTrue(TEXT("Offline event delivered"), WebSocketTest::WaitFor([&] { return Markers == 1; })))
	{
		Client.sync_close();
		return false;
	}
	TestFalse(TEXT("Insufficient queue budget"), Socket->try_emit("marker", nullptr, 1));
	TestTrue(TEXT("Within budget"), Socket->try_emit("marker", nullptr, 64));
	auto Produce = [Socket](int Offset)
	{
		for (int I = 0; I < 256; ++I)
		{
			sio::message::list Args;
			Args.push(sio::int_message::create(Offset + I));
			Args.push(std::make_shared<std::string>(1, static_cast<char>(I)));
			Args.push(std::make_shared<std::string>());
			Socket->emit("pair", Args);
		}
	};
	std::thread Other(Produce, 256);
	Produce(0);
	Other.join();
	TestTrue(TEXT("All ordered multi-attachment events"), WebSocketTest::WaitFor([&] { return Received == 512; }));
	TestEqual(TEXT("Only accepted markers delivered"), Markers.load(), 2);
	TestEqual(TEXT("No mismatches"), Errors.load(), 0);
	TestEqual(TEXT("Queue drained"), int32(Socket->get_queue_stats().queued_bytes), 0);
	std::atomic<int> Replies{0};
	Socket->emit("ask", std::make_shared<std::string>("4"), [&](const sio::message::list& Args)
	{
		if (Args.size() != 1 || !Args[0] || Args[0]->get_flag() != sio::message::flag_binary ||
			*Args[0]->get_binary() != "4") ++Errors;
		++Replies;
	});
	TestTrue(TEXT("Binary ACK received"), WebSocketTest::WaitFor([&] { return Replies == 1; }));
	TestEqual(TEXT("ACK payload intact"), Errors.load(), 0);
	// Repeated identical headers must bind the current attachment and event name.
	std::atomic<int> Singles{0};
	auto Check = [&](sio::event& E)
	{
		const int I = Singles.load();
		auto Data = E.get_message();
		if (E.get_name() != (I / 64 % 2 ? "second" : "first") ||
			!Data || Data->get_flag() != sio::message::flag_binary ||
			*Data->get_binary() != std::string(1, static_cast<char>(I))) ++Errors;
		++Singles;
	};
	Socket->on("first", Check);
	Socket->on("second", Check);
	for (int I = 0; I < 256; ++I)
		Socket->emit(I / 64 % 2 ? "second" : "first", std::make_shared<std::string>(1, static_cast<char>(I)));
	TestTrue(TEXT("Repeated headers delivered"), WebSocketTest::WaitFor([&] { return Singles == 256; }));
	TestEqual(TEXT("Every attachment and event name intact"), Errors.load(), 0);
	// Rebind from an auxiliary listener while it is running. The second
	// identical header must take the cached path and retain its own data.
	std::atomic<int> Swaps{0};
	sio::message::ptr Retained;
	Socket->on("swap", [&](const std::string& Name, const sio::message::ptr& Data, bool NeedAck, sio::message::list&)
	{
		Retained = Data;
		Socket->off("swap");
		Socket->on("swap", [&](sio::event& E)
		{
			if (E.get_messages().size() != 1 || !E.get_message() ||
				E.get_message()->get_flag() != sio::message::flag_binary ||
				*E.get_message()->get_binary() != "second" || !Retained ||
				Retained->get_flag() != sio::message::flag_binary ||
				*Retained->get_binary() != "first") ++Errors;
			++Swaps;
		});
		if (Name != "swap" || NeedAck) ++Errors;
		++Swaps;
	});
	Socket->emit("swap", std::make_shared<std::string>("first"));
	Socket->emit("swap", std::make_shared<std::string>("second"));
	TestTrue(TEXT("Reentrant listener replacement"), WebSocketTest::WaitFor([&] { return Swaps == 2; }));
	TestEqual(TEXT("Retained binary unchanged"), Errors.load(), 0);
	TestEqual(TEXT("ACK released"), int32(Socket->get_queue_stats().pending_acks), 0);
	Socket->emit("no-reply", nullptr, [](const sio::message::list&) {});
	TestEqual(TEXT("Pending ACK visible"), int32(Socket->get_queue_stats().pending_acks), 1);
	Client.sync_close();
	TestEqual(TEXT("Disconnected ACK released"), int32(Socket->get_queue_stats().pending_acks), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOWriteBudgetTest, "SocketIOClient.WriteBudget",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOWriteBudgetTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	std::atomic<bool> Ready{false};
	std::atomic<int> Replies{0}, Errors{0};
	sio::client Client(false, false);
	Client.set_path("bindings");
	Client.set_reconnect_attempts(0);
	auto Socket = Client.socket_shared();
	Socket->on("ready", [&](sio::event&) { Ready = true; });
	constexpr size_t Size = 8 * 1024 * 1024;
	auto Payload = std::make_shared<std::string>(Size, 'x');
	Socket->on("bulk", [&](sio::event& E)
	{
		auto Value = E.get_message();
		if (!Value || Value->get_flag() != sio::message::flag_binary ||
			*Value->get_binary() != *Payload) ++Errors;
		++Replies;
	});
	Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
	if (TestTrue(TEXT("Peer ready"), WebSocketTest::WaitFor([&] { return Ready.load(); })))
	{
		TestTrue(TEXT("Large send admitted"), Socket->try_emit("bulk", Payload, Size + 1024));
		TestTrue(TEXT("Write in progress after queue drained"), WebSocketTest::WaitFor([&]
		{
			const auto Stats = Socket->get_queue_stats();
			return !Stats.queued_bytes && Stats.writing_bytes >= Size;
		}));
		TestFalse(TEXT("Outstanding write blocks admission"), Socket->try_emit("small", nullptr, 128));
		TestTrue(TEXT("Credit returns after resume"), WebSocketTest::WaitFor([&]
		{
			return Replies == 1 && Socket->get_queue_stats().writing_bytes == 0;
		}, 8.f));
		AddInfo(FString::Printf(TEXT("After resume: %d replies, %llu queued, %llu writing, open=%d"),
			Replies.load(), uint64(Socket->get_queue_stats().queued_bytes),
			uint64(Socket->get_queue_stats().writing_bytes), int(Client.opened())));
		TestTrue(TEXT("Small send admitted again"), Socket->try_emit("small", nullptr, 128));
		TestEqual(TEXT("Large payload preserved"), Errors.load(), 0);
	}
	Client.sync_close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOCallbackOrderTest, "SocketIOClient.GameThreadOrder",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOCallbackOrderTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	int32 Received = 0;
	bool Ordered = true;
	auto Native = MakeShared<FSocketIONative>();
	Native->ClearAllCallbacks();
	Native->MaxReconnectionAttempts = 0;
	Native->URLParams.Path = TEXT("bindings");
	Native->OnEvent(TEXT("seq"), [&](const FString&, const TSharedPtr<FJsonValue>& Value)
	{
		Ordered &= IsInGameThread() && Value->AsNumber() == Received;
		if (++Received == 1) Native->Emit(TEXT("seq"), 256.);
	});
	Native->OnConnectedCallback = [&](const FString&, const FString&)
	{
		for (int32 I = 0; I < 256; ++I) Native->Emit(TEXT("seq"), double(I));
	};
	Native->Connect(Server.GetUrl());
	TestTrue(TEXT("All callbacks including reentrant emit"), WebSocketTest::WaitFor([&] { return Received == 257; }, 5.f, true));
	Native->SyncShutdown();
	WebSocketTest::Settle(0.05f, true);
	TestTrue(TEXT("FIFO on game thread"), Ordered);
	return true;
}

#endif
