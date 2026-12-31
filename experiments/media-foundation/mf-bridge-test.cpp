// Test the byte-oriented DLL ABI with clear synthetic H.264.
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <iostream>
#include <vector>
#include "mf-bridge.h"
using Microsoft::WRL::ComPtr;
struct Report {
    uint32_t w = 0, h = 0, count = 0, interlaced = 0, backwards = 0;
    int64_t last = 0;
    uint64_t digest = 0;
};
static int TD_MF_CALL frame(void* user, const uint8_t* y, const uint8_t* uv,
    uint32_t w, uint32_t h, uint32_t vw, uint32_t vh, int64_t pts,
    uint32_t interlaced, uint32_t bottom) {
    auto& r = *static_cast<Report*>(user);
    if (!y || !uv || w != r.w || vw != r.w || vh != r.h || h < vh || h > vh+16) return 1;
    if (r.count && pts < r.last) ++r.backwards;
    ++r.count; r.last = pts; r.interlaced += interlaced != 0;
    r.digest = r.digest * 131 + y[(vh-1)*w] + uv[(vh/2-1)*w] + uv[1] + bottom;
    return 0;
}
static HRESULT run(const wchar_t* path) {
    constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    HRESULT hr;
    ComPtr<IMFAttributes> attrs;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    if (td_mf_version() != 1) return E_FAIL;
    if (FAILED(hr = MFCreateAttributes(attrs.GetAddressOf(), 1))) return hr;
    if (FAILED(hr = attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE))) return hr;
    if (FAILED(hr = MFCreateSourceReaderFromURL(path, attrs.Get(), reader.GetAddressOf()))) return hr;
    if (FAILED(hr = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE))) return hr;
    if (FAILED(hr = reader->SetStreamSelection(video, TRUE))) return hr;
    if (FAILED(hr = reader->GetNativeMediaType(video, 0, type.GetAddressOf()))) return hr;
    if (FAILED(hr = reader->SetCurrentMediaType(video, nullptr, type.Get()))) return hr;
    Report report;
    if (FAILED(hr = MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &report.w, &report.h))) return hr;
    UINT32 n = 0;
    if (FAILED(hr = type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &n))) return hr;
    if (!n || n > 65536) return E_FAIL;
    std::vector<uint8_t> csd(n);
    if (FAILED(hr = type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, csd.data(), n, nullptr))) return hr;
    void* session = nullptr;
    hr = td_mf_open(report.w, report.h, csd.data(), n, &session);
    if (FAILED(hr)) { std::cerr << "open failed\n"; return hr; }
    unsigned packets = 0;
    bool eos = false;
    for (unsigned i = 0; i < 5000; ++i) {
        ComPtr<IMFSample> s;
        DWORD flags = 0;
        LONGLONG pts = 0;
        if (FAILED(hr = reader->ReadSample(video, 0, nullptr, &flags, &pts, s.GetAddressOf()))) break;
        if (flags & MF_SOURCE_READERF_ERROR) { hr = E_FAIL; break; }
        if (s) {
            ComPtr<IMFMediaBuffer> b;
            if (FAILED(hr = s->ConvertToContiguousBuffer(b.GetAddressOf()))) break;
            BYTE* p = nullptr;
            DWORD size = 0;
            if (FAILED(hr = b->Lock(&p, nullptr, &size))) break;
            hr = td_mf_push(session, p, size, pts / 10, frame, &report);
            b->Unlock();
            if (FAILED(hr)) { std::cerr << "push failed at packet " << packets << "\n"; break; }
            ++packets;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { eos = true; break; }
    }
    if (SUCCEEDED(hr)) hr = eos ? td_mf_drain(session, frame, &report) : E_FAIL;
    HRESULT close = td_mf_close(session);
    if (FAILED(hr)) return hr;
    if (FAILED(close)) return close;
    std::cout << "ABI packets=" << packets << " frames=" << report.count << " interlaced="
        << report.interlaced << " backwards=" << report.backwards << " digest=" << report.digest << "\n";
    if (packets != 60 || report.count != 60 || report.backwards || !report.digest) return E_FAIL;
    std::cout << "PASS bridge ABI\n";
    return S_OK;
}
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) return 1;
    hr = MFStartup(MF_VERSION);
    if (SUCCEEDED(hr)) { hr = run(argv[1]); MFShutdown(); }
    CoUninitialize();
    if (FAILED(hr)) { std::cerr << "FAIL HRESULT=0x" << std::hex << static_cast<unsigned long>(hr) << "\n"; return 1; }
    return 0;
}
