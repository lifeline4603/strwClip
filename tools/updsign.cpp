// back up the private key: updates can't be signed without it
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "bcrypt.lib")
#endif

static BCRYPT_ALG_HANDLE alg(LPCWSTR name) {
    BCRYPT_ALG_HANDLE h = nullptr;
    BCryptOpenAlgorithmProvider(&h, name, nullptr, 0);
    return h;
}

static bool readFile(const wchar_t* path, std::vector<uint8_t>& out) {
    FILE* f = _wfopen(path, L"rb");
    if (!f) return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return true;
}

static std::vector<uint8_t> sha256(const std::vector<uint8_t>& data) {
    std::vector<uint8_t> h(32);
    BCryptHash(alg(BCRYPT_SHA256_ALGORITHM), nullptr, 0, (PUCHAR)data.data(), (ULONG)data.size(), h.data(), 32);
    return h;
}

static std::string hex(const std::vector<uint8_t>& v) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (uint8_t b : v) { s += d[b >> 4]; s += d[b & 15]; }
    return s;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && !wcscmp(argv[1], L"keygen")) {
        if (GetFileAttributesW(argv[2]) != INVALID_FILE_ATTRIBUTES) { fprintf(stderr, "%ls exists: not overwriting a signing key\n", argv[2]); return 1; }
        BCRYPT_KEY_HANDLE key = nullptr;
        if (BCryptGenerateKeyPair(alg(BCRYPT_ECDSA_P256_ALGORITHM), &key, 256, 0) || BCryptFinalizeKeyPair(key, 0)) { fprintf(stderr, "keygen failed\n"); return 1; }
        ULONG n = 0;
        std::vector<uint8_t> priv, pub;
        BCryptExportKey(key, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &n, 0);
        priv.resize(n);
        BCryptExportKey(key, nullptr, BCRYPT_ECCPRIVATE_BLOB, priv.data(), n, &n, 0);
        BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &n, 0);
        pub.resize(n);
        BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, pub.data(), n, &n, 0);
        BCryptDestroyKey(key);
        FILE* f = _wfopen(argv[2], L"wb");
        if (!f) { fprintf(stderr, "can't write %ls\n", argv[2]); return 1; }
        fwrite(priv.data(), 1, priv.size(), f);
        fclose(f);
        f = _wfopen(argv[3], L"wb");
        if (!f) { fprintf(stderr, "can't write %ls\n", argv[3]); return 1; }
        fprintf(f, "// update signing public key\n#pragma once\n"
                   "static const unsigned char kUpdatePublicKey[] = {");
        for (size_t i = 0; i < pub.size(); ++i) fprintf(f, "%s0x%02x", i ? (i % 16 ? ", " : ",\n    ") : "\n    ", pub[i]);
        fprintf(f, "\n};\n");
        fclose(f);
        printf("key pair made\n");
        return 0;
    }
    if (argc == 5 && !wcscmp(argv[1], L"sign")) {
        std::vector<uint8_t> priv, file;
        if (!readFile(argv[2], priv)) { fprintf(stderr, "can't read the key %ls\n", argv[2]); return 1; }
        if (!readFile(argv[3], file)) { fprintf(stderr, "can't read %ls\n", argv[3]); return 1; }
        const std::vector<uint8_t> fh = sha256(file);
        std::vector<uint8_t> msg = fh;
        char ver[64];
        snprintf(ver, sizeof ver, "strwClip update %ls", argv[4]);
        msg.insert(msg.end(), ver, ver + strlen(ver));
        std::vector<uint8_t> digest = sha256(msg);
        BCRYPT_KEY_HANDLE key = nullptr;
        if (BCryptImportKeyPair(alg(BCRYPT_ECDSA_P256_ALGORITHM), nullptr, BCRYPT_ECCPRIVATE_BLOB, &key, priv.data(), (ULONG)priv.size(), 0)) {
            fprintf(stderr, "bad key file\n");
            return 1;
        }
        ULONG n = 0;
        std::vector<uint8_t> sig(64);
        if (BCryptSignHash(key, nullptr, digest.data(), 32, sig.data(), 64, &n, 0)) { fprintf(stderr, "sign failed\n"); return 1; }
        BCryptDestroyKey(key);
        sig.resize(n);
        printf("%s %s\n", hex(fh).c_str(), hex(sig).c_str());
        return 0;
    }
    fprintf(stderr, "usage: updsign keygen <key file> <header> | updsign sign <key file> <setup.exe> <version>\n");
    return 2;
}
