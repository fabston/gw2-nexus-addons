#include "evtc.h"

#include <cstring>

namespace rc
{
	///----------------------------------------------------------------------------------------------------
	/// Inflate (RFC 1951). Small and bounds-checked rather than fast: a log is read once, off the render thread.
	///----------------------------------------------------------------------------------------------------
	namespace
	{
		struct BitReader
		{
			const uint8_t* Data;
			size_t         Size;
			size_t         Pos  = 0;
			uint32_t       Bits = 0;
			int            Have = 0;
			bool           Bad  = false;

			uint32_t Take(int aCount)
			{
				while (Have < aCount)
				{
					if (Pos >= Size) { Bad = true; return 0; }
					Bits |= (uint32_t)Data[Pos++] << Have;
					Have += 8;
				}
				uint32_t value = aCount ? (Bits & ((1u << aCount) - 1u)) : 0;
				Bits >>= aCount;
				Have  -= aCount;
				return value;
			}
		};

		struct Huffman
		{
			uint16_t Count[16]   = {};
			uint16_t Symbol[288] = {};

			// False when the lengths do not describe a usable code.
			bool Build(const uint8_t* aLengths, int aCount)
			{
				memset(Count, 0, sizeof(Count));
				for (int i = 0; i < aCount; i++) { Count[aLengths[i]]++; }
				if (Count[0] == aCount) { return true; } // no codes at all: legal, just never decodable
				int left = 1;
				for (int len = 1; len < 16; len++)
				{
					left <<= 1;
					left -= Count[len];
					if (left < 0) { return false; }
				}
				uint16_t offset[16];
				offset[1] = 0;
				for (int len = 1; len < 15; len++) { offset[len + 1] = (uint16_t)(offset[len] + Count[len]); }
				for (int i = 0; i < aCount; i++)
				{
					if (aLengths[i]) { Symbol[offset[aLengths[i]]++] = (uint16_t)i; }
				}
				return true;
			}

			int Decode(BitReader& aBits) const
			{
				int code = 0, first = 0, index = 0;
				for (int len = 1; len < 16; len++)
				{
					code |= (int)aBits.Take(1);
					if (aBits.Bad) { return -1; }
					int count = Count[len];
					if (code - count < first) { return Symbol[index + (code - first)]; }
					index += count;
					first += count;
					first <<= 1;
					code  <<= 1;
				}
				return -1;
			}
		};

		const uint16_t kLenBase[29]  = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
		const uint16_t kLenExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
		const uint16_t kDistBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
		const uint16_t kDistExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

		bool InflateBlock(BitReader& aBits, const Huffman& aLen, const Huffman& aDist, std::vector<uint8_t>& aOut, size_t aMaxOut)
		{
			for (;;)
			{
				int symbol = aLen.Decode(aBits);
				if (symbol < 0) { return false; }
				if (symbol < 256)
				{
					if (aOut.size() >= aMaxOut) { return false; }
					aOut.push_back((uint8_t)symbol);
					continue;
				}
				if (symbol == 256) { return true; }
				symbol -= 257;
				if (symbol >= 29) { return false; }
				size_t length = kLenBase[symbol] + aBits.Take(kLenExtra[symbol]);
				int    dsym   = aDist.Decode(aBits);
				if (dsym < 0 || dsym >= 30) { return false; }
				size_t distance = kDistBase[dsym] + aBits.Take(kDistExtra[dsym]);
				if (aBits.Bad || distance > aOut.size() || aOut.size() + length > aMaxOut) { return false; }
				size_t from = aOut.size() - distance;
				for (size_t i = 0; i < length; i++) { aOut.push_back(aOut[from + i]); }
			}
		}
	}

	bool Inflate(const uint8_t* aData, size_t aSize, std::vector<uint8_t>& aOut, size_t aMaxOut)
	{
		BitReader bits{ aData, aSize };
		for (;;)
		{
			uint32_t last = bits.Take(1);
			uint32_t type = bits.Take(2);
			if (bits.Bad) { return false; }

			if (type == 0)
			{
				// stored: skip to a byte boundary, then length and its complement
				bits.Bits = 0;
				bits.Have = 0;
				if (bits.Pos + 4 > aSize) { return false; }
				uint32_t len  = aData[bits.Pos] | (aData[bits.Pos + 1] << 8);
				uint32_t nlen = aData[bits.Pos + 2] | (aData[bits.Pos + 3] << 8);
				bits.Pos += 4;
				if ((len ^ 0xFFFFu) != nlen || bits.Pos + len > aSize || aOut.size() + len > aMaxOut) { return false; }
				aOut.insert(aOut.end(), aData + bits.Pos, aData + bits.Pos + len);
				bits.Pos += len;
			}
			else if (type == 1)
			{
				uint8_t lengths[288];
				int i = 0;
				for (; i < 144; i++) { lengths[i] = 8; }
				for (; i < 256; i++) { lengths[i] = 9; }
				for (; i < 280; i++) { lengths[i] = 7; }
				for (; i < 288; i++) { lengths[i] = 8; }
				uint8_t dists[30];
				memset(dists, 5, sizeof(dists));
				Huffman len, dist;
				if (!len.Build(lengths, 288) || !dist.Build(dists, 30)) { return false; }
				if (!InflateBlock(bits, len, dist, aOut, aMaxOut)) { return false; }
			}
			else if (type == 2)
			{
				static const uint8_t kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
				int nlen  = (int)bits.Take(5) + 257;
				int ndist = (int)bits.Take(5) + 1;
				int ncode = (int)bits.Take(4) + 4;
				if (bits.Bad || nlen > 286 || ndist > 30) { return false; }
				uint8_t lengths[320] = {};
				for (int i = 0; i < ncode; i++) { lengths[kOrder[i]] = (uint8_t)bits.Take(3); }
				Huffman codes;
				if (bits.Bad || !codes.Build(lengths, 19)) { return false; }
				uint8_t all[320] = {};
				int index = 0;
				while (index < nlen + ndist)
				{
					int symbol = codes.Decode(bits);
					if (symbol < 0) { return false; }
					if (symbol < 16) { all[index++] = (uint8_t)symbol; continue; }
					uint8_t value  = 0;
					int     repeat = 0;
					if (symbol == 16)
					{
						if (!index) { return false; }
						value  = all[index - 1];
						repeat = 3 + (int)bits.Take(2);
					}
					else if (symbol == 17) { repeat = 3 + (int)bits.Take(3); }
					else                   { repeat = 11 + (int)bits.Take(7); }
					if (bits.Bad || index + repeat > nlen + ndist) { return false; }
					while (repeat--) { all[index++] = value; }
				}
				if (!all[256]) { return false; } // no end-of-block code
				Huffman len, dist;
				if (!len.Build(all, nlen) || !dist.Build(all + nlen, ndist)) { return false; }
				if (!InflateBlock(bits, len, dist, aOut, aMaxOut)) { return false; }
			}
			else { return false; }

			if (last) { return true; }
		}
	}

	///----------------------------------------------------------------------------------------------------
	/// File layout, from the ArcDPS evtc README:
	///   16 bytes   "EVTC", build as 8 digits, revision, boss species (u16), pad
	///   u32 count, then agents of 96 bytes (address u64, profession u32, elite u32, ..., name[64])
	///   u32 count, then skills of 68 bytes (id i32, name[64])
	///   events of 64 bytes each, to the end of the file (revision 1)
	///----------------------------------------------------------------------------------------------------
	namespace
	{
		template <typename T> T Get(const uint8_t* aAt)
		{
			T value;
			memcpy(&value, aAt, sizeof(T));
			return value;
		}

		const size_t  kMaxLog          = 400u * 1024u * 1024u;
		const uint8_t kPointOfView     = 13;
		const uint8_t kWeaponSwap      = 11;
		const uint8_t kAnimationStart  = 67;

		// A .zevtc is a zip holding one file. Sizes are taken from the central directory, which is always filled in.
		bool Unzip(const std::vector<uint8_t>& aFile, std::vector<uint8_t>& aOut, std::string& aError)
		{
			const uint8_t* d = aFile.data();
			size_t         n = aFile.size();
			size_t central = (size_t)-1;
			for (size_t i = n >= 46 ? n - 46 : 0; i != (size_t)-1; i--)
			{
				if (d[i] == 'P' && d[i + 1] == 'K' && d[i + 2] == 1 && d[i + 3] == 2) { central = i; break; }
				if (i == 0) { break; }
			}
			if (central == (size_t)-1) { aError = "not a zip file"; return false; }

			uint16_t method   = Get<uint16_t>(d + central + 10);
			uint32_t packed   = Get<uint32_t>(d + central + 20);
			uint32_t unpacked = Get<uint32_t>(d + central + 24);
			uint32_t local    = Get<uint32_t>(d + central + 42);
			if ((size_t)local + 30 > n || Get<uint32_t>(d + local) != 0x04034b50u) { aError = "damaged zip"; return false; }
			size_t start = (size_t)local + 30 + Get<uint16_t>(d + local + 26) + Get<uint16_t>(d + local + 28);
			if (start > n || (size_t)packed > n - start) { aError = "damaged zip"; return false; }
			if (unpacked > kMaxLog) { aError = "log too large"; return false; }

			if (method == 0) { aOut.assign(d + start, d + start + packed); return true; }
			if (method != 8) { aError = "unsupported zip compression"; return false; }
			aOut.reserve(unpacked);
			if (!Inflate(d + start, packed, aOut, kMaxLog)) { aError = "could not decompress"; return false; }
			return true;
		}
	}

	bool ReadCombatLog(const std::vector<uint8_t>& aFile, LogSummary& aOut, std::string& aError)
	{
		aOut = LogSummary{};
		std::vector<uint8_t> unzipped;
		const std::vector<uint8_t>* log = &aFile;
		if (aFile.size() >= 4 && aFile[0] == 'P' && aFile[1] == 'K')
		{
			if (!Unzip(aFile, unzipped, aError)) { return false; }
			log = &unzipped;
		}

		const uint8_t* d = log->data();
		size_t         n = log->size();
		if (n < 24 || memcmp(d, "EVTC", 4) != 0) { aError = "not an ArcDPS log"; return false; }
		aOut.Build.assign((const char*)d + 4, 8);
		if (d[12] != 1) { aError = "log format revision " + std::to_string((int)d[12]) + " is not supported"; return false; }
		aOut.Boss = Get<uint16_t>(d + 13);

		size_t   at     = 16;
		uint32_t agents = Get<uint32_t>(d + at);
		at += 4;
		if ((uint64_t)agents * 96 > n - at) { aError = "damaged log (agents)"; return false; }
		at += (size_t)agents * 96;

		if (at + 4 > n) { aError = "damaged log (skills)"; return false; }
		uint32_t skills = Get<uint32_t>(d + at);
		at += 4;
		if ((uint64_t)skills * 68 > n - at) { aError = "damaged log (skills)"; return false; }
		for (uint32_t i = 0; i < skills; i++)
		{
			const uint8_t* skill = d + at + (size_t)i * 68;
			const char*    name  = (const char*)skill + 4;
			aOut.SkillNames[(uint32_t)Get<int32_t>(skill)] = std::string(name, strnlen(name, 64));
		}
		at += (size_t)skills * 68;

		size_t count = (n - at) / 64;
		aOut.Events = count;

		// whose log this is
		uint64_t self = 0;
		for (size_t i = 0; i < count; i++)
		{
			const uint8_t* ev = d + at + i * 64;
			if (ev[56] == kPointOfView) { self = Get<uint64_t>(ev + 8); break; }
		}
		if (!self) { aError = "the log does not say whose it is"; return false; }

		for (size_t i = 0; i < count; i++)
		{
			const uint8_t* ev    = d + at + i * 64;
			uint64_t       time  = Get<uint64_t>(ev);
			uint8_t        state = ev[56];
			// a few record types keep other data in the time field; they are none of the ones used here
			if (state == 0 || state == kAnimationStart || state == kWeaponSwap)
			{
				if (!aOut.First) { aOut.First = time; }
				if (time > aOut.Last) { aOut.Last = time; }
			}
			if (Get<uint64_t>(ev + 8) != self) { continue; }

			if (state == kAnimationStart)
			{
				aOut.Casts.push_back(LogCast{ Get<uint32_t>(ev + 36), time, Get<int32_t>(ev + 24) });
			}
			else if (state == 0 && (ev[51] == 1 || ev[51] == 2))
			{
				// logs written before mid-2026: cast starts were "activation" records
				aOut.Casts.push_back(LogCast{ Get<uint32_t>(ev + 36), time, Get<int32_t>(ev + 24) });
			}
			else if (state == kWeaponSwap) { aOut.Swaps.push_back(time); }
		}
		return true;
	}
}
