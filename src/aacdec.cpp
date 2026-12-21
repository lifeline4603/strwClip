#include "aacdec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>

#include <cstdio>
#include <cstring>

static const GUID kClsidAacDecoder = { 0x32d186a7, 0x218f, 0x4c75, { 0x88, 0x76, 0xdd, 0x77, 0x27, 0x3a, 0x89, 0x99 } };

namespace {
bool drain(IMFTransform* mft, std::vector<int16_t>& pcm, DWORD bufSize, bool provides) {
    for (;;) {
        IMFSample* sample = nullptr;
        if (!provides) {
            IMFMediaBuffer* b = nullptr;
            if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(bufSize, &b))) { if (sample) sample->Release(); return false; }
            sample->AddBuffer(b);
            b->Release();
        }
        MFT_OUTPUT_DATA_BUFFER ob{};
        ob.pSample = sample;
        DWORD status = 0;
        HRESULT hr = mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { if (ob.pSample) ob.pSample->Release(); return true; }
        if (FAILED(hr)) { if (ob.pSample) ob.pSample->Release(); return false; }
        IMFMediaBuffer* cb = nullptr;
        if (SUCCEEDED(ob.pSample->ConvertToContiguousBuffer(&cb))) {
            BYTE* p = nullptr; DWORD len = 0;
            if (SUCCEEDED(cb->Lock(&p, nullptr, &len))) {
                const int16_t* s = reinterpret_cast<const int16_t*>(p);
                pcm.insert(pcm.end(), s, s + len / 2);
                cb->Unlock();
            }
            cb->Release();
        }
        ob.pSample->Release();
    }
}
}

bool decodeAac(const std::vector<std::vector<uint8_t>>& frames, const std::vector<uint8_t>& asc, int channels,
               std::vector<int16_t>& pcm) {
    pcm.clear();
    static bool started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    if (!started) return false;
    IMFTransform* mft = nullptr;
    if (FAILED(CoCreateInstance(kClsidAacDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft)))) return false;

    std::vector<uint8_t> ud(12, 0);
    ud[2] = 0xFE;
    ud.insert(ud.end(), asc.begin(), asc.end());
    IMFMediaType* in = nullptr;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    in->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    in->SetBlob(MF_MT_USER_DATA, ud.data(), (UINT32)ud.size());
    HRESULT hr = mft->SetInputType(0, in, 0);
    in->Release();
    IMFMediaType* out = nullptr;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    out->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, (UINT32)(2 * channels));
    out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(2 * channels * 48000));
    if (SUCCEEDED(hr)) hr = mft->SetOutputType(0, out, 0);
    out->Release();
    if (FAILED(hr)) { fprintf(stderr, "[error] AAC decoder types (0x%08lX)\n", (unsigned long)hr); mft->Release(); return false; }

    MFT_OUTPUT_STREAM_INFO si{};
    mft->GetOutputStreamInfo(0, &si);
    const bool provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    const DWORD bufSize = si.cbSize ? si.cbSize : 1024 * 2 * channels * 2;
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    pcm.reserve(frames.size() * 1024 * channels);

    bool ok = true;
    for (size_t i = 0; i < frames.size() && ok; ++i) {
        IMFMediaBuffer* b = nullptr;
        if (FAILED(MFCreateMemoryBuffer((DWORD)frames[i].size(), &b))) { ok = false; break; }
        BYTE* p = nullptr;
        b->Lock(&p, nullptr, nullptr);
        memcpy(p, frames[i].data(), frames[i].size());
        b->Unlock();
        b->SetCurrentLength((DWORD)frames[i].size());
        IMFSample* s = nullptr;
        MFCreateSample(&s);
        s->AddBuffer(b);
        b->Release();
        s->SetSampleTime((LONGLONG)i * 1024 * 10'000'000 / 48000);
        s->SetSampleDuration(1024LL * 10'000'000 / 48000);
        hr = mft->ProcessInput(0, s, 0);
        if (hr == MF_E_NOTACCEPTING) { ok = drain(mft, pcm, bufSize, provides); hr = mft->ProcessInput(0, s, 0); }
        s->Release();
        if (FAILED(hr)) { ok = false; break; }
        ok = drain(mft, pcm, bufSize, provides);
    }
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (ok) drain(mft, pcm, bufSize, provides);
    mft->Release();
    return ok;
}
