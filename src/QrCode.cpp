// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// QrCode.cpp - minimal QR Code generator (byte mode, version 4, ECC M)
//
// Version 4 has a 33x33 module matrix and 100 codewords: two blocks of
// 32 data codewords protected by 18 Reed-Solomon ECC codewords each.
// That holds 62 UTF-8 bytes, which covers the LAN remote control URL.
//======================================================================
#include "QrCode.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

const int kSize = 33;			// version 4: 4 * 4 + 17
const int kQuietZone = 4;
const int kDataCodewords = 64;	// 2 blocks * 32
const int kEccCodewords = 18;	// per block
const int kBlocks = 2;

struct Matrix {
	unsigned char mod[kSize][kSize] = {};
	unsigned char fn[kSize][kSize] = {};
};

unsigned char GfMul(unsigned char x, unsigned char y) noexcept {
	unsigned char z = 0;
	for (int i = 7; i >= 0; --i) {
		z = static_cast<unsigned char>((z << 1) ^ ((z >> 7) * 0x1D));
		z ^= static_cast<unsigned char>(((y >> i) & 1) * x);
	}
	return z;
}

std::vector<unsigned char> RsDivisor(int degree) noexcept {
	std::vector<unsigned char> result(static_cast<size_t>(degree), 0);
	result[static_cast<size_t>(degree - 1)] = 1;
	unsigned char root = 1;
	for (int i = 0; i < degree; ++i) {
		for (int j = 0; j < degree; ++j) {
			result[static_cast<size_t>(j)] = GfMul(result[static_cast<size_t>(j)], root);
			if (j + 1 < degree) {
				result[static_cast<size_t>(j)] ^= result[static_cast<size_t>(j + 1)];
			}
		}
		root = GfMul(root, 0x02);
	}
	return result;
}

std::vector<unsigned char> RsRemainder(const std::vector<unsigned char> &data,
	const std::vector<unsigned char> &divisor) noexcept {
	std::vector<unsigned char> result(divisor.size(), 0);
	for (unsigned char b : data) {
		const unsigned char factor = static_cast<unsigned char>(b ^ result[0]);
		result.erase(result.begin());
		result.push_back(0);
		for (size_t i = 0; i < result.size(); ++i) {
			result[i] ^= GfMul(divisor[i], factor);
		}
	}
	return result;
}

void SetFunc(Matrix &m, int x, int y, bool dark) noexcept {
	if (x < 0 || x >= kSize || y < 0 || y >= kSize) return;
	m.mod[y][x] = dark ? 1 : 0;
	m.fn[y][x] = 1;
}

void DrawFormatBits(Matrix &m, int mask) noexcept {
	// ECC level M has format bits 00.
	const int data = mask;
	int rem = data;
	for (int i = 0; i < 10; ++i) {
		rem = (rem << 1) ^ ((rem >> 9) * 0x537);
	}
	const int bits = ((data << 10) | rem) ^ 0x5412;
	auto bit = [&](int i) -> bool { return ((bits >> i) & 1) != 0; };
	// First copy around the top-left finder.
	for (int i = 0; i <= 5; ++i) SetFunc(m, 8, i, bit(i));
	SetFunc(m, 8, 7, bit(6));
	SetFunc(m, 8, 8, bit(7));
	SetFunc(m, 7, 8, bit(8));
	for (int i = 9; i < 15; ++i) SetFunc(m, 14 - i, 8, bit(i));
	// Second copy split between the bottom-left and top-right finders.
	for (int i = 0; i < 8; ++i) SetFunc(m, kSize - 1 - i, 8, bit(i));
	for (int i = 8; i < 15; ++i) SetFunc(m, 8, kSize - 15 + i, bit(i));
	SetFunc(m, 8, kSize - 8, true);	// fixed dark module
}

void DrawFunctionPatterns(Matrix &m) noexcept {
	// Timing patterns.
	for (int i = 0; i < kSize; ++i) {
		SetFunc(m, 6, i, (i & 1) == 0);
		SetFunc(m, i, 6, (i & 1) == 0);
	}
	// Finder patterns with separators.
	auto finder = [&](int cx, int cy) {
		for (int dy = -4; dy <= 4; ++dy) {
			for (int dx = -4; dx <= 4; ++dx) {
				const int dist = std::max(std::abs(dx), std::abs(dy));
				SetFunc(m, cx + dx, cy + dy, dist != 2 && dist != 4);
			}
		}
	};
	finder(3, 3);
	finder(kSize - 4, 3);
	finder(3, kSize - 4);
	// Version 4 has one alignment pattern at (26, 26).
	for (int dy = -2; dy <= 2; ++dy) {
		for (int dx = -2; dx <= 2; ++dx) {
			const int dist = std::max(std::abs(dx), std::abs(dy));
			SetFunc(m, 26 + dx, 26 + dy, dist != 1);
		}
	}
	// Reserve the format information areas.
	DrawFormatBits(m, 0);
}

bool MaskBit(int mask, int x, int y) noexcept {
	const int r = y;
	const int c = x;
	switch (mask) {
	case 0: return ((r + c) % 2) == 0;
	case 1: return (r % 2) == 0;
	case 2: return (c % 3) == 0;
	case 3: return ((r + c) % 3) == 0;
	case 4: return (((r / 2) + (c / 3)) % 2) == 0;
	case 5: return (((r * c) % 2) + ((r * c) % 3)) == 0;
	case 6: return ((((r * c) % 2) + ((r * c) % 3)) % 2) == 0;
	case 7: return ((((r + c) % 2) + ((r * c) % 3)) % 2) == 0;
	default: return false;
	}
}

int PenaltyScore(const Matrix &m) noexcept {
	int result = 0;
	// Rule 1: runs of five or more same-colored modules.
	auto scanRuns = [&](bool vertical) {
		for (int a = 0; a < kSize; ++a) {
			bool runColor = false;
			int runLen = 0;
			for (int b = 0; b < kSize; ++b) {
				const bool color = vertical ? m.mod[b][a] != 0 : m.mod[a][b] != 0;
				if (b > 0 && color == runColor) {
					++runLen;
					if (runLen == 5) result += 3;
					else if (runLen > 5) ++result;
				} else {
					runColor = color;
					runLen = 1;
				}
			}
		}
	};
	scanRuns(false);
	scanRuns(true);
	// Rule 2: 2x2 blocks of the same color.
	for (int y = 0; y < kSize - 1; ++y) {
		for (int x = 0; x < kSize - 1; ++x) {
			const unsigned char c = m.mod[y][x];
			if (c == m.mod[y][x + 1] && c == m.mod[y + 1][x] && c == m.mod[y + 1][x + 1]) {
				result += 3;
			}
		}
	}
	// Rule 3: finder-like patterns in rows and columns.
	static const unsigned char kPat1[11] = { 1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0 };
	static const unsigned char kPat2[11] = { 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1 };
	auto scanFinderLike = [&](bool vertical) {
		for (int a = 0; a < kSize; ++a) {
			for (int b = 0; b <= kSize - 11; ++b) {
				bool m1 = true, m2 = true;
				for (int k = 0; k < 11; ++k) {
					const unsigned char v = vertical ? m.mod[b + k][a] : m.mod[a][b + k];
					if (v != kPat1[k]) m1 = false;
					if (v != kPat2[k]) m2 = false;
				}
				if (m1) result += 40;
				if (m2) result += 40;
			}
		}
	};
	scanFinderLike(false);
	scanFinderLike(true);
	// Rule 4: dark/light balance.
	int dark = 0;
	for (int y = 0; y < kSize; ++y) {
		for (int x = 0; x < kSize; ++x) {
			if (m.mod[y][x]) ++dark;
		}
	}
	const int total = kSize * kSize;
	const int percent = dark * 100 / total;
	const int diff = percent > 50 ? percent - 50 : 50 - percent;
	result += (diff / 5) * 10;
	return result;
}

} // namespace

bool QrCodeEncodeText(const std::string &text, std::vector<unsigned char> &modules, int &size) noexcept {
	// Mode (4 bits) + character count (8 bits for versions 1-9) + bytes.
	const size_t maxBytes = 62;
	if (text.size() > maxBytes) return false;

	std::vector<unsigned char> bitstream;
	bitstream.reserve((kDataCodewords + 1) * 8);
	auto appendBits = [&](unsigned value, int len) {
		for (int i = len - 1; i >= 0; --i) {
			bitstream.push_back(static_cast<unsigned char>((value >> i) & 1));
		}
	};
	appendBits(4, 4);	// byte mode
	appendBits(static_cast<unsigned>(text.size()), 8);
	for (unsigned char c : text) appendBits(c, 8);

	const int capacityBits = kDataCodewords * 8;
	const int terminator = std::min(4, capacityBits - static_cast<int>(bitstream.size()));
	for (int i = 0; i < terminator; ++i) bitstream.push_back(0);
	while (bitstream.size() % 8 != 0) bitstream.push_back(0);

	std::vector<unsigned char> data;
	data.reserve(kDataCodewords);
	for (size_t i = 0; i < bitstream.size(); i += 8) {
		unsigned char b = 0;
		for (int j = 0; j < 8; ++j) b = static_cast<unsigned char>((b << 1) | bitstream[i + j]);
		data.push_back(b);
	}
	static const unsigned char kPad[2] = { 0xEC, 0x11 };
	int padIdx = 0;
	while (static_cast<int>(data.size()) < kDataCodewords) {
		data.push_back(kPad[padIdx]);
		padIdx ^= 1;
	}

	const int dataPerBlock = kDataCodewords / kBlocks;	// 32
	std::vector<std::vector<unsigned char>> dataBlocks(kBlocks);
	std::vector<std::vector<unsigned char>> eccBlocks(kBlocks);
	for (int b = 0; b < kBlocks; ++b) {
		dataBlocks[b].assign(data.begin() + b * dataPerBlock, data.begin() + (b + 1) * dataPerBlock);
	}
	const std::vector<unsigned char> divisor = RsDivisor(kEccCodewords);
	for (int b = 0; b < kBlocks; ++b) {
		eccBlocks[b] = RsRemainder(dataBlocks[b], divisor);
	}

	std::vector<unsigned char> codewords;
	codewords.reserve(static_cast<size_t>(kDataCodewords + kEccCodewords * kBlocks));
	for (int i = 0; i < dataPerBlock; ++i) {
		for (int b = 0; b < kBlocks; ++b) codewords.push_back(dataBlocks[b][i]);
	}
	for (int i = 0; i < kEccCodewords; ++i) {
		for (int b = 0; b < kBlocks; ++b) codewords.push_back(eccBlocks[b][i]);
	}

	Matrix base;
	DrawFunctionPatterns(base);

	// Place codewords in the zigzag pattern, skipping function modules.
	int bitIdx = 0;
	const int totalBits = static_cast<int>(codewords.size()) * 8;
	bool upward = true;
	for (int right = kSize - 1; right >= 1; right -= 2) {
		if (right == 6) right = 5;
		for (int vert = 0; vert < kSize; ++vert) {
			const int y = upward ? (kSize - 1 - vert) : vert;
			for (int j = 0; j < 2; ++j) {
				const int x = right - j;
				if (!base.fn[y][x]) {
					const bool dark = bitIdx < totalBits
						&& ((codewords[static_cast<size_t>(bitIdx >> 3)] >> (7 - (bitIdx & 7))) & 1) != 0;
					base.mod[y][x] = dark ? 1 : 0;
					++bitIdx;
				}
			}
		}
		upward = !upward;
	}

	int bestMask = 0;
	int bestPenalty = 0x7FFFFFFF;
	Matrix best;
	for (int mask = 0; mask < 8; ++mask) {
		Matrix tmp = base;
		for (int y = 0; y < kSize; ++y) {
			for (int x = 0; x < kSize; ++x) {
				if (!tmp.fn[y][x] && MaskBit(mask, x, y)) {
					tmp.mod[y][x] ^= 1;
				}
			}
		}
		DrawFormatBits(tmp, mask);
		const int penalty = PenaltyScore(tmp);
		if (penalty < bestPenalty) {
			bestPenalty = penalty;
			bestMask = mask;
			best = tmp;
		}
	}
	(void)bestMask;

	size = kSize;
	modules.resize(static_cast<size_t>(kSize * kSize));
	for (int y = 0; y < kSize; ++y) {
		for (int x = 0; x < kSize; ++x) {
			modules[static_cast<size_t>(y * kSize + x)] = best.mod[y][x] ? 1 : 0;
		}
	}
	return true;
}
