#define TD_MF_EXPORT
#include "mf-bridge.h"
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <memory>
#include <vector>
#include <limits>
#include <cstring>
using Microsoft::WRL::ComPtr;
static constexpr GUID decoderClsid = {0x62ce7e72, 0x4c71, 0x4d20, {0xb1,0x5d,0x45,0x28,0x31,0xa8,0x7d,0x9d}};

struct Session {
    DWORD owner = GetCurrentThreadId();
    bool com = false, mf = false, ended = false, failed = false;
    ComPtr<IMFTransform> decoder;
    UINT32 expectedWidth = 0, expectedHeight = 0;
    const char* step = "";
    td_mf_frame_fn callback = nullptr;
    void* user = nullptr;

    ~Session() {
        if (decoder) decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        decoder.Reset();
        if (mf) MFShutdown();
        if (com) CoUninitialize();
    }

    HRESULT open(UINT32 w, UINT32 h, const BYTE* csd, UINT32 n) {
        if (!w || !h || w > 4096 || h > 4096 || (w | h) & 1 || n > 65536 || (n && !csd))
            return E_INVALIDARG;
        expectedWidth = w; expectedHeight = h;
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return hr;
        com = SUCCEEDED(hr);
        if (FAILED(hr = MFStartup(MF_VERSION))) return hr;
        mf = true;
        if (FAILED(hr = CoCreateInstance(decoderClsid, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(decoder.GetAddressOf())))) return hr;
        ComPtr<IMFMediaType> t;
        if (FAILED(hr = MFCreateMediaType(t.GetAddressOf()))) return hr;
        if (FAILED(hr = t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))) return hr;
        if (FAILED(hr = t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264))) return hr;
        if (FAILED(hr = MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, w, h))) return hr;
        if (FAILED(hr = t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive))) return hr;
        if (n && FAILED(hr = t->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, csd, n))) return hr;
        if (FAILED(hr = decoder->SetInputType(0, t.Get(), 0))) return hr;
        if (FAILED(hr = negotiate())) return hr;
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0))) return hr;
        return decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    }

    HRESULT negotiate() {
        step = "negotiate NV12";
        for (DWORD i = 0; i < 128; ++i) {
            ComPtr<IMFMediaType> t;
            HRESULT hr = decoder->GetOutputAvailableType(0, i, t.GetAddressOf());
            if (FAILED(hr)) return hr;
            GUID subtype{};
            if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &subtype)) || !IsEqualGUID(subtype, MFVideoFormat_NV12)) continue;
            hr = decoder->SetOutputType(0, t.Get(), 0);
            if (SUCCEEDED(hr)) { return S_OK; }
        }
        return MF_E_INVALIDMEDIATYPE;
    }


    HRESULT collect(IMFSample* sample) {
        ComPtr<IMFMediaType> t;
        HRESULT hr = decoder->GetOutputCurrentType(0, t.GetAddressOf());
        if (FAILED(hr)) return hr;
        UINT32 w = 0, h = 0;
        GUID subtype{};
        if (FAILED(hr = t->GetGUID(MF_MT_SUBTYPE, &subtype))) return hr;
        if (!IsEqualGUID(subtype, MFVideoFormat_NV12)) return MF_E_INVALIDMEDIATYPE;
        if (FAILED(hr = MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h))) return hr;
        if (w != expectedWidth || (h != expectedHeight && h != ((expectedHeight + 15) & ~15u))) return MF_E_INVALIDMEDIATYPE;
        LONGLONG pts = 0;
        if (FAILED(hr = sample->GetSampleTime(&pts))) return hr;
        UINT32 interlaced = 0, bottom = 0;
        sample->GetUINT32(MFSampleExtension_Interlaced, &interlaced);
        sample->GetUINT32(MFSampleExtension_BottomFieldFirst, &bottom);
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(hr = sample->ConvertToContiguousBuffer(buffer.GetAddressOf()))) return hr;
        ComPtr<IMF2DBuffer> twoD;
        const DWORD ysize = w * h;
        const DWORD needed = ysize + ysize / 2;
        if (SUCCEEDED(buffer.As(&twoD))) {
            DWORD contiguous = 0;
            if (FAILED(hr = twoD->GetContiguousLength(&contiguous))) return hr;
            if (contiguous != needed) return MF_E_INVALIDMEDIATYPE;
            std::vector<BYTE> packed(contiguous);
            if (FAILED(hr = twoD->ContiguousCopyTo(packed.data(), contiguous))) return hr;
            return callback(user, packed.data(), packed.data() + ysize, w, h,
                expectedWidth, expectedHeight, pts / 10, interlaced, bottom) ? E_ABORT : S_OK;
        }
        // With no 2D interface, accept only an exactly packed, positive-stride buffer.
        UINT32 stride = 0;
        if (SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) && stride != w) return MF_E_INVALIDMEDIATYPE;
        BYTE* p = nullptr;
        DWORD len = 0;
        if (FAILED(hr = buffer->Lock(&p, nullptr, &len))) return hr;
        if (len != needed) { buffer->Unlock(); return MF_E_INVALIDMEDIATYPE; }
        int result = callback(user, p, p + ysize, w, h, expectedWidth, expectedHeight,
            pts / 10, interlaced, bottom);
        buffer->Unlock();
        return result ? E_ABORT : S_OK;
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
            
            return pull();
        }
        step = "input retry limit";
        return E_FAIL;
    }


    HRESULT push(const BYTE* data, UINT32 size, int64_t pts) {
        if (!data || !size || size > 16u*1024*1024 || pts > INT64_MAX/10 || pts < INT64_MIN/10)
            return E_INVALIDARG;
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> b;
        HRESULT hr = MFCreateSample(sample.GetAddressOf());
        if (FAILED(hr)) return hr;
        if (FAILED(hr = MFCreateMemoryBuffer(size, b.GetAddressOf()))) return hr;
        BYTE* dest = nullptr;
        if (FAILED(hr = b->Lock(&dest, nullptr, nullptr))) return hr;
        std::memcpy(dest, data, size);
        b->Unlock();
        if (FAILED(hr = b->SetCurrentLength(size))) return hr;
        if (FAILED(hr = sample->AddBuffer(b.Get()))) return hr;
        if (FAILED(hr = sample->SetSampleTime(pts * 10))) return hr;
        return feed(sample.Get());
    }
    HRESULT drain() {
        HRESULT hr = decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        if (FAILED(hr)) return hr;
        if (FAILED(hr = decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0))) return hr;
        return pull();
    }
};
extern "C" uint32_t TD_MF_CALL td_mf_version() { return 1; }
extern "C" int32_t TD_MF_CALL td_mf_open(uint32_t w, uint32_t h, const uint8_t* csd, uint32_t n, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    try {
        auto p = std::make_unique<Session>();
        HRESULT hr = p->open(w,h,csd,n);
        if (SUCCEEDED(hr)) *out = p.release();
        return hr;
    } catch (...) { return E_OUTOFMEMORY; }
}
extern "C" int32_t TD_MF_CALL td_mf_push(void* session, const uint8_t* data, uint32_t size,
    int64_t pts, td_mf_frame_fn cb, void* user) {
    auto* p = static_cast<Session*>(session);
    if (!p || !cb) return E_POINTER;
    if (p->owner != GetCurrentThreadId()) return RPC_E_WRONG_THREAD;
    if (p->ended || p->failed) return MF_E_NOTACCEPTING;
    p->callback = cb; p->user = user;
    HRESULT hr;
    try { hr = p->push(data,size,pts); } catch (...) { hr = E_OUTOFMEMORY; }
    p->callback = nullptr; p->user = nullptr;
    p->failed = FAILED(hr);
    return hr;
}
extern "C" int32_t TD_MF_CALL td_mf_drain(void* session, td_mf_frame_fn cb, void* user) {
    auto* p = static_cast<Session*>(session);
    if (!p || !cb) return E_POINTER;
    if (p->owner != GetCurrentThreadId()) return RPC_E_WRONG_THREAD;
    if (p->ended || p->failed) return MF_E_NOTACCEPTING;
    p->callback = cb; p->user = user;
    HRESULT hr;
    try { hr = p->drain(); } catch (...) { hr = E_OUTOFMEMORY; }
    p->callback = nullptr; p->user = nullptr;
    p->ended = true;
    return hr;
}
extern "C" int32_t TD_MF_CALL td_mf_close(void* session) {
    auto* p = static_cast<Session*>(session);
    if (!p) return E_POINTER;
    if (p->owner != GetCurrentThreadId()) return RPC_E_WRONG_THREAD;
    delete p;
    return S_OK;
}
