// Copyright 2026-current Getnamo. All Rights Reserved

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "SocketIONative.h"
#include "SocketIOFunctionLibrary.h"
#include "SIOMessageConvert.h"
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOJoinWhileOpeningTest, "SocketIOClient.JoinWhileOpening",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOJoinWhileOpeningTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	int32 Wrong = 0;
	for (int32 Round = 0; Round < 200; ++Round)
	{
		std::atomic<int> Joins{0};
		sio::client Client(false, false);
		Client.set_path("bindings");
		Client.set_reconnect_attempts(0);
		auto Room = Client.socket_shared("/room");
		Room->on("ready", [&](sio::event&) { ++Joins; });
		Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
		// Join in the moment the network thread sends the namespace's CONNECT too
		const double End = FPlatformTime::Seconds() + 5.0;
		while (!Client.opened() && FPlatformTime::Seconds() < End) {}
		Room->connect();
		WebSocketTest::WaitFor([&]() { return Joins > 0; });
		// The server would answer a second CONNECT right behind the first
		FPlatformProcess::Sleep(0.002f);
		Wrong += Joins != 1;
		Client.sync_close();
	}
	TestEqual(TEXT("Rounds without exactly one CONNECT"), Wrong, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIODestroyWhileJoiningTest, "SocketIOClient.DestroyWhileJoining",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIODestroyWhileJoiningTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	for (int32 Round = 0; Round < 1000; ++Round)
	{
		std::atomic<bool> Open{false};
		sio::client Client(false, false);
		Client.set_path("bindings");
		Client.set_reconnect_attempts(0);
		Client.set_socket_open_listener([&](const std::string&) { Open = true; });
		Client.socket_shared("/room");
		Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
		const double End = FPlatformTime::Seconds() + 5.0;
		while (!Open && FPlatformTime::Seconds() < End) {}
		if (!TestTrue(TEXT("Connected"), Open.load())) return false;
		// The answer for the second one is a few microseconds behind the first
		const double DestroyAt = FPlatformTime::Seconds() + FMath::FRandRange(0.0, 0.000003);
		while (FPlatformTime::Seconds() < DestroyAt) {}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOBinaryDeliveryTest, "SocketIOClient.BinaryDelivery",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOBinaryDeliveryTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	TArray<TArray<uint8>> Expected;
	// Cross both WebSocket length boundaries and the frame retention limit.
	// Vary the bytes on every reuse, including a full burst of 1 KiB events.
	const int32 Sizes[] = {65537, 0, 32, 1, 262145, 0, 1024, 65536, 65535};
	const int32 Repeated[] = {125, 126, 127, 2047, 2048, 2049, 0, 32};
	for (int32 Index = 0; Index < 512; ++Index)
	{
		const int32 Size = Index < UE_ARRAY_COUNT(Sizes) ? Sizes[Index] :
			(Index < 256 ? 1024 : Repeated[Index % UE_ARRAY_COUNT(Repeated)]);
		auto& Bytes = Expected.AddDefaulted_GetRef();
		Bytes.SetNumUninitialized(Size);
		for (int32 I = 0; I < Size; ++I) Bytes[I] = uint8(I + Size + Index + 19);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOBinaryBatchTest, "SocketIOClient.BinaryBatch",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOBinaryBatchTest::RunTest(const FString& Parameters)
{
	TArray<FSIOBinaryRecord> Source, Decoded;
	Source.AddDefaulted(3);
	Source[0].Bytes = {0, 52, 255};
	Source[2].Bytes = {7};
	TArray<uint8> Encoded;
	TestTrue(TEXT("Pack"), USocketIOFunctionLibrary::PackBinaryBatch(Source, Encoded));
	const TArray<uint8> Wire = {'S','I','B','1', 3,0,0,0, 3,0,0,0, 0,52,255, 0,0,0,0, 1,0,0,0, 7};
	TestTrue(TEXT("Little-endian format"), Encoded == Wire);
	TestTrue(TEXT("Unpack"), USocketIOFunctionLibrary::UnpackBinaryBatch(Wire, Decoded));
	TestTrue(TEXT("Ordered, including empty"), Decoded.Num() == 3 && Decoded[0].Bytes == Source[0].Bytes &&
		Decoded[1].Bytes.IsEmpty() && Decoded[2].Bytes == Source[2].Bytes);

	int32 Visits = 0;
	auto Reject = [&](TConstArrayView<uint8> Invalid)
	{
		TestFalse(TEXT("Invalid batch rejected"), FSIOBinaryBatch::Decode(Invalid,
			[&](FSIOBinaryBatch::FRecords) { ++Visits; }));
	};
	for (int32 I = 0; I < Wire.Num(); ++I) Reject(MakeArrayView(Wire).Left(I));
	for (int32 Index : {3, 7, 11, 22})
	{
		auto Invalid = Wire;
		Invalid[Index] = 255;
		Reject(Invalid);
	}
	auto Extra = Wire;
	Extra.Add(0);
	Reject(Extra);
	TestFalse(TEXT("No partial Blueprint output"), USocketIOFunctionLibrary::UnpackBinaryBatch(Extra, Decoded));
	TestTrue(TEXT("Failed decode clears output"), Decoded.IsEmpty());
	TestEqual(TEXT("No callback with partial records"), Visits, 0);

	TArray<FSIOBinaryRecord> Boundary;
	TestFalse(TEXT("Empty batch"), USocketIOFunctionLibrary::PackBinaryBatch(Boundary, Encoded));
	Boundary.AddDefaulted(FSIOBinaryBatch::MaxRecords);
	TestTrue(TEXT("Count limit"), USocketIOFunctionLibrary::PackBinaryBatch(Boundary, Encoded));
	Boundary.AddDefaulted();
	TestFalse(TEXT("Too many records"), USocketIOFunctionLibrary::PackBinaryBatch(Boundary, Encoded));
	Boundary.SetNum(1);
	Boundary[0].Bytes.SetNumZeroed(FSIOBinaryBatch::MaxBytes - 12);
	TestTrue(TEXT("Size limit"), USocketIOFunctionLibrary::PackBinaryBatch(Boundary, Encoded));
	TestTrue(TEXT("Decode at limit"), USocketIOFunctionLibrary::UnpackBinaryBatch(Encoded, Decoded));
	Encoded.Add(0);
	Reject(Encoded);
	Boundary[0].Bytes.Add(0);
	TestFalse(TEXT("Too large"), USocketIOFunctionLibrary::PackBinaryBatch(Boundary, Encoded));

	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	for (bool GameThread : {false, true})
	{
		std::atomic<int> Got{0}, Errors{0};
		auto Native = MakeShared<FSocketIONative>();
		Native->ClearAllCallbacks();
		Native->MaxReconnectionAttempts = 0;
		Native->URLParams.Path = TEXT("bindings");
		Native->OnBinaryBatch(TEXT("updates"), [&](const FString& Name, FSIOBinaryBatch::FRecords Views)
		{
			if (IsInGameThread() != GameThread || Name != TEXT("updates") || Views.Num() != 3 ||
				Views[0].Num() != 3 || Views[0][1] != 52 || !Views[1].IsEmpty() ||
				Views[2].Num() != 1 || Views[2][0] != 7) ++Errors;
			++Got;
		}, TEXT("/room"), GameThread ? USE_GAME_THREAD : USE_NETWORK_THREAD);
		TArray<TConstArrayView<uint8>> Items;
		for (const auto& Record : Source) Items.Emplace(Record.Bytes);
		Native->Emit(TEXT("updates"), Extra, nullptr, TEXT("/room"));
		TestTrue(TEXT("Submit offline"), Native->EmitBinaryBatch(TEXT("updates"), Items, TEXT("/room")));
		Native->Connect(Server.GetUrl());
		TestTrue(TEXT("First valid echo"), WebSocketTest::WaitFor([&] { return Got == 1; }, 5.f, true));
		TestTrue(TEXT("Submit connected"), Native->EmitBinaryBatch(TEXT("updates"), Items, TEXT("/room")));
		TestTrue(TEXT("Second valid echo"), WebSocketTest::WaitFor([&] { return Got == 2; }, 5.f, true));
		Native->SyncShutdown();
		WebSocketTest::Settle(0.05f, true);
		TestEqual(TEXT("Only valid batches delivered"), Got.load(), 2);
		TestEqual(TEXT("Callback thread and bytes"), Errors.load(), 0);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOEventEncodingTest, "SocketIOClient.EventEncoding",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOEventEncodingTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	std::atomic<bool> Ready{false}, Ack{false}, Multi{false};
	std::atomic<int> Binary{0}, Errors{0};
	const std::string Name = "quote\"\\\n";
	const std::string Text = std::string("a\0b", 3) + "\"\\\n\xf0\x9f\x8c\x8d" + std::string(4096, 'z');
	TestTrue(TEXT("Unreal UTF-8 conversion preserves embedded nulls and Unicode"),
		USIOMessageConvert::StdString(USIOMessageConvert::FStringFromStd(Text)) == Text);
	auto Fields = sio::object_message::create();
	Fields->get_map()[Name] = sio::string_message::create(Text);
	Fields->get_map()[""] = sio::string_message::create(std::string());
	auto RoundTrip = USIOMessageConvert::ToSIOMessage(USIOMessageConvert::ToJsonValue(Fields));
	const auto& Map = RoundTrip->get_map();
	TestTrue(TEXT("Unreal JSON preserves field names and values"), Map.count("") && Map.count(Name) &&
		Map.at(Name)->get_flag() == sio::message::flag_string && Map.at(Name)->get_string() == Text);
	const std::string LongName(129, 'n');
	const std::string Values[] = {Text, "", Text, "long"};
	sio::client Client(false, false);
	Client.set_path("bindings");
	Client.set_reconnect_attempts(0);
	auto Socket = Client.socket_shared("/room");
	Socket->on("ready", [&](sio::event&) { Ready = true; });
	auto CheckBinary = [&](sio::event& E)
	{
		const int Index = Binary.load();
		const auto& Value = E.get_message();
		if (Index >= 4 || E.get_name() != (Index == 3 ? LongName : "bytes") || !Value ||
			Value->get_flag() != sio::message::flag_binary || *Value->get_binary() != Values[Index]) ++Errors;
		++Binary;
	};
	Socket->on("bytes", CheckBinary);
	Socket->on(LongName, CheckBinary);
	Socket->on(Name, [&](sio::event& E)
	{
		const auto& Value = E.get_message();
		if (!E.need_ack() || !Value || Value->get_flag() != sio::message::flag_string ||
			Value->get_string() != Text) ++Errors;
		E.put_ack_message(std::string("ok"));
	});
	Socket->on("multi", [&](sio::event& E)
	{
		const auto& Args = E.get_messages();
		if (Args.size() != 2 || Args[0]->get_flag() != sio::message::flag_null ||
			Args[1]->get_flag() != sio::message::flag_object || Args[1]->get_map().size() != 128 ||
			!Args[1]->get_map().count("127") || Args[1]->get_map().at("127")->get_flag() != sio::message::flag_integer ||
			Args[1]->get_map().at("127")->get_int() != 127) ++Errors;
		Multi = true;
	});
	Socket->emit_binary("bytes", std::string(Text));
	Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
	if (TestTrue(TEXT("Namespace accepted"), WebSocketTest::WaitFor([&] { return Ready.load(); })))
	{
		Socket->emit_binary("bytes", {});
		Socket->emit("bytes", std::make_shared<std::string>(Text));
		Socket->emit_binary(LongName, "long");
		Socket->emit(Name, Text, [&](const sio::message::list& Reply)
		{
			if (Reply.size() != 1 || Reply[0]->get_flag() != sio::message::flag_string ||
				Reply[0]->get_string() != "ok") ++Errors;
			Ack = true;
		});
		auto Object = sio::object_message::create();
		for (int I = 0; I < 128; ++I) Object->get_map()[std::to_string(I)] = sio::int_message::create(I);
		sio::message::list Args(sio::null_message::create());
		Args.push(Object);
		Socket->emit("multi", Args);
		Object->get_map().clear();
		TestTrue(TEXT("Offline, owned, shared, ACK and multi-argument echoes"),
			WebSocketTest::WaitFor([&] { return Binary == 4 && Ack && Multi; }));
	}
	Client.sync_close();
	TestEqual(TEXT("All payloads and event names preserved"), Errors.load(), 0);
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
	std::atomic<int> After{0};
	constexpr size_t Chunk = 128 * 1024;
	Socket->on("after", [&](sio::event& E)
	{
		const auto& Value = E.get_message();
		if (Replies != 1 || !Value || Value->get_flag() != sio::message::flag_binary ||
			*Value->get_binary() != std::string(Chunk, char(After.load()))) ++Errors;
		++After;
	});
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
		for (int I = 0; I < 8; ++I) Socket->emit_binary("after", std::string(Chunk, char(I)));
		WebSocketTest::Settle(0.05f, false);
		const auto Stalled = Socket->get_queue_stats();
		TestTrue(TEXT("Later events remain queued while bulk write is stalled"),
			Stalled.queued_events == 8 && Stalled.queued_bytes >= 8 * Chunk && Stalled.writing_bytes >= Size);
		TestTrue(TEXT("Credit returns after resume"), WebSocketTest::WaitFor([&]
		{
			const auto Stats = Socket->get_queue_stats();
			return Replies == 1 && After == 8 && !Stats.queued_events && !Stats.writing_bytes;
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
