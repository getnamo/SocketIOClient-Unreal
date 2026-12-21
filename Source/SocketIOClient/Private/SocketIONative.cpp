// Copyright 2018-current Getnamo. All Rights Reserved


#include "SocketIONative.h"
#include "SIOMessageConvert.h"
#include "CULambdaRunnable.h"
#include "SIOJConvert.h"
#include "sio_client.h"
#include "sio_message.h"
#include "sio_socket.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include <deque>

// Serialize events, ACKs and lifecycle notifications through the same FIFO.
// A burst schedules one task at a time. No user code runs under the lock.
struct FSocketIONative::FCallbackQueue : TSharedFromThis<FCallbackQueue>
{
	FCriticalSection Lock;
	std::deque<TFunction<void()>> Pending;
	bool bScheduled = false;

	void Enqueue(TFunction<void()> Callback)
	{
		{
			FScopeLock Guard(&Lock);
			Pending.emplace_back(MoveTemp(Callback));
			if (bScheduled) return;
			bScheduled = true;
		}
		Schedule();
	}

	void Schedule()
	{
		FCULambdaRunnable::RunShortLambdaOnGameThread([Queue = AsShared()] { Queue->Drain(); });
	}

	void Drain()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SocketIO_GameCallbacks);
		TArray<TFunction<void()>, TInlineAllocator<64>> Batch;
		{
			FScopeLock Guard(&Lock);
			while (Batch.Num() < 64 && !Pending.empty())
			{
				Batch.Add(MoveTemp(Pending.front()));
				Pending.pop_front();
			}
		}
		for (auto& Callback : Batch) Callback();
		{
			FScopeLock Guard(&Lock);
			if (Pending.empty())
			{
				bScheduled = false;
				return;
			}
		}
		Schedule();
	}
};

FSocketIONative::FSocketIONative(const bool bForceTLS, const bool bShouldVerifyTLSCertificate)
{
	GameCallbacks = MakeShared<FCallbackQueue>();
	PrivateClient = nullptr;
	SessionId = TEXT("Invalid");
	LastSessionId = TEXT("None");
	bIsConnected = false;
	MaxReconnectionAttempts = UnlimitedReconnectionAttempts;
	ReconnectionDelay = 5000;
	bCallbackOnGameThread = true;
	bUnbindEventsOnDisconnect = false;
	bForceTLSUse = bForceTLS;
	InitPrivateClient(bForceTLS, bShouldVerifyTLSCertificate);

	ClearAllCallbacks();
}


void FSocketIONative::InitPrivateClient(const bool bShouldUseTlsLibraries /*= false*/, const bool bShouldVerifyTLSCertificate /*= false*/)
{
	bIsSetupForTLS = bShouldUseTlsLibraries;
	bUsingTLSCertVerification = bShouldVerifyTLSCertificate;
	PrivateClient = MakeShareable(new sio::client(bShouldUseTlsLibraries, bUsingTLSCertVerification));

	//Asked on every namespace connect, so automatic reconnections send the latest auth.
	//A custom provider is copied out and called outside the lock.
	PrivateClient->set_auth_provider([this]
	{
		TFunction<TSharedPtr<FJsonObject>()> Provider;
		{
			FScopeLock Lock(&AuthLock);
			if (!AuthProvider)
			{
				return LatestAuth;
			}
			Provider = AuthProvider;
		}
		const TSharedPtr<FJsonObject> Auth = Provider();
		return Auth.IsValid() ? USIOMessageConvert::ToSIOMessage(MakeShared<FJsonValueObject>(Auth)) : sio::message::ptr();
	});

	//Asked before every connection attempt dials, so automatic reconnections send the latest query
	PrivateClient->set_query_provider([this]
	{
		FScopeLock Lock(&QueryLock);
		return LatestQuery;
	});
}

void FSocketIONative::Connect(const FSIOConnectParams& InConnectParams)
{
	//Special case: reconnect on current settings if address is empty
	if (!InConnectParams.AddressAndPort.IsEmpty())
	{
		URLParams = InConnectParams;
	}

	SyncPrivateClientToTLSMode(URLParams.AddressAndPort);

	//Fill std types before going to background thread.

	std::string StdAddressString = USIOMessageConvert::StdString(URLParams.AddressAndPort);
	std::string StdPathString = USIOMessageConvert::StdString(URLParams.Path);
	std::map<std::string, std::string> QueryMap = {};
	std::map<std::string, std::string> HeadersMap = {};
	sio::message::ptr AuthMessage = USIOMessageConvert::ToSIOAuthMessage(URLParams.AuthToken, URLParams.ExtraAuth);

	QueryMap = USIOMessageConvert::FStringMapToStdStringMap(URLParams.Query);
	HeadersMap = USIOMessageConvert::FStringMapToStdStringMap(URLParams.Headers);

	uint32 AuthVersionAtConnect;
	{
		FScopeLock Lock(&AuthLock);
		AuthVersionAtConnect = AuthVersion;
	}

	uint32 QueryVersionAtConnect;
	{
		FScopeLock Lock(&QueryLock);
		QueryVersionAtConnect = QueryVersion;
	}

	//Connect to the server on a background thread so it never blocks. Weak self: we may be released before this runs
	TWeakPtr<FSocketIONative> WeakSelf = AsShared();
	FCULambdaRunnable::RunLambdaOnBackGroundThread([WeakSelf, StdAddressString, StdPathString, QueryMap, HeadersMap, AuthMessage, AuthVersionAtConnect, QueryVersionAtConnect]
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid() || !Self->PrivateClient.IsValid())
		{
			return;
		}

		Self->PrivateClient->set_reconnect_attempts(Self->MaxReconnectionAttempts);
		Self->PrivateClient->set_reconnect_delay(Self->ReconnectionDelay);
		Self->PrivateClient->set_path(StdPathString);

		//Only a connect that goes ahead replaces the auth, and a SetAuth made after this Connect() was queued stays
		auto UpdateLatestAuth = [&Self, &AuthMessage, AuthVersionAtConnect]
		{
			FScopeLock Lock(&Self->AuthLock);
			if (Self->AuthVersion == AuthVersionAtConnect)
			{
				Self->LatestAuth = AuthMessage;
			}
		};

		//Same for the query, and a SetQuery made after this Connect() was queued stays
		auto UpdateLatestQuery = [&Self, &QueryMap, QueryVersionAtConnect]
		{
			FScopeLock Lock(&Self->QueryLock);
			if (Self->QueryVersion == QueryVersionAtConnect)
			{
				Self->LatestQuery = QueryMap;
			}
		};

		//close and reconnect if different url
		if(Self->PrivateClient->opened())
		{
			if (Self->PrivateClient->get_url() != StdAddressString)
			{
				//sync close to re-open
				Self->PrivateClient->sync_close();
			}
			else if (!Self->bIsConnected)
			{
				//transport is up but the default namespace isn't, e.g. the server rejected its auth. Retry it.
				UE_LOG(SocketIO, Log, TEXT("SocketIO retrying namespace connect to %s"), UTF8_TO_TCHAR(StdAddressString.c_str()));
				UpdateLatestAuth();
				UpdateLatestQuery();
				Self->PrivateClient->socket_shared("/")->connect();
				return;
			}
			else
			{
				//we're already connected to the correct endpoint, ignore request
				UE_LOG(SocketIO, Warning, TEXT("Attempted to connect to %s when we're already connected. Request ignored."), UTF8_TO_TCHAR(StdAddressString.c_str()));
				return;
			}
		}

		UpdateLatestAuth();
		UpdateLatestQuery();
		Self->PrivateClient->connect(StdAddressString, QueryMap, HeadersMap, AuthMessage);
	});
}

void FSocketIONative::Connect(const FString& InAddressAndPort)
{
	if (!InAddressAndPort.IsEmpty())
	{
		URLParams.AddressAndPort = InAddressAndPort;
	}

	Connect(URLParams);
}

void FSocketIONative::SetAuth(const FString& InAuthToken, const TMap<FString, FString>& InExtraAuth /*= TMap<FString, FString>()*/)
{
	URLParams.AuthToken = InAuthToken;
	URLParams.ExtraAuth = InExtraAuth;

	sio::message::ptr AuthMessage = USIOMessageConvert::ToSIOAuthMessage(InAuthToken, InExtraAuth);
	FScopeLock Lock(&AuthLock);
	LatestAuth = MoveTemp(AuthMessage);
	++AuthVersion;
}

void FSocketIONative::SetAuthProvider(TFunction<TSharedPtr<FJsonObject>()> Provider)
{
	FScopeLock Lock(&AuthLock);
	AuthProvider = MoveTemp(Provider);
}

void FSocketIONative::SetQuery(const TMap<FString, FString>& InQuery)
{
	URLParams.Query = InQuery;

	std::map<std::string, std::string> Query = USIOMessageConvert::FStringMapToStdStringMap(InQuery);
	FScopeLock Lock(&QueryLock);
	LatestQuery = MoveTemp(Query);
	++QueryVersion;
}

void FSocketIONative::JoinNamespace(const FString& Namespace)
{
	//just referencing the namespace will join it, connect() retries it if it was rejected
	PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->connect();
}

void FSocketIONative::LeaveNamespace(const FString& Namespace)
{
	PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->close();
}

void FSocketIONative::Disconnect()
{
	// OnDisconnectedCallback is fired asynchronously by the close_listener registered in
	// SetupInternalCallbacks, after PrivateClient->close() completes. Firing it
	// synchronously here would run while opened() is still true, so any handler that
	// tries to reconnect would be rejected by Connect()'s !opened() guard.
	bIsConnected = false;

	if (bUnbindEventsOnDisconnect)
	{
		ClearAllCallbacks();
	}
	else
	{
		FScopeLock Lock(&EventLock);
		bRebindOnOpen = true;
	}
	PrivateClient->close();
}

void FSocketIONative::SyncDisconnect()
{
	//Ensure disconnected callback is called first because we 
	//clear all callbacks for stability.
	if (OnDisconnectedCallback)
	{
		OnDisconnectedCallback(ESIOConnectionCloseReason::CLOSE_REASON_NORMAL);
	}
	bIsConnected = false;

	if (bUnbindEventsOnDisconnect)
	{
		ClearAllCallbacks();
	}
	else
	{
		FScopeLock Lock(&EventLock);
		bRebindOnOpen = true;
	}
	PrivateClient->sync_close();
}

void FSocketIONative::SyncShutdown()
{
	bIsConnected = false;

	if (PrivateClient.IsValid())
	{
		PrivateClient->sync_close();
	}
}

void FSocketIONative::ClearAllCallbacks()
{
	PrivateClient->clear_socket_listeners();
	SetupInternalCallbacks();					//if clear socket listeners cleared our internal callbacks. reset them
	{
		FScopeLock Lock(&EventLock);
		EventFunctionMap.Empty();
		NamespaceEventMaps.Empty();
		bRebindOnOpen = false;
	}

	OnConnectedCallback = nullptr;
	OnDisconnectedCallback = nullptr;
	OnNamespaceConnectedCallback = nullptr;
	OnNamespaceDisconnectedCallback = nullptr;
	OnReconnectionCallback = nullptr;
	OnFailCallback = nullptr;
	OnErrorCallback = nullptr;
}

void FSocketIONative::Emit(const FString& EventName, const TSharedPtr<FJsonValue>& Message /*= nullptr*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitMessage(EventName, USIOMessageConvert::ToSIOMessage(Message), MoveTemp(CallbackFunction), Namespace);
}

void FSocketIONative::EmitMessage(const FString& EventName, const sio::message::ptr& Message,
	TFunction<void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction, const FString& Namespace)
{
	TFunction<void(const sio::message::list&)> RawCallback = nullptr;

	//Only bind the raw callback if we pass in a callback ourselves;
	if (CallbackFunction)
	{
		RawCallback = [CallbackFunction](const sio::message::list& MessageList)
		{
			TArray<TSharedPtr<FJsonValue>> ValueArray;
			ValueArray.Reserve(MessageList.size());

			for (uint32 i = 0; i < MessageList.size(); i++)
			{
				auto ItemMessagePtr = MessageList[i];
				ValueArray.Add(USIOMessageConvert::ToJsonValue(ItemMessagePtr));
			}
			if (CallbackFunction)
			{
				CallbackFunction(ValueArray);
			}
		};
	}

	EmitRaw(
		EventName,
		Message,
		MoveTemp(RawCallback),
		Namespace);
}

void FSocketIONative::Emit(const FString& EventName, const TSharedPtr<FJsonObject>& ObjectMessage /*= nullptr*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	Emit(EventName, MakeShareable(new FJsonValueObject(ObjectMessage)), CallbackFunction, Namespace);
}

void FSocketIONative::Emit(const FString& EventName, const FString& StringMessage /*= FString()*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitMessage(EventName, sio::string_message::create(USIOMessageConvert::StdString(StringMessage)), MoveTemp(CallbackFunction), Namespace);
}

void FSocketIONative::Emit(const FString& EventName, double NumberMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitMessage(EventName, sio::double_message::create(NumberMessage), MoveTemp(CallbackFunction), Namespace);
}

void FSocketIONative::Emit(const FString& EventName, bool BooleanMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitMessage(EventName, sio::bool_message::create(BooleanMessage), MoveTemp(CallbackFunction), Namespace);
}

void FSocketIONative::Emit(const FString& EventName, const TArray<uint8>& BinaryMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	std::string Bytes;
	if (BinaryMessage.Num()) Bytes.assign(reinterpret_cast<const char*>(BinaryMessage.GetData()), BinaryMessage.Num());
	if (!CallbackFunction)
	{
		PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->emit_binary(
			USIOMessageConvert::StdString(EventName), std::move(Bytes));
		return;
	}
	EmitMessage(EventName, sio::binary_message::create(std::make_shared<std::string>(std::move(Bytes))),
		MoveTemp(CallbackFunction), Namespace);
}

void FSocketIONative::Emit(const FString& EventName, const TArray<TSharedPtr<FJsonValue>>& ArrayMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	Emit(EventName, MakeShareable(new FJsonValueArray(ArrayMessage)), CallbackFunction, Namespace);
}

void FSocketIONative::Emit(const FString& EventName, UStruct* Struct, const void* StructPtr, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	Emit(EventName, USIOJConvert::ToJsonObject(Struct, (void*)StructPtr), CallbackFunction, Namespace);
}

void FSocketIONative::Emit(const FString& EventName, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= TEXT("/")*/)
{
	TSharedPtr<FJsonValue> NoneValue;
	Emit(EventName, NoneValue, CallbackFunction, Namespace);
}

void FSocketIONative::Emit(const FString& EventName, const SIO_TEXT_TYPE StringMessage /*= TEXT("")*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= TEXT("/")*/)
{
	Emit(EventName, FString(StringMessage), MoveTemp(CallbackFunction), Namespace);
}

void FSocketIONative::EmitRaw(const FString& EventName, const sio::message::list& MessageList /*= nullptr*/, TFunction<void(const sio::message::list&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	std::function<void(sio::message::list const&)> RawCallback = nullptr;

	//Only have non-null raw callback if we pass in a callback function
	if (CallbackFunction)
	{
		//Weak self: ack arrives on the network thread, we may have been released
		TWeakPtr<FSocketIONative> WeakSelf = AsShared();
		RawCallback = [WeakSelf, CallbackFunction](const sio::message::list& response)
		{
			TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}

			if (CallbackFunction != nullptr)
			{
				//Callback on game thread
				if (Self->bCallbackOnGameThread)
				{
					Self->GameCallbacks->Enqueue([CallbackFunction, response]
					{
						if (CallbackFunction)
						{
							CallbackFunction(response);
						}
					});
				}
				else
				{
					CallbackFunction(response);
				}
			}
		};
	}

	PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->emit(
		USIOMessageConvert::StdString(EventName),
		MessageList,
		RawCallback);
}

bool FSocketIONative::TryEmit(const FString& EventName, const TSharedPtr<FJsonValue>& Message, int64 MaxQueuedBytes, const FString& Namespace)
{
	if (MaxQueuedBytes <= 0 || !PrivateClient->opened()) return false;
	auto Socket = PrivateClient->find_socket(USIOMessageConvert::StdString(Namespace));
	return Socket && Socket->try_emit(
		USIOMessageConvert::StdString(EventName), USIOMessageConvert::ToSIOMessage(Message), static_cast<size_t>(MaxQueuedBytes));
}

sio::socket::queue_stats FSocketIONative::GetQueueStats(const FString& Namespace) const
{
	auto Socket = PrivateClient->find_socket(USIOMessageConvert::StdString(Namespace));
	return Socket ? Socket->get_queue_stats() : sio::socket::queue_stats{};
}

bool FSocketIONative::EmitBinaryBatch(const FString& EventName, FSIOBinaryBatch::FRecords Records,
	const FString& Namespace)
{
	std::string Bytes;
	if (!FSIOBinaryBatch::Encode(Records, Bytes)) return false;
	PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->emit_binary(
		USIOMessageConvert::StdString(EventName), std::move(Bytes));
	return true;
}

void FSocketIONative::OnBinaryBatch(const FString& EventName,
	TFunction<void(const FString&, FSIOBinaryBatch::FRecords)> CallbackFunction,
	const FString& Namespace, ESIOThreadOverrideOption CallbackThread)
{
	if (!CallbackFunction)
	{
		OnRawEvent(EventName, nullptr, Namespace, CallbackThread);
		return;
	}
	OnRawEvent(EventName, [Callback = MoveTemp(CallbackFunction)](const FString& Name, const sio::message::ptr& Value)
	{
		if (!Value || Value->get_flag() != sio::message::flag_binary || !Value->get_binary()) return;
		const auto& Bytes = *Value->get_binary();
		if (Bytes.size() > FSIOBinaryBatch::MaxBytes) return;
		FSIOBinaryBatch::Decode({reinterpret_cast<const uint8*>(Bytes.data()), static_cast<int32>(Bytes.size())},
			[&](FSIOBinaryBatch::FRecords Records) { Callback(Name, Records); });
	}, Namespace, CallbackThread);
}

void FSocketIONative::EmitRawBinary(const FString& EventName, uint8* Data, int32 DataLength, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	if (DataLength < 0 || (!Data && DataLength)) return;
	std::string Bytes;
	if (DataLength) Bytes.assign(reinterpret_cast<const char*>(Data), DataLength);
	PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->emit_binary(
		USIOMessageConvert::StdString(EventName), std::move(Bytes));
}

void FSocketIONative::OnEvent(const FString& EventName, 
	TFunction< void(const FString&, const TSharedPtr<FJsonValue>&)> CallbackFunction, 
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption CallbackThread /*= USE_DEFAULT*/)
{
	FScopeLock Lock(&EventLock);
	FSIOBoundEvent BoundEvent;
	BoundEvent.Function = CallbackFunction;
	BoundEvent.Namespace = Namespace;
	BoundEvent.ThreadOption = CallbackThread;
	EventMapForNamespace(Namespace).Add(EventName, BoundEvent);

	OnRawEvent(EventName, [CallbackFunction](const FString& Event, const sio::message::ptr& RawMessage) {
		CallbackFunction(Event, USIOMessageConvert::ToJsonValue(RawMessage));
	}, Namespace, CallbackThread);
}

void FSocketIONative::OnRawEvent(const FString& EventName, 
	TFunction< void(const FString&, const sio::message::ptr&)> CallbackFunction, 
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption CallbackThread /*= USE_DEFAULT*/)
{
	if (CallbackFunction == nullptr)
	{
		PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->off(USIOMessageConvert::StdString(EventName));
	}
	else
	{
		//determine thread override option
		bool bCallbackThisEventOnGameThread = bCallbackOnGameThread;
		switch (CallbackThread)
		{
		case USE_DEFAULT:
			break;
		case USE_GAME_THREAD:
			bCallbackThisEventOnGameThread = true;
			break;
		case USE_NETWORK_THREAD:
			bCallbackThisEventOnGameThread = false;
			break;
		default:
			break;
		}

		const TFunction< void(const FString&, const sio::message::ptr&)> SafeFunction = CallbackFunction;	//copy the function so it remains in context

		PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->on(
			USIOMessageConvert::StdString(EventName),
			sio::socket::event_listener_aux(
			[SafeFunction, SafeName = EventName, bCallbackThisEventOnGameThread, Queue = GameCallbacks](std::string const& name, sio::message::ptr const& data, bool isAck, sio::message::list &ack_resp)
			{
				if (SafeFunction != nullptr)
				{
					if (bCallbackThisEventOnGameThread)
					{
						Queue->Enqueue([SafeFunction, SafeName, data]
							{
								SafeFunction(SafeName, data);
							});
					}
					else
					{
						SafeFunction(SafeName, data);
					}
				}
			}));
	}
}

void FSocketIONative::OnError(TFunction< void(const FString&)> CallbackFunction,
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption CallbackThread /*= USE_DEFAULT*/)
{
	//Keep track of all the bound native JsonValue functions
	OnErrorCallback = CallbackFunction;

	OnRawError([CallbackFunction, Namespace](const sio::message::ptr& ErrorRaw) {
		//Connect errors arrive as {message: "...", data?: any} (JS err.message/err.data), other errors may be plain strings or arbitrary json
		FString Error;
		if (ErrorRaw && ErrorRaw->get_flag() == sio::message::flag_string)
		{
			Error = USIOMessageConvert::FStringFromStd(ErrorRaw->get_string());
		}
		else if (ErrorRaw && ErrorRaw->get_flag() == sio::message::flag_object && ErrorRaw->get_map().count("message") &&
			ErrorRaw->get_map().at("message")->get_flag() == sio::message::flag_string)
		{
			const auto& ErrorMap = ErrorRaw->get_map();
			Error = USIOMessageConvert::FStringFromStd(ErrorMap.at("message")->get_string());

			auto DataIt = ErrorMap.find("data");
			if (DataIt != ErrorMap.end() && DataIt->second && DataIt->second->get_flag() != sio::message::flag_null)
			{
				Error += FString::Printf(TEXT(" (data: %s)"), *USIOJConvert::ToJsonString(USIOMessageConvert::ToJsonValue(DataIt->second)));
			}
		}
		else
		{
			Error = USIOJConvert::ToJsonString(USIOMessageConvert::ToJsonValue(ErrorRaw));
		}
		UE_LOG(SocketIO, Warning, TEXT("SocketIO error on namespace %s: %s"), *Namespace, *Error);
		CallbackFunction(Error);
		}, Namespace, CallbackThread);
}

void FSocketIONative::OnRawError(TFunction< void(const sio::message::ptr&)> CallbackFunction,
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption CallbackThread /*= USE_DEFAULT*/)
{
	if (CallbackFunction == nullptr)
	{
		PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->off_error();
	}
	else
	{
		//determine thread override option
		bool bCallbackThisEventOnGameThread = bCallbackOnGameThread;
		switch (CallbackThread)
		{
		case USE_DEFAULT:
			break;
		case USE_GAME_THREAD:
			bCallbackThisEventOnGameThread = true;
			break;
		case USE_NETWORK_THREAD:
			bCallbackThisEventOnGameThread = false;
			break;
		default:
			break;
		}

		const TFunction< void(const sio::message::ptr&)> SafeFunction = CallbackFunction;	//copy the function so it remains in context

		PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->on_error(
			sio::socket::error_listener(
				[SafeFunction, bCallbackThisEventOnGameThread, Queue = GameCallbacks](sio::message::ptr const& error)
				{
					if (SafeFunction != nullptr)
					{
						if (bCallbackThisEventOnGameThread)
						{
							Queue->Enqueue([SafeFunction, error]
								{
									SafeFunction(error);
								});
						}
						else
						{
							SafeFunction(error);
						}
					}
				}));
	}
}

void FSocketIONative::OnRawBinaryEvent(const FString& EventName, TFunction< void(const FString&, const TArray<uint8>&)> CallbackFunction, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	const TFunction< void(const FString&, const TArray<uint8>&)> SafeFunction = CallbackFunction;	//copy the function so it remains in context

	//Weak self: listener runs on the network thread, we may have been released
	TWeakPtr<FSocketIONative> WeakSelf = AsShared();

	PrivateClient->socket_shared(USIOMessageConvert::StdString(Namespace))->on(
		USIOMessageConvert::StdString(EventName),
		sio::socket::event_listener_aux(
			[WeakSelf, SafeFunction, SafeName = EventName, Buffer = TArray<uint8>()]
			(std::string const&, sio::message::ptr const& data, bool, sio::message::list&) mutable
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		//Construct raw buffer
		if (data && data->get_flag() == sio::message::flag_binary)
		{
			// Each binding runs serially on its connection's I/O thread.
			// Only synchronous callbacks borrow storage across deliveries.
			const auto& Bytes = *data->get_binary();
			Buffer.Reset(static_cast<int32>(Bytes.size()));
			Buffer.Append(reinterpret_cast<const uint8*>(Bytes.data()), static_cast<int32>(Bytes.size()));

			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([SafeFunction, SafeName, Buffer = MoveTemp(Buffer)]
				{
					SafeFunction(SafeName, Buffer);
				});
			}
			else
			{
				SafeFunction(SafeName, Buffer);
				if (Buffer.Max() > 256 * 1024) Buffer.Empty();
			}
		}
		else
		{
			UE_LOG(SocketIO, Warning, TEXT("Non-binary message received to binary message lambda, check server message data!"));
		}
	}));
}

void FSocketIONative::UnbindEvent(const FString& EventName, const FString& Namespace /*= TEXT("/")*/)
{
	FScopeLock Lock(&EventLock);
	OnRawEvent(EventName, nullptr, Namespace);
	EventMapForNamespace(Namespace).Remove(EventName);
}

void FSocketIONative::ClearInternalCallbacks()
{
	PrivateClient->clear_socket_listeners();
}

void FSocketIONative::SetupInternalCallbacks()
{
	//Listeners run on the network thread, each pins a weak self before touching members.
	//Not yet owned by a shared ptr during construction; NewValidNativePointer() re-runs this after.
	if (!DoesSharedInstanceExist())
	{
		return;
	}

	TWeakPtr<FSocketIONative> WeakSelf = AsShared();

	PrivateClient->set_open_listener(sio::client::con_listener([WeakSelf]()
	{
		// The old network thread has finished removing its sockets. Restore handlers
		// before this thread can process the first event on the new transport.
		if (TSharedPtr<FSocketIONative> Self = WeakSelf.Pin())
		{
			Self->RebindCurrentEventMap();
		}
	}));

	PrivateClient->set_close_listener(sio::client::close_listener([WeakSelf](sio::client::close_reason const& reason)
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		Self->bIsConnected = false;

		const ESIOConnectionCloseReason DisconnectReason = static_cast<ESIOConnectionCloseReason>(reason);
		//UE 5.8: StaticEnum<>() is deleted for this namespaced UENUM, so map the close
		//reason to a string directly for the diagnostic log below.
		FString DisconnectReasonString = (DisconnectReason == CLOSE_REASON_NORMAL) ? TEXT("CLOSE_REASON_NORMAL") : TEXT("CLOSE_REASON_DROP");
		if (Self->VerboseLog)
		{
			UE_LOG(SocketIO, Log, TEXT("SocketIO Disconnected %s reason: %s"), *Self->SessionId, *DisconnectReasonString);
		}
		Self->LastSessionId = Self->SessionId;
		Self->SessionId = TEXT("Invalid");

		if (Self->OnDisconnectedCallback)
		{
			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([WeakSelf, DisconnectReason]
				{
					if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
					{
						if (HopSelf->OnDisconnectedCallback)
						{
							HopSelf->OnDisconnectedCallback(DisconnectReason);
						}
					}
				});
			}
			else
			{
				Self->OnDisconnectedCallback(DisconnectReason);
			}
		}
	}));

	PrivateClient->set_socket_open_listener(sio::client::socket_listener([WeakSelf](std::string const& nsp)
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		//Special case, we have a latent connection after already having been disconnected
		if (!Self->PrivateClient.IsValid())
		{
			return;
		}
		if (!Self->bIsConnected)
		{
			Self->bIsConnected = true;
			Self->SessionId = USIOMessageConvert::FStringFromStd(Self->PrivateClient->get_sessionid());
			Self->SocketId = USIOMessageConvert::FStringFromStd(Self->PrivateClient->socket_shared(nsp)->get_socket_id());

			if (Self->VerboseLog)
			{
				UE_LOG(SocketIO, Log, TEXT("SocketIO Connected with session: %s"), *Self->SessionId);
			}
			if (Self->OnConnectedCallback)
			{
				if (Self->bCallbackOnGameThread)
				{
					//Captured here, this thread rewrites them on the next close or connect
					Self->GameCallbacks->Enqueue([WeakSelf, ConnectedSocketId = Self->SocketId, ConnectedSessionId = Self->SessionId]
					{
						if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
						{
							if (HopSelf->OnConnectedCallback)
							{
								HopSelf->OnConnectedCallback(ConnectedSocketId, ConnectedSessionId);
							}
						}
					});
				}
				else
				{
					Self->OnConnectedCallback(Self->SocketId, Self->SessionId);
				}
			}
		}

		const FString Namespace = USIOMessageConvert::FStringFromStd(nsp);

		if (Self->VerboseLog)
		{
			UE_LOG(SocketIO, Log, TEXT("SocketIO %s connected to namespace: %s"), *Self->SessionId, *Namespace);
		}
		if (Self->OnNamespaceConnectedCallback)
		{
			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([WeakSelf, Namespace]
				{
					if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
					{
						if (HopSelf->OnNamespaceConnectedCallback)
						{
							HopSelf->OnNamespaceConnectedCallback(Namespace);
						}
					}
				});
			}
			else
			{
				Self->OnNamespaceConnectedCallback(Namespace);
			}
		}
	}));

	PrivateClient->set_socket_close_listener(sio::client::socket_listener([WeakSelf](std::string const& nsp)
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		const FString Namespace = USIOMessageConvert::FStringFromStd(nsp);
		FString NamespaceSession = Self->SessionId;
		if (NamespaceSession.Equals(TEXT("Invalid")))
		{
			NamespaceSession = Self->LastSessionId;
		}
		if (Self->VerboseLog)
		{
			UE_LOG(SocketIO, Log, TEXT("SocketIO %s disconnected from namespace: %s"), *NamespaceSession, *Namespace);
		}
		if (Self->OnNamespaceDisconnectedCallback)
		{
			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([WeakSelf, Namespace]
				{
					if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
					{
						if (HopSelf->OnNamespaceDisconnectedCallback)
						{
							HopSelf->OnNamespaceDisconnectedCallback(Namespace);
						}
					}
				});
			}
			else
			{
				Self->OnNamespaceDisconnectedCallback(Namespace);
			}
		}
	}));

	PrivateClient->set_fail_listener(sio::client::con_listener([WeakSelf]()
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		if (Self->VerboseLog)
		{
			UE_LOG(SocketIO, Log, TEXT("SocketIO failed to connect."));
		}
		if (Self->OnFailCallback)
		{
			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([WeakSelf]
				{
					if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
					{
						if (HopSelf->OnFailCallback)
						{
							HopSelf->OnFailCallback();
						}
					}
				});
			}
			else
			{
				Self->OnFailCallback();
			}
		}
	}));

	//Runs before the reconnect/fail listener of the same attempt
	PrivateClient->set_tls_error_listener(sio::client::tls_error_listener([WeakSelf](std::string const& Reason)
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		const FString Error = FString::Printf(TEXT("TLS certificate verification failed: %s"), *USIOMessageConvert::FStringFromStd(Reason));
		UE_LOG(SocketIO, Warning, TEXT("%s"), *Error);

		if (Self->OnErrorCallback)
		{
			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([WeakSelf, Error]
				{
					if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
					{
						if (HopSelf->OnErrorCallback)
						{
							HopSelf->OnErrorCallback(Error);
						}
					}
				});
			}
			else
			{
				Self->OnErrorCallback(Error);
			}
		}
	}));

	PrivateClient->set_reconnect_listener(sio::client::reconnect_listener([WeakSelf](unsigned num, unsigned delay)
	{
		TSharedPtr<FSocketIONative> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		Self->bIsConnected = false;

		if (Self->VerboseLog)
		{
			UE_LOG(SocketIO, Log, TEXT("SocketIO %s appears to have lost connection, reconnecting attempt %d with delay %d"), *Self->SessionId, num, delay);
		}
		if (Self->OnReconnectionCallback)
		{
			if (Self->bCallbackOnGameThread)
			{
				Self->GameCallbacks->Enqueue([WeakSelf, num, delay]
				{
					if (TSharedPtr<FSocketIONative> HopSelf = WeakSelf.Pin())
					{
						if (HopSelf->OnReconnectionCallback)
						{
							HopSelf->OnReconnectionCallback(num, delay);
						}
					}
				});
			}
			else
			{
				Self->OnReconnectionCallback(num, delay);
			}
		}
	}));
}

TMap<FString, FSIOBoundEvent>& FSocketIONative::EventMapForNamespace(const FString& Namespace)
{
	if (Namespace.IsEmpty() || Namespace == TEXT("/"))
	{
		return EventFunctionMap;
	}
	// Match sio::client's normalization of "room" and "/room".
	return NamespaceEventMaps.FindOrAdd(Namespace.StartsWith(TEXT("/")) ? Namespace : TEXT("/") + Namespace);
}

void FSocketIONative::RebindCurrentEventMap(bool bForce)
{
	FScopeLock Lock(&EventLock);
	if (!bForce && !bRebindOnOpen)
	{
		return;
	}
	bRebindOnOpen = false;

	auto Rebind = [this](const TMap<FString, FSIOBoundEvent>& Bindings)
	{
		for (const auto& Pair : Bindings)
		{
			const FSIOBoundEvent& Binding = Pair.Value;
			OnRawEvent(Pair.Key, [Function = Binding.Function](const FString& Event, const sio::message::ptr& RawMessage) {
				Function(Event, USIOMessageConvert::ToJsonValue(RawMessage));
			}, Binding.Namespace, Binding.ThreadOption);
		}
	};
	Rebind(EventFunctionMap);
	for (const auto& Pair : NamespaceEventMaps)
	{
		Rebind(Pair.Value);
	}
}

bool FSocketIONative::IsTLSURL(const FString& URL)
{
	return URL.StartsWith(TEXT("https://")) || URL.StartsWith(TEXT("wss://"));
}

void FSocketIONative::SyncPrivateClientToTLSMode(const FString& URL)
{
	//Should be in TLS mode?
	if (IsTLSURL(URL) || bForceTLSUse)
	{
		//needs to swap to TLS
		if (!bIsSetupForTLS)
		{
			if (PrivateClient->opened())
			{
				PrivateClient->sync_close();
			}
			ClearInternalCallbacks();
			InitPrivateClient(true, bUsingTLSCertVerification);
			SetupInternalCallbacks();
			RebindCurrentEventMap(true);
		}
	}
	//Should not be in TLS mode
	else
	{
		//URL is not TLS, but we are setup for it
		if (bIsSetupForTLS)
		{
			if (PrivateClient->opened())
			{
				PrivateClient->sync_close();
			}
			ClearInternalCallbacks();
			InitPrivateClient(false, bUsingTLSCertVerification);
			SetupInternalCallbacks();
			RebindCurrentEventMap(true);
		}
	}
}

