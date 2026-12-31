// Experimental local-file decoder probe. No network, DRM, or TinyDroid changes.
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <iostream>
#include <chrono>
using Microsoft::WRL::ComPtr;

static int failure(const char* step, HRESULT hr) {
    std::cerr << "FAIL " << step << " HRESULT=0x" << std::hex
              << static_cast<unsigned long>(hr) << std::dec << "\n";
    return 1;
}
static const char* interlace(UINT32 mode) {
    switch (mode) {
    case MFVideoInterlace_Progressive: return "progressive";
    case MFVideoInterlace_FieldInterleavedUpperFirst: return "interleaved upper first";
    case MFVideoInterlace_FieldInterleavedLowerFirst: return "interleaved lower first";
    case MFVideoInterlace_FieldSingleUpper: return "single upper";
    case MFVideoInterlace_FieldSingleLower: return "single lower";
    case MFVideoInterlace_MixedInterlaceOrProgressive: return "mixed";
    default: return "unknown";
    }
}
static void describe(const char* name, IMFMediaType* type) {
    UINT32 w = 0, h = 0, n = 0, d = 0, mode = 0;
    MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &n, &d);
    type->GetUINT32(MF_MT_INTERLACE_MODE, &mode);
    std::cout << name << ": " << w << "x" << h << " fps=" << n << "/" << d
              << " interlace=" << interlace(mode) << " (" << mode << ")\n";
}
static int probe(const wchar_t* path) {
    constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    ComPtr<IMFAttributes> attrs;
    HRESULT hr = MFCreateAttributes(attrs.GetAddressOf(), 2);
    if (FAILED(hr)) return failure("MFCreateAttributes", hr);
    hr = attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
    if (FAILED(hr)) return failure("disable hardware transforms", hr);
    ComPtr<IMFSourceReader> reader;
    hr = MFCreateSourceReaderFromURL(path, attrs.Get(), reader.GetAddressOf());
    if (FAILED(hr)) return failure("MFCreateSourceReaderFromURL", hr);
    hr = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(hr)) return failure("disable streams", hr);
    hr = reader->SetStreamSelection(video, TRUE);
    if (FAILED(hr)) return failure("select video", hr);

    ComPtr<IMFMediaType> native;
    hr = reader->GetNativeMediaType(video, 0, native.GetAddressOf());
    if (FAILED(hr)) return failure("GetNativeMediaType", hr);
    GUID subtype{};
    hr = native->GetGUID(MF_MT_SUBTYPE, &subtype);
    if (FAILED(hr)) return failure("native subtype", hr);
    if (!IsEqualGUID(subtype, MFVideoFormat_H264)) return failure("not H264", MF_E_INVALIDMEDIATYPE);
    describe("input H264", native.Get());

    ComPtr<IMFMediaType> requested;
    hr = MFCreateMediaType(requested.GetAddressOf());
    if (FAILED(hr)) return failure("MFCreateMediaType", hr);
    hr = requested->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (FAILED(hr)) return failure("major type", hr);
    hr = requested->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (FAILED(hr)) return failure("request NV12", hr);
    hr = reader->SetCurrentMediaType(video, nullptr, requested.Get());
    if (FAILED(hr)) return failure("SetCurrentMediaType NV12", hr);

    ComPtr<IMFMediaType> output;
    hr = reader->GetCurrentMediaType(video, output.GetAddressOf());
    if (FAILED(hr)) return failure("GetCurrentMediaType", hr);
    hr = output->GetGUID(MF_MT_SUBTYPE, &subtype);
    if (FAILED(hr)) return failure("output subtype", hr);
    if (!IsEqualGUID(subtype, MFVideoFormat_NV12)) return failure("not NV12", MF_E_INVALIDMEDIATYPE);
    describe("output NV12", output.Get());

    unsigned samples = 0, markedInterlaced = 0, markedProgressive = 0;
    unsigned long long bytes = 0;
    bool eos = false;
    auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 5000; ++i) {
        DWORD flags = 0;
        LONGLONG pts = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(video, 0, nullptr, &flags, &pts, sample.GetAddressOf());
        if (FAILED(hr)) return failure("ReadSample", hr);
        if (flags & MF_SOURCE_READERF_ERROR) return failure("reader error flag", E_FAIL);
        if (sample) {
            DWORD length = 0;
            hr = sample->GetTotalLength(&length);
            if (FAILED(hr) || !length) return failure("empty/invalid sample", FAILED(hr) ? hr : E_FAIL);
            ++samples;
            bytes += length;
            UINT32 flag = 0;
            if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_Interlaced, &flag))) {
                if (flag) ++markedInterlaced; else ++markedProgressive;
            }
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { eos = true; break; }
    }
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::cout << "samples=" << samples << " bytes=" << bytes
              << " marked_interlaced=" << markedInterlaced
              << " marked_progressive=" << markedProgressive
              << " elapsed_ms=" << ms << " eos=" << eos << "\n";
    if (!eos || samples < 30) return failure("incomplete decode", E_FAIL);
    std::cout << "PASS decoded NV12 samples\n";
    return 0;
}
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) { std::cerr << "Usage: mf-probe.exe local-file.mp4\n"; return 2; }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) return failure("CoInitializeEx", hr);
    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) { CoUninitialize(); return failure("MFStartup", hr); }
    int result = probe(argv[1]);
    MFShutdown();
    CoUninitialize();
    return result;
}
