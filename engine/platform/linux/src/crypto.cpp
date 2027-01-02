#include <bcrypt.h>
#include <wincrypt.h>

#include <libsecret/secret.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>

namespace {

using Cipher = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
using Key = std::array<unsigned char, 32>;

constexpr int nonce_size = 12;
constexpr int tag_size = 16;
constexpr int header_size = nonce_size + tag_size;

const SecretSchema schema{"dev.bambooz.AimVal", SECRET_SCHEMA_NONE, {{nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
                          0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

std::optional<Key> keyring_key(bool create)
{
    Key key{};
    GError* error = nullptr;
    gchar* stored = secret_password_lookup_sync(&schema, nullptr, &error, nullptr);
    if (error) {
        g_error_free(error);
        return {};
    }
    if (stored) {
        gsize size = 0;
        guchar* bytes = g_base64_decode(stored, &size);
        const bool valid = size == key.size();
        if (valid) std::memcpy(key.data(), bytes, size);
        g_free(bytes);
        secret_password_free(stored);
        return valid ? std::optional(key) : std::nullopt;
    }
    if (!create || RAND_bytes(key.data(), static_cast<int>(key.size())) != 1) return {};
    gchar* text = g_base64_encode(key.data(), key.size());
    const bool saved = secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, "AimVal account key", text,
                                                  nullptr, &error, nullptr);
    g_free(text);
    if (error) g_error_free(error);
    return saved ? std::optional(key) : std::nullopt;
}

}

NTSTATUS BCryptOpenAlgorithmProvider(BCRYPT_ALG_HANDLE* algorithm, LPCWSTR id, LPCWSTR, ULONG)
{
    const auto* digest = std::wstring_view(id) == BCRYPT_SHA1_ALGORITHM ? EVP_sha1() : EVP_sha256();
    *algorithm = const_cast<EVP_MD*>(digest);
    return 0;
}

NTSTATUS BCryptCloseAlgorithmProvider(BCRYPT_ALG_HANDLE, ULONG) { return 0; }

NTSTATUS BCryptCreateHash(BCRYPT_ALG_HANDLE algorithm, BCRYPT_HASH_HANDLE* hash, PUCHAR, ULONG, PUCHAR, ULONG, ULONG)
{
    auto* context = EVP_MD_CTX_new();
    *hash = context;
    return context && EVP_DigestInit_ex(context, static_cast<const EVP_MD*>(algorithm), nullptr) == 1 ? 0 : -1;
}

NTSTATUS BCryptHashData(BCRYPT_HASH_HANDLE hash, PUCHAR data, ULONG size, ULONG)
{
    return EVP_DigestUpdate(static_cast<EVP_MD_CTX*>(hash), data, size) == 1 ? 0 : -1;
}

NTSTATUS BCryptFinishHash(BCRYPT_HASH_HANDLE hash, PUCHAR out, ULONG size, ULONG)
{
    auto* context = static_cast<EVP_MD_CTX*>(hash);
    if (size != static_cast<ULONG>(EVP_MD_CTX_get_size(context))) return -1;
    return EVP_DigestFinal_ex(context, out, nullptr) == 1 ? 0 : -1;
}

NTSTATUS BCryptDestroyHash(BCRYPT_HASH_HANDLE hash)
{
    EVP_MD_CTX_free(static_cast<EVP_MD_CTX*>(hash));
    return 0;
}

NTSTATUS BCryptHash(BCRYPT_ALG_HANDLE algorithm, PUCHAR, ULONG, PUCHAR data, ULONG size, PUCHAR out, ULONG out_size)
{
    const auto* digest = static_cast<const EVP_MD*>(algorithm);
    if (out_size != static_cast<ULONG>(EVP_MD_get_size(digest))) return -1;
    return EVP_Digest(data, size, out, nullptr, digest, nullptr) == 1 ? 0 : -1;
}

BOOL CryptProtectData(DATA_BLOB* in, LPCWSTR, DATA_BLOB*, void*, void*, DWORD, DATA_BLOB* out)
{
    const auto key = keyring_key(true);
    const Cipher cipher(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!key || !cipher) return FALSE;
    auto* bytes = static_cast<BYTE*>(std::malloc(header_size + in->cbData));
    if (!bytes) return FALSE;
    int size = 0;
    int rest = 0;
    if (RAND_bytes(bytes, nonce_size) != 1 ||
        EVP_EncryptInit_ex(cipher.get(), EVP_aes_256_gcm(), nullptr, key->data(), bytes) != 1 ||
        EVP_EncryptUpdate(cipher.get(), bytes + header_size, &size, in->pbData, static_cast<int>(in->cbData)) != 1 ||
        EVP_EncryptFinal_ex(cipher.get(), bytes + header_size + size, &rest) != 1 ||
        EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_GCM_GET_TAG, tag_size, bytes + nonce_size) != 1) {
        std::free(bytes);
        return FALSE;
    }
    *out = {static_cast<DWORD>(header_size + size + rest), bytes};
    return TRUE;
}

BOOL CryptUnprotectData(DATA_BLOB* in, LPWSTR*, DATA_BLOB*, void*, void*, DWORD, DATA_BLOB* out)
{
    if (in->cbData <= header_size) return FALSE;
    const auto key = keyring_key(false);
    const Cipher cipher(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!key || !cipher) return FALSE;
    const int length = static_cast<int>(in->cbData) - header_size;
    auto* bytes = static_cast<BYTE*>(std::malloc(length));
    if (!bytes) return FALSE;
    int size = 0;
    int rest = 0;
    if (EVP_DecryptInit_ex(cipher.get(), EVP_aes_256_gcm(), nullptr, key->data(), in->pbData) != 1 ||
        EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_GCM_SET_TAG, tag_size, in->pbData + nonce_size) != 1 ||
        EVP_DecryptUpdate(cipher.get(), bytes, &size, in->pbData + header_size, length) != 1 ||
        EVP_DecryptFinal_ex(cipher.get(), bytes + size, &rest) != 1) {
        std::free(bytes);
        return FALSE;
    }
    *out = {static_cast<DWORD>(size + rest), bytes};
    return TRUE;
}

BOOL CryptBinaryToStringA(const BYTE* data, DWORD size, DWORD, LPSTR out, DWORD* out_size)
{
    const DWORD length = (size + 2) / 3 * 4;
    if (!out) {
        *out_size = length + 1;
        return TRUE;
    }
    if (*out_size < length + 1) return FALSE;
    EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out), data, static_cast<int>(size));
    *out_size = length;
    return TRUE;
}

BOOL CryptStringToBinaryA(LPCSTR text, DWORD size, DWORD, BYTE* out, DWORD* out_size, DWORD*, DWORD*)
{
    if (!size || size % 4) return FALSE;
    const DWORD padding = text[size - 1] != '=' ? 0 : text[size - 2] != '=' ? 1 : 2;
    const DWORD length = size / 4 * 3 - padding;
    if (!out) {
        *out_size = length;
        return TRUE;
    }
    if (*out_size < length) return FALSE;
    // EVP_DecodeBlock always writes whole groups of three.
    const auto bytes = std::make_unique<unsigned char[]>(size / 4 * 3);
    if (EVP_DecodeBlock(bytes.get(), reinterpret_cast<const unsigned char*>(text), static_cast<int>(size)) < 0)
        return FALSE;
    std::memcpy(out, bytes.get(), length);
    *out_size = length;
    return TRUE;
}
