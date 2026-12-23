// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// QrCode.h - minimal QR Code generator (byte mode, version 4, ECC M)
//======================================================================
#pragma once

#include <string>
#include <vector>

// Encodes UTF-8 text into a QR Code module matrix (row-major, 1 = dark,
// no quiet zone). Returns false when the text exceeds version 4-M capacity.
bool QrCodeEncodeText(const std::string &text, std::vector<unsigned char> &modules, int &size) noexcept;
