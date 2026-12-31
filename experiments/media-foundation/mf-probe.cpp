// Experimental local-file decoder probe. No network, DRM, or TinyDroid changes.
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <cwchar>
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

// Direct synchronous Microsoft H.264 MFT; Source Reader is demux-only.
static constexpr GUID decoderClsid = {0x62ce7e72, 0x4c71, 0x4d20, {0xb1,0x5d,0x45,0x28,0x31,0xa8,0x7d,0x9d}};
struct DirectProbe {
    ComPtr<IMFTransform> decoder;
    UINT32 expectedWidth = 0, expectedHeight = 0;
    unsigned packets = 0, samples = 0, interlaced = 0, progressive = 0, changes = 0;
    unsigned timestamps = 0, backwards = 0;
    unsigned long long bytes = 0;
    LONGLONG last = 0;
    const char* step = "initialization";

    HRESULT negotiate() {
        step = "negotiate NV12";
        for (DWORD i = 0; i < 128; ++i) {
            ComPtr<IMFMediaType> t;
            HRESULT hr = decoder->GetOutputAvailableType(0, i, t.GetAddressOf());
            if (FAILED(hr)) return hr;
            GUID subtype{};
            if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &subtype)) || !IsEqualGUID(subtype, MFVideoFormat_NV12)) continue;
            hr = decoder->SetOutputType(0, t.Get(), 0);
            if (SUCCEEDED(hr)) { describe("MFT output NV12", t.Get()); return S_OK; }
        }
        return MF_E_INVALIDMEDIATYPE;
    }

    HRESULT collect(IMFSample* sample) {
        step = "validate decoded NV12 sample";
        ComPtr<IMFMediaType> type;
        HRESULT hr = decoder->GetOutputCurrentType(0, type.GetAddressOf());
        if (FAILED(hr)) return hr;
        UINT32 w = 0, h = 0;
        GUID subtype{};
        if (FAILED(hr = type->GetGUID(MF_MT_SUBTYPE, &subtype))) return hr;
        if (!IsEqualGUID(subtype, MFVideoFormat_NV12)) return MF_E_INVALIDMEDIATYPE;
        if (FAILED(hr = MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h))) return hr;
        // H.264 may report coded height (1088) instead of visible height (1080).
        if (w != expectedWidth || (h != expectedHeight && h != ((expectedHeight + 15) & ~15u))) return MF_E_INVALIDMEDIATYPE;
        DWORD len = 0;
        if (FAILED(hr = sample->GetTotalLength(&len))) return hr;
        if (len < static_cast<unsigned long long>(expectedWidth) * expectedHeight * 3 / 2) return E_FAIL;
        ++samples;
        bytes += len;
        LONGLONG pts = 0;
        if (SUCCEEDED(sample->GetSampleTime(&pts))) {
            if (timestamps && pts < last) ++backwards;
            last = pts;
            ++timestamps;
        }
        UINT32 flag = 0;
        if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_Interlaced, &flag))) {
            if (flag) ++interlaced; else ++progressive;
        }
        return S_OK;
    }

    HRESULT pull() {
        for (unsigned i = 0; i < 5000; ++i) {
            step = "GetOutputStreamInfo";
            MFT_OUTPUT_STREAM_INFO info{};
            HRESULT hr = decoder->GetOutputStreamInfo(0, &info);
            if (FAILED(hr)) return hr;
            ComPtr<IMFSample> supplied;
            if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                step = "allocate output sample";
                ComPtr<IMFMediaBuffer> buffer;
                if (FAILED(hr = MFCreateSample(supplied.GetAddressOf()))) return hr;
                if (FAILED(hr = MFCreateAlignedMemoryBuffer(info.cbSize, info.cbAlignment ? info.cbAlignment - 1 : 0, buffer.GetAddressOf()))) return hr;
                if (FAILED(hr = supplied->AddBuffer(buffer.Get()))) return hr;
            }
            MFT_OUTPUT_DATA_BUFFER out{};
            out.pSample = supplied.Get();
            DWORD status = 0;
            step = "ProcessOutput";
            hr = decoder->ProcessOutput(0, 1, &out, &status);
            ComPtr<IMFSample> returned;
            if (out.pSample && out.pSample != supplied.Get()) returned.Attach(out.pSample);
            if (out.pEvents) out.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                ++changes;
                if (FAILED(hr = negotiate())) return hr;
                continue;
            }
            if (FAILED(hr)) return hr;
            if (out.pSample && (out.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) != MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) {
                if (FAILED(hr = collect(out.pSample))) return hr;
            }
        }
        step = "output loop limit";
        return E_FAIL;
    }

    HRESULT feed(IMFSample* sample) {
        step = "validate Annex B packet";
        ComPtr<IMFMediaBuffer> buffer;
        HRESULT hr = sample->ConvertToContiguousBuffer(buffer.GetAddressOf());
        if (FAILED(hr)) return hr;
        BYTE* p = nullptr;
        DWORD n = 0;
        if (FAILED(hr = buffer->Lock(&p, nullptr, &n))) return hr;
        const bool annexB = n >= 4 && p[0] == 0 && p[1] == 0 && (p[2] == 1 || (p[2] == 0 && p[3] == 1));
        buffer->Unlock();
        if (!annexB) return MF_E_INVALIDMEDIATYPE;
        for (unsigned i = 0; i < 8; ++i) {
            step = "ProcessInput";
            hr = decoder->ProcessInput(0, sample, 0);
            if (hr == MF_E_NOTACCEPTING) {
                if (FAILED(hr = pull())) return hr;
                continue;
            }
            if (FAILED(hr)) return hr;
            ++packets;
            return pull();
        }
        step = "input retry limit";
        return E_FAIL;
    }

    HRESULT run(const wchar_t* path) {
        constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        HRESULT hr;
        ComPtr<IMFAttributes> attrs;
        ComPtr<IMFSourceReader> reader;
        ComPtr<IMFMediaType> native, actual;
        step = "create demux-only reader";
        if (FAILED(hr = MFCreateAttributes(attrs.GetAddressOf(), 2))) return hr;
        if (FAILED(hr = attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE))) return hr;
        if (FAILED(hr = MFCreateSourceReaderFromURL(path, attrs.Get(), reader.GetAddressOf()))) return hr;
        if (FAILED(hr = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE))) return hr;
        if (FAILED(hr = reader->SetStreamSelection(video, TRUE))) return hr;
        if (FAILED(hr = reader->GetNativeMediaType(video, 0, native.GetAddressOf()))) return hr;
        if (FAILED(hr = reader->SetCurrentMediaType(video, nullptr, native.Get()))) return hr;
        if (FAILED(hr = reader->GetCurrentMediaType(video, actual.GetAddressOf()))) return hr;
        GUID subtype{};
        if (FAILED(hr = actual->GetGUID(MF_MT_SUBTYPE, &subtype))) return hr;
        if (!IsEqualGUID(subtype, MFVideoFormat_H264)) return MF_E_INVALIDMEDIATYPE;
        if (FAILED(hr = MFGetAttributeSize(actual.Get(), MF_MT_FRAME_SIZE, &expectedWidth, &expectedHeight))) return hr;
        describe("demux output H264", actual.Get());

        step = "create Microsoft H264 decoder MFT";
        if (FAILED(hr = CoCreateInstance(decoderClsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(decoder.GetAddressOf())))) return hr;
        step = "SetInputType H264";
        if (FAILED(hr = decoder->SetInputType(0, actual.Get(), 0))) return hr;
        if (FAILED(hr = negotiate())) return hr;
        step = "start streaming";
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0))) return hr;
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) return hr;
        bool eos = false;
        for (unsigned i = 0; i < 5000; ++i) {
            ComPtr<IMFSample> sample;
            DWORD flags = 0;
            LONGLONG pts = 0;
            step = "read compressed sample";
            if (FAILED(hr = reader->ReadSample(video, 0, nullptr, &flags, &pts, sample.GetAddressOf()))) return hr;
            if (flags & MF_SOURCE_READERF_ERROR) return E_FAIL;
            if (sample && FAILED(hr = feed(sample.Get()))) return hr;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { eos = true; break; }
        }
        if (!eos) return E_FAIL;
        step = "drain MFT";
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0))) return hr;
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0))) return hr;
        if (FAILED(hr = pull())) return hr;
        step = "end streaming";
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0))) return hr;
        return S_OK;
    }
};
static int directProbe(const wchar_t* path) {
    DirectProbe p;
    std::cout << "mode=direct IMFTransform; no D3D manager; Annex B input\n";
    HRESULT hr = p.run(path);
    if (FAILED(hr)) return failure(p.step, hr);
    std::cout << "packets=" << p.packets << " samples=" << p.samples << " bytes=" << p.bytes
              << " marked_interlaced=" << p.interlaced << " marked_progressive=" << p.progressive
              << " timestamps=" << p.timestamps << " backwards=" << p.backwards
              << " stream_changes=" << p.changes << "\n";
    if (p.packets != 60 || p.samples != 60 || p.timestamps != p.samples || p.backwards)
        return failure("unexpected sample count or timestamps", E_FAIL);
    std::cout << "PASS direct H264 packet decode to NV12\n";
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 && !(argc == 3 && std::wcscmp(argv[1], L"--reader") == 0)) { std::cerr << "Usage: mf-probe.exe [--reader] local-file.mp4\n"; return 2; }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) return failure("CoInitializeEx", hr);
    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) { CoUninitialize(); return failure("MFStartup", hr); }
    int result = argc == 3 ? probe(argv[2]) : directProbe(argv[1]);
    MFShutdown();
    CoUninitialize();
    return result;
}
