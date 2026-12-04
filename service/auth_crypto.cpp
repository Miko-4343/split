#include "auth_crypto.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <cstdio>
#include <vector>

namespace split::service::crypto {
namespace {

constexpr int kIterations = 100000;
constexpr size_t kSaltLen = 16;
constexpr size_t kKeyLen = 32;

std::string toHex(const unsigned char* data, size_t len) {
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i) {
        std::snprintf(&out[i * 2], 3, "%02x", data[i]);
    }
    return out;
}

bool fromHex(const std::string& hex, std::vector<unsigned char>& out) {
    if (hex.size() % 2 != 0) {
        return false;
    }
    out.resize(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        unsigned int byte = 0;
        if (std::sscanf(hex.substr(i * 2, 2).c_str(), "%02x", &byte) != 1) {
            return false;
        }
        out[i] = static_cast<unsigned char>(byte);
    }
    return true;
}

}  // namespace

std::string hashPassword(const std::string& password) {
    std::array<unsigned char, kSaltLen> salt{};
    if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1) {
        return {};
    }

    std::array<unsigned char, kKeyLen> key{};
    if (PKCS5_PBKDF2_HMAC(password.c_str(),
                          static_cast<int>(password.size()),
                          salt.data(),
                          static_cast<int>(salt.size()),
                          kIterations,
                          EVP_sha256(),
                          static_cast<int>(key.size()),
                          key.data()) != 1) {
        return {};
    }

    return toHex(salt.data(), salt.size()) + ":" + toHex(key.data(), key.size());
}

bool verifyPassword(const std::string& password, const std::string& stored_hash) {
    const auto sep = stored_hash.find(':');
    if (sep == std::string::npos) {
        return false;
    }
    std::vector<unsigned char> salt;
    std::vector<unsigned char> expected_key;
    if (!fromHex(stored_hash.substr(0, sep), salt) ||
        !fromHex(stored_hash.substr(sep + 1), expected_key) ||
        expected_key.empty()) {
        return false;
    }

    std::vector<unsigned char> derived(expected_key.size());
    if (PKCS5_PBKDF2_HMAC(password.c_str(),
                          static_cast<int>(password.size()),
                          salt.data(),
                          static_cast<int>(salt.size()),
                          kIterations,
                          EVP_sha256(),
                          static_cast<int>(derived.size()),
                          derived.data()) != 1) {
        return false;
    }

    return CRYPTO_memcmp(derived.data(), expected_key.data(), derived.size()) == 0;
}

std::string generateSessionToken() {
    std::array<unsigned char, 32> buf{};
    if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
        return {};
    }
    return toHex(buf.data(), buf.size());
}

std::string generateNumericCode(int digits) {
    if (digits <= 0 || digits > 12) {
        return {};
    }
    std::string out;
    out.reserve(static_cast<size_t>(digits));
    while (static_cast<int>(out.size()) < digits) {
        unsigned char byte = 0;
        if (RAND_bytes(&byte, 1) != 1) {
            return {};
        }
        if (byte >= 250) {
            continue;  // rejection sampling: 250 = 25 * 10 keeps every digit equally likely
        }
        out += static_cast<char>('0' + byte % 10);
    }
    return out;
}

std::string sha256Hex(const std::string& input) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    if (EVP_Digest(input.data(), input.size(), digest, &len, EVP_sha256(), nullptr) != 1) {
        return {};
    }
    return toHex(digest, len);
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) {
        return false;
    }
    return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

}  // namespace split::service::crypto 