#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include "aac.h"

static const GUID kClsidAacDecoder = { 0x32d186a7, 0x218f, 0x4c75, { 0x88, 0x76, 0xdd, 0x77, 0x27, 0x3a, 0x89, 0x99 } };

int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const int ch = 2, N = 48000 * 2, burstAt = 20000, burstLen = 4800;
    std::vector<int16_t> in((size_t)N * ch, 0);
    std::mt19937 rng(1);
    std::uniform_int_distribution<int> d(-12000, 12000);
    for (int i = burstAt; i < burstAt + burstLen; ++i) { int16_t v = (int16_t)d(rng); in[i * ch] = v; in[i * ch + 1] = v; }

    AacEncoder enc;
    if (!enc.init(ch, 192000)) return 1;
    std::vector<std::vector<uint8_t>> frames;
    for (int pos = 0; pos < N; pos += 480) enc.encode(&in[(size_t)pos * ch], 480, [&](std::vector<uint8_t>&& f) { frames.push_back(std::move(f)); });
    printf("input %d samples -> %zu AAC frames (%d samples' worth)\n", N, frames.size(), (int)frames.size() * 1024);

    IMFTransform* dec = nullptr;
    if (FAILED(CoCreateInstance(kClsidAacDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dec)))) return 2;
    IMFMediaType* t = nullptr; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
    t->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    std::vector<uint8_t> ud(12, 0); auto asc = enc.audioSpecificConfig(); ud.insert(ud.end(), asc.begin(), asc.end());
    t->SetBlob(MF_MT_USER_DATA, ud.data(), (UINT32)ud.size());
    if (FAILED(dec->SetInputType(0, t, 0))) { printf("dec input type failed\n"); return 3; }
    IMFMediaType* o = nullptr; MFCreateMediaType(&o);
    o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); o->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    o->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); o->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    o->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch); o->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2 * ch);
    o->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 2 * ch * 48000);
    if (FAILED(dec->SetOutputType(0, o, 0))) { printf("dec output type failed\n"); return 4; }

    std::vector<int16_t> out;
    auto pull = [&] {
        for (;;) {
            IMFSample* s = nullptr; IMFMediaBuffer* b = nullptr;
            MFCreateSample(&s); MFCreateMemoryBuffer(1 << 16, &b); s->AddBuffer(b); b->Release();
            MFT_OUTPUT_DATA_BUFFER ob{}; ob.pSample = s; DWORD st = 0;
            HRESULT hr = dec->ProcessOutput(0, 1, &ob, &st);
            if (SUCCEEDED(hr)) { IMFMediaBuffer* cb; s->ConvertToContiguousBuffer(&cb); BYTE* p; DWORD len; cb->Lock(&p, nullptr, &len);
                out.insert(out.end(), (int16_t*)p, (int16_t*)(p + len)); cb->Unlock(); cb->Release(); }
            s->Release();
            if (FAILED(hr)) return;
        }
    };
    for (auto& f : frames) {
        IMFSample* s = nullptr; IMFMediaBuffer* b = nullptr;
        MFCreateSample(&s); MFCreateMemoryBuffer((DWORD)f.size(), &b);
        BYTE* p; b->Lock(&p, nullptr, nullptr); memcpy(p, f.data(), f.size()); b->Unlock(); b->SetCurrentLength((DWORD)f.size());
        s->AddBuffer(b); b->Release();
        if (dec->ProcessInput(0, s, 0) == MF_E_NOTACCEPTING) { pull(); dec->ProcessInput(0, s, 0); }
        s->Release(); pull();
    }
    size_t outN = out.size() / ch;
    printf("decoded %zu samples (%zu per frame)\n", outN, frames.empty() ? 0 : outN / frames.size());
    double best = -1; int bestLag = 0;
    for (int lag = -3000; lag <= 6000; ++lag) {
        double c = 0;
        for (int i = burstAt; i < burstAt + burstLen; ++i) { long j = i + lag; if (j >= 0 && (size_t)j < outN) c += (double)in[i * ch] * out[j * ch]; }
        if (c > best) { best = c; bestLag = lag; }
    }
    printf("delay: decoded sample index = input index + %d\n", bestLag);
    return 0;
}
