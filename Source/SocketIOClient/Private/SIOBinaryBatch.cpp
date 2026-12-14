// Copyright 2026-current Getnamo. All Rights Reserved
#include "SIOBinaryBatch.h"

namespace
{
	void AppendBatchWord(std::string& Out, uint32 Word)
	{
		for (int Shift = 0; Shift < 32; Shift += 8)
			Out.push_back(static_cast<char>((Word >> Shift) & 255));
	}

	uint32 ReadBatchWord(const uint8* Data)
	{
		return uint32(Data[0]) | (uint32(Data[1]) << 8) |
			(uint32(Data[2]) << 16) | (uint32(Data[3]) << 24);
	}
}

bool FSIOBinaryBatch::Encode(FRecords Records, std::string& Out)
{
	if (Records.IsEmpty() || Records.Num() > MaxRecords) return false;
	int32 Total = 8 + 4 * Records.Num();
	for (auto Record : Records)
	{
		if (Record.Num() > MaxBytes - Total) return false;
		Total += Record.Num();
	}

	std::string Encoded;
	Encoded.reserve(Total);
	Encoded.append("SIB1", 4);
	AppendBatchWord(Encoded, Records.Num());
	for (auto Record : Records)
	{
		AppendBatchWord(Encoded, Record.Num());
		if (!Record.IsEmpty())
			Encoded.append(reinterpret_cast<const char*>(Record.GetData()), Record.Num());
	}
	Out = std::move(Encoded);
	return true;
}

bool FSIOBinaryBatch::Decode(TConstArrayView<uint8> Bytes, TFunctionRef<void(FRecords)> Visit)
{
	if (Bytes.Num() < 8 || Bytes.Num() > MaxBytes || FMemory::Memcmp(Bytes.GetData(), "SIB1", 4))
		return false;
	const uint32 Count = ReadBatchWord(Bytes.GetData() + 4);
	if (!Count || Count > MaxRecords || Count > uint32(Bytes.Num() - 8) / 4) return false;

	TArray<TConstArrayView<uint8>, TInlineAllocator<32>> Records;
	Records.Reserve(Count);
	int32 Offset = 8;
	for (uint32 I = 0; I < Count; ++I)
	{
		if (Bytes.Num() - Offset < 4) return false;
		const uint32 Length = ReadBatchWord(Bytes.GetData() + Offset);
		Offset += 4;
		if (Length > uint32(Bytes.Num() - Offset)) return false;
		Records.Add(Bytes.Slice(Offset, static_cast<int32>(Length)));
		Offset += static_cast<int32>(Length);
	}
	if (Offset != Bytes.Num()) return false;
	Visit(Records);
	return true;
}
