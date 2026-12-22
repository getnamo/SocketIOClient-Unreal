// Copyright 2026-current Getnamo. All Rights Reserved

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "SocketIOClient.h"
#include "SocketIOClientComponent.h"
#include "SocketIONative.h"
#include "WebSocketTestIncludes.h"
#include "WebSocketTestServer.h"
#include "WebSocketTestUtils.h"
#include <atomic>
#include <thread>
#include <vector>

namespace SocketIOLinkLoss
{
	using WebSocketTest::WaitFor;

	/** Forwards TCP to the test server, one connection at a time. Can stop delivering without closing, or reset the link. */
	class FRelay
	{
		typedef asio_sockio::ip::tcp FTcp;

	public:
		std::atomic<bool> bStall{false};
		std::atomic<bool> bReset{false};

		explicit FRelay(int32 InServerPort)
			: Acceptor(Io, FTcp::endpoint(asio_sockio::ip::make_address("127.0.0.1"), 0))
			, ServerPort(InServerPort)
		{
			Port = Acceptor.local_endpoint().port();
			Acceptor.non_blocking(true);
			Thread = std::thread([this]() { Run(); });
		}

		~FRelay()
		{
			bStop = true;
			Thread.join();
		}

		FString GetUrl(const TCHAR* Scheme = TEXT("ws")) const
		{
			return FString::Printf(TEXT("%s://127.0.0.1:%d"), Scheme, Port);
		}

	private:
		void Run()
		{
			while (!bStop)
			{
				asio_sockio::error_code Error;
				FTcp::socket Client(Io), Server(Io);
				Acceptor.accept(Client, Error);
				if (Error)
				{
					FPlatformProcess::Sleep(0.001f);
					continue;
				}
				Server.connect(FTcp::endpoint(asio_sockio::ip::make_address("127.0.0.1"), (unsigned short)ServerPort), Error);
				Client.non_blocking(true);
				Server.non_blocking(true);

				bool bOpen = true;
				while (bOpen && !bStop && !bReset)
				{
					const bool bMoved = !bStall && (Forward(Client, Server, bOpen) | Forward(Server, Client, bOpen));
					if (!bMoved)
					{
						FPlatformProcess::Sleep(0.001f);
					}
				}
				Client.set_option(asio_sockio::socket_base::linger(true, 0), Error);
				Client.close(Error);
				Server.close(Error);
				bReset = false;
			}
		}

		bool Forward(FTcp::socket& From, FTcp::socket& To, bool& bOpen)
		{
			asio_sockio::error_code Error;
			const size_t Num = From.read_some(asio_sockio::buffer(Buffer), Error);
			if (Error)
			{
				bOpen &= Error == asio_sockio::error::would_block;
				return false;
			}
			To.non_blocking(false);
			asio_sockio::write(To, asio_sockio::buffer(Buffer.data(), Num), Error);
			To.non_blocking(true);
			bOpen &= !Error;
			return true;
		}

		asio_sockio::io_service Io;
		FTcp::acceptor Acceptor;
		std::vector<char> Buffer = std::vector<char>(65536);
		int32 ServerPort;
		int32 Port = 0;
		std::atomic<bool> bStop{false};
		std::thread Thread;
	};

	/** A native client whose connection stalled, disconnected, with the next Connect waiting for that close */
	static void MakePendingConnect(FAutomationTestBase& Test, FSocketIONative& Native, FRelay& Relay, const FWebSocketTestServer& Server)
	{
		Native.MaxReconnectionAttempts = 0;
		Native.VerboseLog = false;
		Native.URLParams.Path = TEXT("bindings");
		Native.Connect(Relay.GetUrl());
		Test.TestTrue(TEXT("Connected through the relay"), WaitFor([&]() { return Native.bIsConnected; }, 5.f, true));
		Relay.bStall = true;
		Native.Disconnect();
		Native.Connect(Server.GetUrl());
		FPlatformProcess::Sleep(0.2f);
	}
}

using namespace SocketIOLinkLoss;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOConnectedIdsTest, "SocketIOClient.LinkLoss.ConnectedIds",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOConnectedIdsTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	FRelay Relay(Server.GetPort());
	auto Native = MakeShared<FSocketIONative>();
	Native->ClearAllCallbacks();
	Native->VerboseLog = false;
	Native->MaxReconnectionAttempts = 0;
	Native->URLParams.Path = TEXT("bindings");
	FString SocketId, SessionId;
	Native->OnConnectedCallback = [&](const FString& InSocketId, const FString& InSessionId)
	{
		SocketId = InSocketId;
		SessionId = InSessionId;
	};
	// The game thread doesn't run callbacks until the connection has come and gone
	Native->Connect(Relay.GetUrl());
	TestTrue(TEXT("Connected"), WaitFor([&]() { return Native->bIsConnected; }));
	Relay.bReset = true;
	TestTrue(TEXT("Dropped"), WaitFor([&]() { return !Native->bIsConnected; }));
	WebSocketTest::Settle(0.1f, true);
	TestEqual(TEXT("Socket id of the connection that opened"), SocketId, FString(TEXT("socket")));
	TestEqual(TEXT("Session id of the connection that opened"), SessionId, FString(TEXT("engine")));
	Native->SyncShutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOStalledCloseTest, "SocketIOClient.LinkLoss.StalledClose",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOStalledCloseTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		bool bTLS;
		bool bHandshake;	// stall before the WebSocket upgrade
		bool bPendingWrite;
		double Seconds = 0;
		bool bConnected = false;
		bool bFinished = false;
	};
	FCase Cases[] = {
		{ TEXT("idle"), false, false, false },
		{ TEXT("pending write"), false, false, true },
		{ TEXT("handshake"), false, true, false },
		{ TEXT("TLS idle"), true, false, false },
		{ TEXT("TLS pending write"), true, false, true },
	};

	// Each close waits for websocketpp's timeouts, so run them side by side
	std::vector<std::thread> Threads;
	for (FCase& Case : Cases)
	{
		Threads.emplace_back([&Case]()
		{
			FWebSocketTestServer Server;
			Server.Start(Case.bTLS);
			FRelay Relay(Server.GetPort());
			Relay.bStall = Case.bHandshake;
			std::atomic<bool> bOpen{false}, bClosed{false};
			sio::client Client(Case.bTLS, false);
			Client.set_path("bindings");
			Client.set_reconnect_attempts(0);
			Client.set_socket_open_listener([&](const std::string&) { bOpen = true; });
			Client.connect(TCHAR_TO_UTF8(*Relay.GetUrl(Case.bTLS ? TEXT("wss") : TEXT("ws"))));
			Case.bConnected = Case.bHandshake || WaitFor([&]() { return bOpen.load(); });
			FPlatformProcess::Sleep(0.2f);
			Relay.bStall = true;
			if (Case.bPendingWrite)
			{
				Client.socket_shared()->emit("fill", std::make_shared<std::string>(16 * 1024 * 1024, 'x'));
				FPlatformProcess::Sleep(0.2f);
			}
			const double Start = FPlatformTime::Seconds();
			std::thread Closer([&]() { Client.sync_close(); bClosed = true; });
			Case.bFinished = WaitFor([&]() { return bClosed.load(); }, 20.f);
			Case.Seconds = FPlatformTime::Seconds() - Start;
			Relay.bReset = true;
			Closer.join();
		});
	}
	for (std::thread& Thread : Threads) Thread.join();

	for (const FCase& Case : Cases)
	{
		TestTrue(FString::Printf(TEXT("%s: connected"), Case.Name), Case.bConnected);
		TestTrue(FString::Printf(TEXT("%s: close finished without the peer"), Case.Name), Case.bFinished);
		AddInfo(FString::Printf(TEXT("%s: %.1f s"), Case.Name, Case.Seconds));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOStalledHeartbeatTest, "SocketIOClient.LinkLoss.StalledHeartbeat",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOStalledHeartbeatTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(true))) return false;
	FRelay Relay(Server.GetPort());
	std::atomic<bool> bOpen{false}, bClosed{false};
	sio::client Client(true, false);
	Client.set_path("silent");	// a heartbeat every 0.1 s that never comes
	Client.set_reconnect_attempts(0);
	Client.set_socket_open_listener([&](const std::string&) { bOpen = true; });
	Client.set_close_listener([&](const sio::client::close_reason&) { bClosed = true; });
	Client.connect(TCHAR_TO_UTF8(*Relay.GetUrl(TEXT("wss"))));
	if (!TestTrue(TEXT("Connected"), WaitFor([&]() { return bOpen.load(); }))) return false;
	Relay.bStall = true;
	TestTrue(TEXT("Closed without waiting for the peer"), WaitFor([&]() { return bClosed.load(); }, 2.f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOReleasePendingConnectTest, "SocketIOClient.LinkLoss.ReleasePendingConnect",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOReleasePendingConnectTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	FRelay Relay(Server.GetPort());
	TSharedPtr<FSocketIONative> Native = ISocketIOClientModule::Get().NewValidNativePointer(false, false);
	MakePendingConnect(*this, *Native, Relay, Server);

	// The release and the waiting connect both want to join the stalled network thread
	int32 Connects = 0;
	Native->OnConnectedCallback = [&](const FString&, const FString&) { ++Connects; };
	ISocketIOClientModule::Get().ReleaseNativePointer(Native);
	TWeakPtr<FSocketIONative> Weak = Native;
	Native.Reset();
	FPlatformProcess::Sleep(0.2f);
	Relay.bReset = true;
	TestTrue(TEXT("Client destroyed"), WaitFor([&]() { return !Weak.IsValid(); }, 10.f, true));
	TestEqual(TEXT("The release cancels the waiting connect"), Connects, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIODisconnectPendingConnectTest, "SocketIOClient.LinkLoss.DisconnectPendingConnect",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIODisconnectPendingConnectTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	for (const bool bConnectAgain : { false, true })
	{
		FRelay Relay(Server.GetPort());
		auto Native = MakeShared<FSocketIONative>();
		Native->ClearAllCallbacks();
		MakePendingConnect(*this, *Native, Relay, Server);
		Native->Disconnect();
		if (bConnectAgain)
		{
			Native->Connect(Server.GetUrl());
			FPlatformProcess::Sleep(0.1f);
		}
		Relay.bReset = true;
		const bool bConnected = WaitFor([&]() { return Native->bIsConnected; }, bConnectAgain ? 5.f : 1.f, true);
		TestEqual(TEXT("The last call wins"), bConnected, bConnectAgain);
		Native->SyncShutdown();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOReplaceClientTest, "SocketIOClient.LinkLoss.ReplaceNativeClient",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOReplaceClientTest::RunTest(const FString& Parameters)
{
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	for (const bool bPendingConnect : { false, true })
	{
		FRelay Relay(Server.GetPort());
		USocketIOClientComponent* Component = NewObject<USocketIOClientComponent>();
		Component->AddToRoot();
		Component->MaxReconnectionAttempts = 0;
		Component->bVerboseConnectionLog = false;
		Component->StaticInitialization(nullptr, false);
		int32 OldEvents = 0, NewEvents = 0;
		Component->OnNativeEvent(TEXT("ready"), [&](const FString&, const TSharedPtr<FJsonValue>&) { ++OldEvents; });
		Component->ConnectNative(Relay.GetUrl(), TEXT("bindings"));
		TestTrue(TEXT("Connected through the relay"), WaitFor([&]() { return Component->bIsConnected && OldEvents == 1; }, 5.f, true));

		Relay.bStall = true;
		if (bPendingConnect)
		{
			Component->Disconnect();
			Component->ConnectNative(Server.GetUrl(), TEXT("bindings"));
			FPlatformProcess::Sleep(0.2f);
		}
		const double Start = FPlatformTime::Seconds();
		TestTrue(TEXT("Replaced"), Component->ReplaceNativeClient());
		TestFalse(TEXT("Starts disconnected"), Component->bIsConnected);
		Component->OnNativeEvent(TEXT("ready"), [&](const FString&, const TSharedPtr<FJsonValue>&) { ++NewEvents; });
		Component->ConnectNative(Server.GetUrl(), TEXT("bindings"));
		TestTrue(TEXT("Reconnected"), WaitFor([&]() { return Component->bIsConnected && NewEvents == 1; }, 5.f, true));
		TestTrue(TEXT("Did not wait for the stalled close"), FPlatformTime::Seconds() - Start < 2.0);

		Relay.bReset = true;
		WebSocketTest::Settle(1.f, true);
		TestTrue(TEXT("The old close leaves the new connection alone"), Component->bIsConnected);
		TestEqual(TEXT("No events from the old client"), OldEvents, 1);
		TestEqual(TEXT("No repeated events"), NewEvents, 1);
		Component->ReplaceNativeClient();
		Component->RemoveFromRoot();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSocketIOCloseDuringLossTest, "SocketIOClient.LinkLoss.CloseDuringLoss",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSocketIOCloseDuringLossTest::RunTest(const FString& Parameters)
{
	// The race is narrow, so this only samples it: close at varying moments around a reset, then reconnect at once
	FWebSocketTestServer Server;
	if (!TestTrue(TEXT("Server started"), Server.Start(false))) return false;
	int32 Failed = 0;
	for (int32 Round = 0; Round < 100; ++Round)
	{
		FRelay Relay(Server.GetPort());
		std::atomic<int> Opens{0};
		sio::client Client(false, false);
		Client.set_path("bindings");
		Client.set_reconnect_attempts(0);
		Client.set_socket_open_listener([&](const std::string&) { ++Opens; });
		Client.connect(TCHAR_TO_UTF8(*Relay.GetUrl()));
		if (!WaitFor([&]() { return Opens == 1; }))
		{
			++Failed;
			continue;
		}
		Relay.bReset = true;
		const double Until = FPlatformTime::Seconds() + Round * 0.00003;
		while (FPlatformTime::Seconds() < Until) {}
		Client.sync_close();
		Client.connect(TCHAR_TO_UTF8(*Server.GetUrl()));
		Failed += !WaitFor([&]() { return Opens == 2; }, 2.f);
		Client.sync_close();
	}
	TestEqual(TEXT("Every reconnect opened"), Failed, 0);
	return true;
}

#endif
