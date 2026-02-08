#include <CLI/CLI.hpp>
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// 复用核心库
#include "bip/address.h"
#include "bip/hd_wallet.h"
#include "bip/wordlist.h"
#include "common/Base.h"
#include "common/Types.h"
#include "crypto/ripemd160.h"
#include "crypto/secp256k1.h"
#include "crypto/sha256.h"

// --- 常量定义 ---
// static const uint8_t TAP_TWEAK_TAG_HASH[32] = {
//     0xe8, 0x0f, 0xe1, 0x63, 0x9c, 0x9c, 0xa0, 0x50, 0xe3, 0xaf, 0x1b, 0x39, 0xc1, 0x43, 0xc6, 0x3e,
//     0x42, 0x9c, 0xbc, 0xeb, 0x15, 0xd9, 0x40, 0xfb, 0xb5, 0xc5, 0xa1, 0xf4, 0xaf, 0x57, 0xc5, 0xe9};

// --- 辅助函数 ---

std::string to_hex_str(const uint8_t* data, size_t len) {
    std::stringstream ss;
    ss << std::hex << std::setfill('0');
    for (size_t i = 0; i < len; ++i) {
        ss << std::setw(2) << (int)data[i];
    }
    return ss.str();
}

std::vector<uint8_t> from_hex_str(const std::string& hex) {
    std::vector<uint8_t> bytes;
    for (unsigned int i = 0; i < hex.length(); i += 2) {
        std::string byteString = hex.substr(i, 2);
        uint8_t byte = (uint8_t)strtol(byteString.c_str(), NULL, 16);
        bytes.push_back(byte);
    }
    return bytes;
}

std::map<std::string, int> build_word_map() {
    std::map<std::string, int> m;
    for (int i = 0; i < BIP39_WORD_COUNT; ++i) {
        m[WordlistProvider::get(i)] = i;
    }
    return m;
}

bool mnemonic_to_entropy(const std::string& mnemonic, std::vector<uint8_t>& out_entropy) {
    auto word_map = build_word_map();
    std::stringstream ss(mnemonic);
    std::string segment;
    std::vector<std::string> words;
    while (std::getline(ss, segment, ' ')) {
        if (!segment.empty()) {
            words.push_back(segment);
        }
    }

    if (words.size() != 12 && words.size() != 24) {
        std::cerr << "Error: Invalid word count (" << words.size() << "). Expected 12 or 24." << std::endl;
        return false;
    }

    std::vector<int> bits;
    for (const auto& w : words) {
        if (word_map.find(w) == word_map.end()) {
            std::cerr << "Error: Word not found in BIP39 list: " << w << std::endl;
            return false;
        }
        int idx = word_map[w];
        for (int k = 10; k >= 0; --k) {
            bits.push_back((idx >> k) & 1);
        }
    }

    int checksum_len = words.size() == 12 ? 4 : 8;
    int entropy_bits = bits.size() - checksum_len;
    int entropy_bytes = entropy_bits / 8;

    out_entropy.resize(entropy_bytes);
    for (int i = 0; i < entropy_bytes; ++i) {
        uint8_t byte = 0;
        for (int k = 0; k < 8; ++k) {
            byte = (byte << 1) | bits[i * 8 + k];
        }
        out_entropy[i] = byte;
    }
    return true;
}

// 派生并打印单一路径
void derive_and_print_address(uint256_t master_key, uint256_t master_chain, int purpose, int index,
                              const std::string& type_name) {
    // Path: m / purpose' / 0' / 0' / 0 / index
    uint32_t path[] = {(uint32_t)(purpose | 0x80000000), 0 | 0x80000000, 0 | 0x80000000, 0, (uint32_t)index};

    uint256_t k = master_key;
    uint256_t c = master_chain;
    btc::bip::HDWallet::derive_from_path(k, c, path, 5);

    std::string addr;

    // Taproot (BIP86) 需要特殊的 Tweak 处理
    if (purpose == 86) {
        // 1. Get PubKey
        secp256k1_point_t pub;
        secp256k1::generate_public_key(k, pub);

        // 2. Adjust for Even Y (BIP340)
        // 获取 Y 坐标的最后一个字节判断奇偶 (Little Endian stored as Big Endian array in uint256_t struct?)
        // uint256_t.v 是 Big Endian: v[0] high, v[7] low.
        // 实际上 secp256k1::generate_public_key 内部输出是按照 FieldInt 格式，
        // 我们需要仔细看 Types.h 定义: v[0] is high.
        // 序列化通常取 v[7] 的最后一个字节。
        // 为了保险，我们复用 serialize_pubkey_compressed 获取 tag byte。
        uint8_t comp_temp[33];
        secp256k1::serialize_pubkey_compressed(pub, comp_temp);

        // 如果 Y 是奇数 (0x03)，则取反私钥
        if (comp_temp[0] == 0x03) {
            secp256k1::negate_private_key(k);
            // 重新生成公钥以获取调整后的 X (虽然 X 不变，但为了逻辑严谨)
            secp256k1::generate_public_key(k, pub);
        }

        // 3. Calculate Tweak = Hash(Tag || Tag || x)
        Sha256 sha;
        sha.init();
        sha.update(btc::bip::TAP_TWEAK_TAG_HASH, 32);
        sha.update(btc::bip::TAP_TWEAK_TAG_HASH, 32);

        // Serialize X only (32 bytes)
        uint8_t x_bytes[32];
        LOOP_UNROLL
        for (int i = 0; i < 8; ++i) {
            x_bytes[i * 4 + 0] = (pub.x.v[i] >> 24) & 0xFF;
            x_bytes[i * 4 + 1] = (pub.x.v[i] >> 16) & 0xFF;
            x_bytes[i * 4 + 2] = (pub.x.v[i] >> 8) & 0xFF;
            x_bytes[i * 4 + 3] = pub.x.v[i] & 0xFF;
        }
        // 注意：pub.x.v 里的存储顺序可能因 FieldInt 实现而异。
        // FieldInt::export_be 是可靠的。
        // 我们重新用 serialize_pubkey_compressed 提取 X (bytes 1..32)
        secp256k1::serialize_pubkey_compressed(pub, comp_temp);
        std::memcpy(x_bytes, comp_temp + 1, 32);

        sha.update(x_bytes, 32);
        uint8_t tweak[32];
        sha.final(tweak);

        // 4. Tweak Private Key: priv = priv + tweak
        uint256_t tweak_int;
        LOOP_UNROLL
        for (int i = 0; i < 8; ++i) {
            tweak_int.v[i] = ((uint32_t)tweak[i * 4] << 24) | ((uint32_t)tweak[i * 4 + 1] << 16) |
                             ((uint32_t)tweak[i * 4 + 2] << 8) | (uint32_t)tweak[i * 4 + 3];
        }
        secp256k1::scalar_add(k, tweak_int);

        // 5. Final PubKey -> Address
        secp256k1_point_t final_pub;
        secp256k1::generate_public_key(k, final_pub);

        // Taproot address uses X coordinate (32 bytes)
        uint8_t final_x[32];
        secp256k1::serialize_pubkey_compressed(final_pub, comp_temp);
        std::memcpy(final_x, comp_temp + 1, 32);

        addr = btc::bip::AddressFactory::xonly_pubkey_to_p2tr(final_x);
    } else {
        // P2PKH (44) or SegWit (84)
        secp256k1_point_t pub;
        secp256k1::generate_public_key(k, pub);
        uint8_t comp[33];
        secp256k1::serialize_pubkey_compressed(pub, comp);

        if (purpose == 44) {
            addr = btc::bip::AddressFactory::pubkey_to_p2pkh(comp);
        } else if (purpose == 84) {
            addr = btc::bip::AddressFactory::pubkey_to_p2wpkh(comp);
        }
    }

    std::cout << "  " << std::left << std::setw(10) << type_name << " (" << index << "): " << addr << std::endl;
}

void print_wallet_info(const uint256_t& entropy, int offset, int target_index, const std::string& label) {
    // 1. Apply Entropy Offset
    uint256_t current_ent = entropy.add(offset);

    // 2. To Bytes
    uint8_t ent_bytes[32];
    for (int i = 0; i < 8; ++i) {
        ent_bytes[i * 4 + 0] = current_ent.v[i] >> 24;
        ent_bytes[i * 4 + 1] = current_ent.v[i] >> 16;
        ent_bytes[i * 4 + 2] = current_ent.v[i] >> 8;
        ent_bytes[i * 4 + 3] = current_ent.v[i];
    }

    // 3. Mnemonic
    static std::vector<char> wl_buf;
    if (wl_buf.empty()) {
        wl_buf.resize(2048 * 10);
        for (int i = 0; i < 2048; ++i) {
            strcpy(&wl_buf[i * 10], WordlistProvider::get(i));
        }
    }

    char mnemonic[256];
    int mn_len = 0;
    btc::bip::HDWallet::entropy_to_mnemonic(ent_bytes, 32, wl_buf.data(), mnemonic, mn_len);

    // 4. Seed & Master
    uint8_t seed[64];
    btc::bip::HDWallet::mnemonic_to_seed(mnemonic, mn_len, seed);
    uint256_t key, chain;
    btc::bip::HDWallet::get_master_key(seed, key, chain);

    // Output Header
    std::cout << "---------------------------------------------------" << std::endl;
    std::cout << "[" << label << "] Entropy Offset: " << std::showpos << offset << std::noshowpos << std::endl;
    std::cout << "Entropy (Hex): " << current_ent.to_hex() << std::endl;
    std::cout << "Mnemonic     : " << mnemonic << std::endl;
    std::cout << "Addresses:" << std::endl;

    // 5. Derive Addresses
    // Index 0
    derive_and_print_address(key, chain, 44, 0, "P2PKH");
    derive_and_print_address(key, chain, 84, 0, "P2WPKH");
    derive_and_print_address(key, chain, 86, 0, "P2TR");

    // Target Index (if > 0)
    if (target_index > 0) {
        std::cout << "  ..." << std::endl;
        derive_and_print_address(key, chain, 44, target_index, "P2PKH");
        derive_and_print_address(key, chain, 84, target_index, "P2WPKH");
        derive_and_print_address(key, chain, 86, target_index, "P2TR");
    }
}

int main(int argc, char** argv) {
    CLI::App app{"BTC Helper Tool"};

    // 1. Hex -> Mnemonic
    std::string hex_input;
    int range = 1;
    int target_index = 0;

    auto* cmd_hex = app.add_subcommand("hex", "Convert Hex Entropy to Mnemonic & Addresses");
    cmd_hex->add_option("-e,--entropy", hex_input, "32-byte Hex Entropy")->required();
    cmd_hex->add_option("-r,--range", range, "Entropy Range (+/- N)")->default_val(1);
    cmd_hex->add_option("-n,--index", target_index, "Target Address Index (m/.../n)")->default_val(0);

    // 2. Mnemonic -> Hex
    std::string mn_input;
    auto* cmd_mn = app.add_subcommand("mn", "Convert Mnemonic to Hex Entropy");
    cmd_mn->add_option("words", mn_input, "Mnemonic phrase (quote it)")->required();

    CLI11_PARSE(app, argc, argv);

    // Init Crypto
    secp256k1::init();

    if (*cmd_hex) {
        if (hex_input.length() != 64) {
            std::cerr << "Error: Entropy must be 64 hex characters (32 bytes)." << std::endl;
            return 1;
        }
        uint256_t center = uint256_t::from_hex(hex_input);

        std::cout << "=== Analyzing Entropy Center (Target Index: " << target_index << ") ===" << std::endl;

        // Print center
        print_wallet_info(center, 0, target_index, "CENTER");

        // Print Neighbors
        print_wallet_info(center, -range, target_index, "PREV");
        print_wallet_info(center, range, target_index, "NEXT");
        // for (int i = 1; i <= range; ++i) {
        // }
    } else if (*cmd_mn) {
        std::vector<uint8_t> ent;
        if (mnemonic_to_entropy(mn_input, ent)) {
            std::cout << "=== Mnemonic Analysis ===" << std::endl;
            std::string hex_ent = to_hex_str(ent.data(), ent.size());
            std::cout << "Entropy (Hex): " << hex_ent << std::endl;

            // Re-use logic to show addresses
            uint256_t center = uint256_t::from_hex(hex_ent);
            print_wallet_info(center, 0, 0, "DETAILS");
        }
    } else {
        std::cout << app.help() << std::endl;
    }

    return 0;
}