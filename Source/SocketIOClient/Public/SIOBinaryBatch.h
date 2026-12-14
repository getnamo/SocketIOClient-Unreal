// Copyright 2026-current Getnamo. All Rights Reserved
#pragma once

#include "CoreMinimal.h"
#include <string>

/** One Socket.IO binary argument containing ordered, variable-length records.
 *  Wire format is SIB1, uint32 count, then uint32 length and bytes per record.
 *  Integers are little endian. An empty record is valid, an empty batch is not.
 */
struct SOCKETIOCLIENT_API FSIOBinaryBatch
{
	using FRecords = TConstArrayView<TConstArrayView<uint8>>;
	static constexpr int32 MaxRecords = 1024;
	static constexpr int32 MaxBytes = 1000000;

	/** Copies records into one owned payload. Leaves Out unchanged on failure. */
	static bool Encode(FRecords Records, std::string& Out);

	/** Calls Visit once after validating the entire batch. Views expire on return. */
	static bool Decode(TConstArrayView<uint8> Bytes, TFunctionRef<void(FRecords)> Visit);
};
