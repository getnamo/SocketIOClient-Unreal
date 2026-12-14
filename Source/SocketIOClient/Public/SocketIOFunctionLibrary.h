// Copyright 2019-current Getnamo. All Rights Reserved

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "SocketIOClientComponent.h"
#include "SocketIOFunctionLibrary.generated.h"

USTRUCT(BlueprintType)
struct SOCKETIOCLIENT_API FSIOBinaryRecord
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "SocketIO")
	TArray<uint8> Bytes;
};

/**
 * Static spawning support library
 */
UCLASS()
class SOCKETIOCLIENT_API USocketIOFunctionLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:

	/** Encode ordered records for a dedicated Socket.IO binary event. */
	UFUNCTION(BlueprintCallable, Category = "SocketIO Utility")
	static bool PackBinaryBatch(const TArray<FSIOBinaryRecord>& Records, TArray<uint8>& Payload);

	/** Validate and unpack a binary event. Invalid input returns no records. */
	UFUNCTION(BlueprintCallable, Category = "SocketIO Utility")
	static bool UnpackBinaryBatch(const TArray<uint8>& Payload, TArray<FSIOBinaryRecord>& Records);

	/** Static function to spawn a component that doesn't attach */
	UFUNCTION(BlueprintCallable, Category = "SocketIO Client Static", meta = (WorldContext = "WorldContextObject"))
	static USocketIOClientComponent* ConstructSocketIOComponent(UObject* WorldContextObject);

	/** Call a function by name with SIOJsonValue signature. Utility for RPC in BPs*/
	UFUNCTION(BlueprintCallable, Category = "SocketIO Utility", meta = (WorldContext = "WorldContextObject"))
	static bool CallFunctionByName(const FString& FunctionName, UObject* Target, UObject* WorldContextObject, USIOJsonValue* Param);
};
