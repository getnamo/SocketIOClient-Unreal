// Copyright 2018-current Getnamo. All Rights Reserved


#include "SocketIOClientComponent.h"
#include "SIOJConvert.h"
#include "SIOMessageConvert.h"
#include "SIOJRequestJSON.h"
#include "SocketIOClient.h"
#include "Engine/Engine.h"

namespace
{
	//Drops the callback once ReplaceNativeClient swapped the client, also when already queued
	template <typename... ArgTypes>
	TFunction<void(ArgTypes...)> UnlessReplaced(const TSharedRef<std::atomic<uint32>>& Generation, TFunction<void(ArgTypes...)> Callback)
	{
		if (!Callback)
		{
			return nullptr;
		}
		return [Generation, BoundGeneration = Generation->load(), Callback = MoveTemp(Callback)](ArgTypes... Args)
		{
			if (Generation->load() == BoundGeneration)
			{
				Callback(Forward<ArgTypes>(Args)...);
			}
		};
	}
}

USocketIOClientComponent::USocketIOClientComponent(const FObjectInitializer &init) : UActorComponent(init)
{
	bWantsInitializeComponent = true;
	bAutoActivate = true;

	bForceTLS = false;
	bUnbindEventsOnDisconnect = false;
	bShouldVerifyTLSCertificate = false;	//Until verification feature is implemented, this should default to false
	bShouldAutoConnect = true;
	NativeClient = nullptr;
	bLimitConnectionToGameWorld = true;
	SessionId = TEXT("Invalid");
	
	//Plugin scoped utilities
	bPluginScopedConnection = false;
	PluginScopedId = TEXT("Default");
	bVerboseConnectionLog = true;
	ReconnectionTimeout = 0.f;
	MaxReconnectionAttempts = -1;	//unlimited, see FSocketIONative::UnlimitedReconnectionAttempts
	ReconnectionDelayInMs = 5000;

	bStaticallyInitialized = false;

	ClearCallbacks();
}

void USocketIOClientComponent::StaticInitialization(UObject* WorldContextObject, bool bValidOwnerWorld /*= false*/)
{
	bStaticallyInitialized = true;

	if (!bValidOwnerWorld)
	{
		//Need to allow connections to non-owner worlds.
		bLimitConnectionToGameWorld = false;

		//The auto-connect will never happen in this case, so disable for clarity
		bShouldAutoConnect = false;
	}

	//We statically initialize for all cases
	InitializeNative();
}

void USocketIOClientComponent::InitializeComponent()
{
	Super::InitializeComponent();

	if (!bStaticallyInitialized)
	{
		InitializeNative();
	}
}

void USocketIOClientComponent::InitializeNative()
{
	if (bPluginScopedConnection)
	{
		NativeClient = ISocketIOClientModule::Get().ValidSharedNativePointer(PluginScopedId, bForceTLS, bShouldVerifyTLSCertificate);

		//Enforcement: This is the default FSocketIONative option value, but this component depends on it being true.
		NativeClient->bCallbackOnGameThread = true;
	}
	else
	{
		NativeClient = ISocketIOClientModule::Get().NewValidNativePointer(bForceTLS, bShouldVerifyTLSCertificate);
	}

	SetupCallbacks();
}

void USocketIOClientComponent::BeginPlay()
{
	Super::BeginPlay();

	//Auto-connect to default address if supported and not already connected
	if (bShouldAutoConnect && !bIsConnected)
	{
		ConnectWithParams(URLParams);
	}
}

USocketIOClientComponent::~USocketIOClientComponent()
{
	ClearCallbacks();

	//If we're a regular connection we should close and release when we quit
	if (!bPluginScopedConnection && NativeClient.IsValid())
	{
		ISocketIOClientModule::Get().ReleaseNativePointer(NativeClient);
		NativeClient = nullptr;
	}
}

void USocketIOClientComponent::UninitializeComponent()
{
	//Because our connections can last longer than game world 
	//end, we let plugin-scoped structures manage our memory.
	//We must ensure we set our pointer to null however.

	ClearCallbacks();

	//If we're a regular connection we should close and release when we quit
	if (!bPluginScopedConnection)
	{
		ISocketIOClientModule::Get().ReleaseNativePointer(NativeClient);
		NativeClient = nullptr;
	}

	Super::UninitializeComponent();
}

void USocketIOClientComponent::SetupCallbacks()
{
	//Sync current connected state
	bIsConnected = NativeClient->bIsConnected;
	if (bIsConnected)
	{
		SessionId = NativeClient->SessionId;
		URLParams = NativeClient->URLParams;
	}

	// Capture a weak pointer to this component rather than raw `this`.  These callbacks fire from
	// the asio network thread and (when bCallbackOnGameThread is set) are marshalled to the game
	// thread via a queued task.  The task can run after the component's owning world has torn down
	// and the component itself has been destroyed, so the lambda must verify the component is still
	// alive before touching any of its state.  A raw `this` capture with an `if (NativeClient.IsValid())`
	// guard does not protect against this — reading this->NativeClient already dereferences the
	// destroyed component.  TWeakObjectPtr::Get() returns null for pending-kill / destroyed objects.
	TWeakObjectPtr<USocketIOClientComponent> WeakThis(this);

	//Checked first: stale after ReplaceNativeClient, and SyncDisconnect's runs on the release thread
	const TSharedRef<std::atomic<uint32>> Generation = NativeGeneration;
	const uint32 MyGeneration = Generation->load();
	auto IsCurrent = [Generation, MyGeneration](const TCHAR* What)
	{
		if (Generation->load() == MyGeneration)
		{
			return true;
		}
		UE_LOG(SocketIO, Log, TEXT("SocketIO: '%s' from a replaced client dropped."), What);
		return false;
	};

	NativeClient->OnConnectedCallback = [WeakThis, IsCurrent](const FString& InSocketId, const FString& InSessionId)
	{
		if (!IsCurrent(TEXT("connected")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->bIsConnected = true;
			Self->SocketId = InSocketId;
			Self->SessionId = InSessionId;
			bool bIsReconnection = Self->bIsHavingConnectionProblems;
			Self->bIsHavingConnectionProblems = false;
			Self->OnConnected.Broadcast(Self->SocketId, Self->SessionId, bIsReconnection);

		}
	};

	// Broadcast on the live delegate, not a value-copy snapshot — SetupCallbacks runs in
	// InitializeComponent (before BeginPlay), so handlers bound from BeginPlay would be
	// missed by a snapshot taken here.
	NativeClient->OnDisconnectedCallback = [WeakThis, IsCurrent](const ESIOConnectionCloseReason Reason)
	{
		if (!IsCurrent(TEXT("disconnected")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->bIsConnected = false;
			Self->OnDisconnected.Broadcast(Reason);
		}
	};

	NativeClient->OnNamespaceConnectedCallback = [WeakThis, IsCurrent](const FString& Namespace)
	{
		if (!IsCurrent(TEXT("namespace connected")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->OnSocketNamespaceConnected.Broadcast(Namespace);
		}
	};

	// Broadcast on the live delegate (see OnDisconnectedCallback above for rationale).
	NativeClient->OnNamespaceDisconnectedCallback = [WeakThis, IsCurrent](const FString& Namespace)
	{
		if (!IsCurrent(TEXT("namespace disconnected")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->OnSocketNamespaceDisconnected.Broadcast(Namespace);
		}
	};
	NativeClient->OnReconnectionCallback = [WeakThis, IsCurrent](const uint32 AttemptCount, const uint32 DelayInMs)
	{
		if (!IsCurrent(TEXT("reconnection")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			//First time we know about this problem?
			if (!Self->bIsHavingConnectionProblems)
			{
				Self->TimeWhenConnectionProblemsStarted = FDateTime::Now();
				Self->bIsHavingConnectionProblems = true;
			}

			FTimespan Difference = FDateTime::Now() - Self->TimeWhenConnectionProblemsStarted;
			float ElapsedInSec = Difference.GetTotalSeconds();

			if (Self->ReconnectionTimeout > 0 && ElapsedInSec > Self->ReconnectionTimeout)
			{
				//Let's stop trying and disconnect if we're using timeouts
				Self->Disconnect();
			}
			Self->OnConnectionProblems.Broadcast(AttemptCount, DelayInMs, ElapsedInSec);
		}
	};

	NativeClient->OnFailCallback = [WeakThis, IsCurrent]()
	{
		if (!IsCurrent(TEXT("fail")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->OnFail.Broadcast();
		};
	};

	NativeClient->OnErrorCallback = [WeakThis, IsCurrent](const FString& Error)
	{
		if (!IsCurrent(TEXT("error")))
		{
			return;
		}
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->OnError.Broadcast(Error);
		};
	};
}

void USocketIOClientComponent::ClearCallbacks()
{
	if (NativeClient.IsValid())
	{
		NativeClient->ClearAllCallbacks();
	}
}


bool USocketIOClientComponent::CallBPFunctionWithResponse(UObject* Target, const FString& FunctionName, TArray<TSharedPtr<FJsonValue>> Response)
{
	if (!Target || !Target->IsValidLowLevel())
	{
		UE_LOG(SocketIO, Warning, TEXT("CallFunctionByNameWithArguments: Target not found for '%s'"), *FunctionName);
		return false;
	}
	UWorld* World = GEngine->GetWorldFromContextObject(Target, EGetWorldErrorMode::LogAndReturnNull);
	if (!World)
	{
		UE_LOG(SocketIO, Log, TEXT("World is invalid, %s BP function call ignored."), *FunctionName);
		return false;
	}	
	if (World && World->bIsTearingDown)
	{
		UE_LOG(SocketIO, Log, TEXT("World tearing down, %s BP function call ignored."), *FunctionName);
		return false;
	}

	UFunction* Function = Target->FindFunction(FName(*FunctionName));
	if (nullptr == Function)
	{
		UE_LOG(SocketIO, Warning, TEXT("CallFunctionByNameWithArguments: Function not found '%s'"), *FunctionName);
		return false;
	}

	//Check function signature
	TFieldIterator<FProperty> Iterator(Function);

	TArray<FProperty*> Properties;
	while (Iterator && (Iterator->PropertyFlags & CPF_Parm))
	{
		FProperty* Prop = *Iterator;
		Properties.Add(Prop);
		++Iterator;
	}

	auto ResponseJsonValue = USIOJConvert::ToSIOJsonValue(Response);

	bool bResponseNumNotZero = Response.Num() > 0;
	bool bNoFunctionParams = Properties.Num() == 0;
	bool bNullResponse = ResponseJsonValue->IsNull();

	if (bNullResponse && bNoFunctionParams)
	{
		Target->ProcessEvent(Function, nullptr);
		return true;
	}
	else if (bResponseNumNotZero)
	{
		//function has too few params
		if (bNoFunctionParams)
		{
			UE_LOG(SocketIO, Warning, TEXT("CallFunctionByNameWithArguments: Function '%s' has too few parameters, callback parameters ignored : <%s>"), *FunctionName, *ResponseJsonValue->EncodeJson());
			Target->ProcessEvent(Function, nullptr);
			return true;
		}
		struct FDynamicArgs
		{
			void* Arg01 = nullptr;
			USIOJsonValue* Arg02 = nullptr;
		};
		//create the container
		FDynamicArgs Args = FDynamicArgs();

		//add the full response array as second param
		Args.Arg02 = ResponseJsonValue;
		const FString& FirstParam = Properties[0]->GetCPPType();
		auto FirstFJsonValue = Response[0];

		//Is first param...
		//SIOJsonValue?
		if (FirstParam.Equals("USIOJsonValue*"))
		{
			//convenience wrapper, response is a single object
			USIOJsonValue* Value = NewObject<USIOJsonValue>();
			Value->SetRootValue(FirstFJsonValue);
			Args.Arg01 = Value;
			Target->ProcessEvent(Function, &Args);
			return true;
		}
		//SIOJsonObject?
		else if (FirstParam.Equals("USIOJsonObject*"))
		{
			//convenience wrapper, response is a single object
			USIOJsonObject* ObjectValue = NewObject<USIOJsonObject>();
			ObjectValue->SetRootObject(FirstFJsonValue->AsObject());
			Args.Arg01 = ObjectValue;
			Target->ProcessEvent(Function, &Args);
			return true;
		}
		//String?
		else if (FirstParam.Equals("FString"))
		{
			FString	StringValue = USIOJConvert::ToJsonString(FirstFJsonValue);
			
			Target->ProcessEvent(Function, &StringValue);
			return true;
		}
		//Float?
		else if (FirstParam.Equals("float"))
		{
			float NumberValue = (float)FirstFJsonValue->AsNumber();
			Target->ProcessEvent(Function, &NumberValue);
			return true;
		}
		//Int?
		else if (FirstParam.Equals("int32"))
		{
			int NumberValue = (int)FirstFJsonValue->AsNumber();
			Target->ProcessEvent(Function, &NumberValue);
			return true;
		}
		//bool?
		else if (FirstParam.Equals("bool"))
		{
			bool BoolValue = FirstFJsonValue->AsBool();
			Target->ProcessEvent(Function, &BoolValue);
			return true;
		}
		//array?
		else if (FirstParam.Equals("TArray"))
		{
			FArrayProperty* ArrayProp = CastField<FArrayProperty>(Properties[0]);

			FString Inner;
			ArrayProp->GetCPPMacroType(Inner);

			//byte array is the only supported version
			if (Inner.Equals("uint8"))
			{
				TArray<uint8> Bytes = ResponseJsonValue->AsArray()[0]->AsBinary();
				Target->ProcessEvent(Function, &Bytes);
				return true;
			}
		}
	}

	UE_LOG(SocketIO, Warning, TEXT("CallFunctionByNameWithArguments: Function '%s' signature not supported expected <%s>"), *FunctionName, *ResponseJsonValue->EncodeJson());
	return false;
}

bool USocketIOClientComponent::CallBPFunctionWithMessage(UObject* Target, const FString& FunctionName, TSharedPtr<FJsonValue> Message)
{
	TArray<TSharedPtr<FJsonValue>> Response;
	Response.Add(Message);

	return CallBPFunctionWithResponse(Target, FunctionName, Response);
}

#if PLATFORM_WINDOWS
#pragma region Connect
#endif

void USocketIOClientComponent::Connect(const FString& InAddressAndPort, const FString& InPath, const FString& InAuthToken, USIOJsonObject* Query /*= nullptr*/, USIOJsonObject* Headers /*= nullptr*/)
{
	//Check if we're limiting this component
	if (bLimitConnectionToGameWorld)
	{
		UWorld* World = GEngine->GetWorldFromContextObject(this, EGetWorldErrorMode::LogAndReturnNull);
		if (World)
		{
			bool bIsGameWorld = (World->IsGameWorld() || World->IsPreviewWorld());
			if (!bIsGameWorld)
			{
				UE_LOG(SocketIO, Log, TEXT("USocketIOClientComponent::Connect attempt in non-game world blocked by bLimitConnectionToGameWorld."));
				return;
			}
		}
		else
		{
			UE_LOG(SocketIO, Warning, TEXT("USocketIOClientComponent::Connect attempt while in invalid world."));
			return;
		}
	}

	//NB: Only if the address and port is not empty do we use any of the other parameters
	if (!InAddressAndPort.IsEmpty())
	{
		URLParams.AddressAndPort = InAddressAndPort;
	
		TSharedPtr<FJsonObject> QueryFJson;
		TSharedPtr<FJsonObject> HeadersFJson;

		if (Query != nullptr)
		{
			QueryFJson = Query->GetRootObject();
		}

		if (Headers != nullptr)
		{
			HeadersFJson = Headers->GetRootObject();
		}

		URLParams.Query = USIOMessageConvert::JsonObjectToFStringMap(QueryFJson);
		URLParams.Headers = USIOMessageConvert::JsonObjectToFStringMap(HeadersFJson);
		URLParams.Path = InPath;
	}
	
	if (!InAuthToken.IsEmpty())
	{
		URLParams.AuthToken = InAuthToken;
	}

	ConnectWithParams(URLParams);
}

void USocketIOClientComponent::ConnectWithParams(const FSIOConnectParams& InURLParams)
{
	//Sync all params to native client before connecting
	NativeClient->MaxReconnectionAttempts = MaxReconnectionAttempts;
	NativeClient->ReconnectionDelay = ReconnectionDelayInMs;
	NativeClient->VerboseLog = bVerboseConnectionLog;
	NativeClient->bUnbindEventsOnDisconnect = bUnbindEventsOnDisconnect;
	NativeClient->bForceTLSUse = bForceTLS;

	NativeClient->Connect(InURLParams);

	TWeakObjectPtr<USocketIOClientComponent> WeakThis(this);
	OnErrorEvent([WeakThis](const FString& Error)
	{
		USocketIOClientComponent* Self = WeakThis.Get();
		if (Self && Self->NativeClient.IsValid())
		{
			Self->OnError.Broadcast(Error);
		}
	});
}

void USocketIOClientComponent::SetAuth(const FString& AuthToken, const TMap<FString, FString>& ExtraAuth)
{
	//Kept in URLParams too, so a later Connect() without an address (or auto-connect) uses it
	URLParams.AuthToken = AuthToken;
	URLParams.ExtraAuth = ExtraAuth;

	//May be called before the client is initialized or after it was released
	if (NativeClient.IsValid())
	{
		NativeClient->SetAuth(AuthToken, ExtraAuth);
	}
}

void USocketIOClientComponent::SetQuery(const TMap<FString, FString>& Query)
{
	URLParams.Query = Query;

	if (NativeClient.IsValid())
	{
		NativeClient->SetQuery(Query);
	}
}

void USocketIOClientComponent::ConnectNative(const FString& InAddressAndPort, 
	const FString& InPath,
	const FString& InAuthToken,
	const TSharedPtr<FJsonObject>& Query /*= nullptr*/, 
	const TSharedPtr<FJsonObject>& Headers /*= nullptr*/)
{
	FSIOConnectParams Params;
	Params.AddressAndPort = InAddressAndPort;
	Params.Path = InPath;
	Params.AuthToken = InAuthToken;

	Params.Query = USIOMessageConvert::JsonObjectToFStringMap(Query);
	Params.Headers = USIOMessageConvert::JsonObjectToFStringMap(Headers);

	ConnectWithParams(Params);
}

void USocketIOClientComponent::Disconnect()
{
	NativeClient->Disconnect();
}

void USocketIOClientComponent::SyncDisconnect()
{
	NativeClient->SyncDisconnect();
}

bool USocketIOClientComponent::ReplaceNativeClient()
{
	//A plugin-scoped client is shared with other components
	if (bPluginScopedConnection || !NativeClient.IsValid())
	{
		return false;
	}

	//First, so callbacks still on their way from the old client find themselves stale
	NativeGeneration->fetch_add(1);
	TSharedPtr<FSocketIONative> Old = MoveTemp(NativeClient);
	NativeClient = ISocketIOClientModule::Get().NewValidNativePointer(bForceTLS, bShouldVerifyTLSCertificate);
	SetupCallbacks();

	//The old connection's reconnect state doesn't carry over
	bIsHavingConnectionProblems = false;

	//The release thread closes the old client and joins its network thread, however long that takes
	ISocketIOClientModule::Get().ReleaseNativePointer(Old);
	return true;
}

void USocketIOClientComponent::JoinNamespace(const FString& Namespace)
{
	NativeClient->JoinNamespace(Namespace);
}

void USocketIOClientComponent::LeaveNamespace(const FString& Namespace)
{
	NativeClient->LeaveNamespace(Namespace);
}

#if PLATFORM_WINDOWS
#pragma endregion Connect
#pragma region Emit
#endif

void USocketIOClientComponent::Emit(const FString& EventName, USIOJsonValue* Message, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	//Set the message is not null
	TSharedPtr<FJsonValue> JsonMessage = nullptr;
	if (Message != nullptr)
	{
		JsonMessage = Message->GetRootValue();
	}
	else
	{
		JsonMessage = MakeShareable(new FJsonValueNull);
	}

	NativeClient->Emit(EventName, JsonMessage, nullptr, Namespace);
}

void USocketIOClientComponent::EmitWithCallBack(const FString& EventName, USIOJsonValue* Message /*= nullptr*/, const FString& CallbackFunctionName /*= FString(TEXT(""))*/, UObject* Target /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/, UObject* WorldContextObject /*= nullptr*/)
{
	if (!CallbackFunctionName.IsEmpty())
	{
		if (Target == nullptr)
		{
			Target = WorldContextObject;
		}

		//Set the message is not null
		TSharedPtr<FJsonValue> JsonMessage = nullptr;
		if (Message != nullptr)
		{
			JsonMessage = Message->GetRootValue();
		}
		else
		{
			JsonMessage = MakeShareable(new FJsonValueNull);
		}

		TWeakObjectPtr<USocketIOClientComponent> WeakThis(this);
		//Weak target too, the ack can arrive after it was destroyed
		TWeakObjectPtr<UObject> WeakTarget(Target);
		EmitNative(EventName, JsonMessage, [WeakThis, WeakTarget, CallbackFunctionName](const TArray<TSharedPtr<FJsonValue>>& Response)
		{
			if (USocketIOClientComponent* Self = WeakThis.Get())
			{
				Self->CallBPFunctionWithResponse(WeakTarget.Get(), CallbackFunctionName, Response);
			}
		}, Namespace);
	}
	else 
	{
		EmitNative(EventName, Message->GetRootValue(),nullptr,Namespace);
	}
}

void USocketIOClientComponent::EmitWithGraphCallBack(const FString& EventName, struct FLatentActionInfo LatentInfo, USIOJsonValue*& Result, USIOJsonValue* Message /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	//Set the message is not null
	TSharedPtr<FJsonValue> JsonMessage = nullptr;
	if (Message != nullptr)
	{
		JsonMessage = Message->GetRootValue();
	}
	else
	{
		JsonMessage = MakeShareable(new FJsonValueNull);
	}
	FCULatentAction *LatentAction = FCULatentAction::CreateLatentAction(LatentInfo, this);

	if (LatentAction)
	{
		//emit the message and pass the LatentAction, we also pass the result reference through lambda capture
		NativeClient->Emit(EventName, JsonMessage, [LatentAction, &Result](const TArray<TSharedPtr<FJsonValue>>& Response)
		{
			// Finish the latent action
			if (LatentAction)
			{
				//an ack sent without arguments arrives as an empty array
				TSharedPtr<FJsonValue> FirstResponseValue = Response.Num() > 0 ? Response[0] : TSharedPtr<FJsonValue>(MakeShared<FJsonValueNull>());
				USIOJsonValue* ResultObj = NewObject<USIOJsonValue>();
				ResultObj->SetRootValue(FirstResponseValue);
				Result = ResultObj;		//update the output value
				LatentAction->Call();	//resume the latent action
			}
		}, Namespace);
	}
}

void USocketIOClientComponent::EmitNative(const FString& EventName, const TSharedPtr<FJsonValue>& Message /*= nullptr*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	NativeClient->Emit(EventName, Message, CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, const TSharedPtr<FJsonObject>& ObjectMessage /*= nullptr*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, MakeShareable(new FJsonValueObject(ObjectMessage)), CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, const FString& StringMessage /*= FString()*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, MakeShareable(new FJsonValueString(StringMessage)), CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, double NumberMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, MakeShareable(new FJsonValueNumber(NumberMessage)), CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, const TArray<uint8>& BinaryMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	NativeClient->Emit(EventName, BinaryMessage, MoveTemp(CallbackFunction), Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, const TArray<TSharedPtr<FJsonValue>>& ArrayMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, MakeShareable(new FJsonValueArray(ArrayMessage)), CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, bool BooleanMessage, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, MakeShareable(new FJsonValueBoolean(BooleanMessage)), CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, UStruct* Struct, const void* StructPtr, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, USIOJConvert::ToJsonObject(Struct, (void*)StructPtr), CallbackFunction, Namespace);
}

void USocketIOClientComponent::EmitNative(const FString& EventName, const SIO_TEXT_TYPE StringMessage /*= TEXT("")*/, TFunction< void(const TArray<TSharedPtr<FJsonValue>>&)> CallbackFunction /*= nullptr*/, const FString& Namespace /*= FString(TEXT("/"))*/)
{
	EmitNative(EventName, MakeShareable(new FJsonValueString(FString(StringMessage))), CallbackFunction, Namespace);
}

#if PLATFORM_WINDOWS
#pragma endregion Emit
#pragma region OnEvents
#endif

void USocketIOClientComponent::BindEventToGenericEvent(const FString& EventName, const FString& Namespace)
{
	TWeakObjectPtr<USocketIOClientComponent> WeakThis(this);
	OnNativeEvent(EventName, [WeakThis](const FString& Event, const TSharedPtr<FJsonValue>& EventValue)
	{
		USocketIOClientComponent* Self = WeakThis.Get();
		if (!Self)
		{
			return;
		}

		USIOJsonValue* NewValue = NewObject<USIOJsonValue>();
		TSharedPtr<FJsonValue> NonConstValue = EventValue;
		NewValue->SetRootValue(NonConstValue);
		Self->OnGenericEvent.Broadcast(Event, NewValue);
	}, Namespace);
}

void USocketIOClientComponent::BindEventToDelegate(const FString& EventName, 
	const FSIOJsonValueSignature& CallbackDelegate, 
	const FString& Namespace /*= TEXT("/")*/,
	ESIOThreadOverrideOption ThreadOverride /*= USE_DEFAULT*/)
{
	const FSIOJsonValueSignature SafeCallback = CallbackDelegate;	//copy for lambda ref
	OnNativeEvent(EventName, [SafeCallback](const FString& Event, const TSharedPtr<FJsonValue>& Message)
	{
		USIOJsonValue* Value = NewObject<USIOJsonValue>();
		TSharedPtr<FJsonValue> NonConstValue = Message;
		Value->SetRootValue(NonConstValue);

		SafeCallback.ExecuteIfBound(Value);
	}, Namespace, ThreadOverride);
}



void USocketIOClientComponent::BindEventToFunction(const FString& EventName,
	const FString& FunctionName,
	UObject* Target, 
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption ThreadOverride /*= USE_DEFAULT*/,
	UObject* WorldContextObject /*= nullptr*/)
{
	if (!FunctionName.IsEmpty())
	{
		if (Target == nullptr)
		{
			Target = WorldContextObject;
		}
		TWeakObjectPtr<USocketIOClientComponent> WeakThis(this);
		//Weak target too, it is called on every later event
		TWeakObjectPtr<UObject> WeakTarget(Target);
		OnNativeEvent(EventName, [WeakThis, FunctionName, WeakTarget](const FString& Event, const TSharedPtr<FJsonValue>& Message)
		{
			if (USocketIOClientComponent* Self = WeakThis.Get())
			{
				Self->CallBPFunctionWithMessage(WeakTarget.Get(), FunctionName, Message);
			}
		}, Namespace, ThreadOverride);
	}
	else
	{
		//if we forgot our function name, fallback to regular bind event
		BindEventToGenericEvent(EventName, Namespace);
	}
}

void USocketIOClientComponent::UnbindEvent(const FString& EventName, const FString& Namespace/* = TEXT("/")*/)
{
	NativeClient->UnbindEvent(EventName, Namespace);
}

void USocketIOClientComponent::OnNativeEvent(const FString& EventName,
	TFunction< void(const FString&, const TSharedPtr<FJsonValue>&)> CallbackFunction,
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption ThreadOverride /*= USE_DEFAULT*/)
{
	NativeClient->OnEvent(EventName, UnlessReplaced(NativeGeneration, MoveTemp(CallbackFunction)), Namespace, ThreadOverride);
}

void USocketIOClientComponent::OnErrorEvent(TFunction< void(const FString&)> CallbackFunction,
	const FString& Namespace /*= FString(TEXT("/"))*/,
	ESIOThreadOverrideOption ThreadOverride  /*= USE_DEFAULT*/)
{
	NativeClient->OnError(UnlessReplaced(NativeGeneration, MoveTemp(CallbackFunction)), Namespace, ThreadOverride);
}

#if PLATFORM_WINDOWS
#pragma endregion OnEvents
#endif
