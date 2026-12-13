// Copyright 2026-current Getnamo. All Rights Reserved

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "SocketIONative.h"
#include "WebSocketTestServer.h"
#include "WebSocketTestUtils.h"
#include <atomic>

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

#endif
