#include "aac.h"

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
#include <wmcodecdsp.h>

#include <cstdio>
#include <cstring>

static const GUID kClsidAacEncoder = { 0x93af0c51, 0x2275, 0x45d2, { 0xa3, 0x5b, 0xf2, 0xba, 0x21, 0xca, 0xed, 0x00 } };

// Windows' decoder drops the priming frame itself
int AacEncoder::delay() { return 1024; }

AacEncoder::~AacEncoder() {
    if (mft_) mft_->Release();
}

bool AacEncoder::init(int channels, int bitrate) {
    channels_ = channels;
    bitrate_ = bitrate;
    static bool started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    if (!started) { fprintf(stderr, "[error] Media Foundation unavailable (Windows N without the Media Feature Pack?)\n"); return false; }

    HRESULT hr = CoCreateInstance(kClsidAacEncoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_));
    if (FAILED(hr)) { fprintf(stderr, "[error] AAC encoder not available (0x%08lX)\n", (unsigned long)hr); return false; }

    IMFMediaType* out = nullptr;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kSampleRate);
    out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(bitrate / 8));
    out->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    out->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    hr = mft_->SetOutputType(0, out, 0);
    out->Release();
    if (FAILED(hr)) { fprintf(stderr, "[error] AAC encoder output type (0x%08lX)\n", (unsigned long)hr); return false; }

    IMFMediaType* in = nullptr;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kSampleRate);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, (UINT32)(2 * channels));
    in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(2 * channels * kSampleRate));
    hr = mft_->SetInputType(0, in, 0);
    in->Release();
    if (FAILED(hr)) { fprintf(stderr, "[error] AAC encoder input type (0x%08lX)\n", (unsigned long)hr); return false; }

    MFT_OUTPUT_STREAM_INFO si{};
    mft_->GetOutputStreamInfo(0, &si);
    providesSamples_ = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outBufSize_ = si.cbSize ? si.cbSize : 8192;

    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

std::vector<uint8_t> AacEncoder::audioSpecificConfig() const {
    uint16_t v = (uint16_t)((2 << 11) | (3 << 7) | (channels_ << 3));
    return { (uint8_t)(v >> 8), (uint8_t)v };
}

bool AacEncoder::drain(const std::function<void(std::vector<uint8_t>&&)>& sink) {
    for (;;) {
        IMFSample* sample = nullptr;
        if (!providesSamples_) {
            IMFMediaBuffer* buf = nullptr;
            if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(outBufSize_, &buf))) {
                if (sample) sample->Release();
                return false;
            }
            sample->AddBuffer(buf);
            buf->Release();
        }
        MFT_OUTPUT_DATA_BUFFER ob{};
        ob.pSample = sample;
        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { if (ob.pSample) ob.pSample->Release(); return true; }
        if (FAILED(hr)) { if (ob.pSample) ob.pSample->Release(); return false; }

        IMFMediaBuffer* cb = nullptr;
        if (SUCCEEDED(ob.pSample->ConvertToContiguousBuffer(&cb))) {
            BYTE* p = nullptr; DWORD len = 0;
            if (SUCCEEDED(cb->Lock(&p, nullptr, &len))) {
                if (len) sink(std::vector<uint8_t>(p, p + len));
                cb->Unlock();
            }
            cb->Release();
        }
        ob.pSample->Release();
    }
}

bool AacEncoder::encode(const int16_t* pcm, size_t frames, const std::function<void(std::vector<uint8_t>&&)>& sink) {
    if (!mft_ || frames == 0) return mft_ != nullptr;
    const DWORD bytes = (DWORD)(frames * channels_ * 2);
    IMFMediaBuffer* buf = nullptr;
    if (FAILED(MFCreateMemoryBuffer(bytes, &buf))) return false;
    BYTE* p = nullptr;
    buf->Lock(&p, nullptr, nullptr);
    memcpy(p, pcm, bytes);
    buf->Unlock();
    buf->SetCurrentLength(bytes);

    IMFSample* s = nullptr;
    MFCreateSample(&s);
    s->AddBuffer(buf);
    buf->Release();
    s->SetSampleTime(inputPos_ * 10'000'000 / kSampleRate);
    s->SetSampleDuration((LONGLONG)frames * 10'000'000 / kSampleRate);
    inputPos_ += (int64_t)frames;

    HRESULT hr = mft_->ProcessInput(0, s, 0);
    if (hr == MF_E_NOTACCEPTING) {
        if (!drain(sink)) { s->Release(); return false; }
        hr = mft_->ProcessInput(0, s, 0);
    }
    s->Release();
    if (FAILED(hr)) return false;
    return drain(sink);
}
