// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// PdfRender.cpp - Windows.Data.Pdf based page renderer
//======================================================================
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include "config.h"
#include "PdfRender.h"

#pragma comment(lib, "windowsapp.lib")

namespace {

struct WinRtApartment {
	bool initialized = false;

	WinRtApartment() noexcept {
		try {
			winrt::init_apartment(winrt::apartment_type::multi_threaded);
			initialized = true;
		} catch (...) {
			initialized = false;
		}
	}

	~WinRtApartment() noexcept {
		if (initialized) {
			try {
				winrt::uninit_apartment();
			} catch (...) {
			}
		}
	}
};

std::wstring HResultMessage(const winrt::hresult_error &e) noexcept {
	std::wstring msg = e.message().c_str();
	if (msg.empty()) {
		WCHAR buf[64];
		swprintf_s(buf, ARRAYSIZE(buf), L"0x%08X", static_cast<unsigned>(e.code().value));
		msg = buf;
	}
	return msg;
}

} // namespace

bool PdfRenderPagePng(const std::wstring &path, int pageIndex, int targetWidth,
	int &pageCount, std::vector<BYTE> &png, int &outWidth, int &outHeight,
	std::wstring &error) noexcept {
	pageCount = 0;
	png.clear();
	outWidth = 0;
	outHeight = 0;
	error.clear();

	WinRtApartment apartment;
	if (!apartment.initialized) {
		error = L"Windows Runtime is not available";
		return false;
	}

	try {
		using namespace winrt::Windows::Data::Pdf;
		using namespace winrt::Windows::Storage;
		using namespace winrt::Windows::Storage::Streams;
		using namespace winrt::Windows::Graphics::Imaging;

		auto file = StorageFile::GetFileFromPathAsync(winrt::hstring(path)).get();
		auto doc = PdfDocument::LoadFromFileAsync(file).get();
		const int count = static_cast<int>(doc.PageCount());
		pageCount = count;
		if (pageIndex < 0 || pageIndex >= count) {
			error = L"Page index out of range";
			return false;
		}

		auto page = doc.GetPage(static_cast<uint32_t>(pageIndex));
		const auto size = page.Size();
		const double pageW = (size.Width > 0.0f) ? static_cast<double>(size.Width) : 595.0;
		const double pageH = (size.Height > 0.0f) ? static_cast<double>(size.Height) : 842.0;

		int destW = (targetWidth > 0) ? targetWidth : 1600;
		destW = std::clamp(destW, 400, 3000);
		double scale = static_cast<double>(destW) / pageW;
		int destH = std::max(1, static_cast<int>(std::lround(pageH * scale)));
		const int maxDim = 3600;
		if (destW > maxDim || destH > maxDim) {
			const double s = std::min(static_cast<double>(maxDim) / destW,
				static_cast<double>(maxDim) / destH);
			destW = std::max(1, static_cast<int>(std::lround(destW * s)));
			destH = std::max(1, static_cast<int>(std::lround(destH * s)));
		} else if (destH > maxDim) {
			const double s = static_cast<double>(maxDim) / destH;
			destW = std::max(1, static_cast<int>(std::lround(destW * s)));
			destH = maxDim;
		}

		PdfPageRenderOptions options;
		options.BitmapEncoderId(BitmapEncoder::PngEncoderId());
		options.DestinationWidth(static_cast<uint32_t>(destW));
		options.DestinationHeight(static_cast<uint32_t>(destH));
		winrt::Windows::UI::Color bg;
		bg.A = 255;
		bg.R = 255;
		bg.G = 255;
		bg.B = 255;
		options.BackgroundColor(bg);

		InMemoryRandomAccessStream stream;
		page.RenderToStreamAsync(stream, options).get();
		const uint64_t byteCount = stream.Size();
		if (byteCount == 0 || byteCount > 64ULL * 1024ULL * 1024ULL) {
			error = L"Rendered PDF page is empty";
			return false;
		}

		DataReader reader(stream.GetInputStreamAt(0));
		const uint32_t loaded = reader.LoadAsync(static_cast<uint32_t>(byteCount)).get();
		if (loaded == 0) {
			error = L"Could not read rendered PDF page";
			return false;
		}
		png.resize(loaded);
		reader.ReadBytes(winrt::array_view<uint8_t>(png.data(), png.data() + loaded));
		outWidth = destW;
		outHeight = destH;
		return true;
	} catch (const winrt::hresult_error &e) {
		error = HResultMessage(e);
		return false;
	} catch (...) {
		error = L"Unknown error while rendering PDF";
		return false;
	}
}
