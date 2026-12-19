// Reading the player's own Wii disc image on the phone (see android_disc.h).
//
// The game partition on a retail disc is AES-128-CBC encrypted in 0x8000-byte
// clusters: 0x400 bytes of hashes, then 0x7C00 bytes of user data. DolphinTool
// does this on the desktop; here we do the same in-process so the phone needs
// no PC at all. The structures are the ones on wiibrew.org/wiki/Wii_disc.
#include "android_disc.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

#include "port/port.h"

namespace disc {
namespace {

constexpr uint32_t kGameMagic = 0x5D1C9EA3;
constexpr uint64_t kCluster = 0x8000;
constexpr uint64_t kUserPerCluster = 0x7C00;
constexpr uint64_t kHashBlock = 0x400;

// The disc's common key; every retail Wii disc uses it.
const uint8_t kCommonKey[16] = {0xEB, 0xE4, 0x2A, 0x22, 0x5E, 0x85, 0x93, 0xE4,
                                0x48, 0xD9, 0xC5, 0x45, 0x73, 0x81, 0xAA, 0xF7};

uint32_t Be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

bool ReadAt(int fd, uint64_t offset, void* dst, size_t len) {
    uint8_t* out = static_cast<uint8_t*>(dst);
    while (len > 0) {
        const ssize_t n = pread(fd, out, len, off_t(offset));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        out += n;
        offset += uint64_t(n);
        len -= size_t(n);
    }
    return true;
}

// ---------------------------------------------------------------------------
// AES-128: the tables are derived from the field arithmetic at startup, which
// keeps the source short and is checked against the FIPS-197 vector below.
// ---------------------------------------------------------------------------
struct AesTables {
    uint8_t sbox[256];
    uint8_t rsbox[256];

    AesTables() {
        uint8_t inv[256] = {};
        inv[0] = 0;
        for (int a = 1; a < 256; a++) {
            for (int b = 1; b < 256; b++) {
                if (Gmul(uint8_t(a), uint8_t(b)) == 1) {
                    inv[a] = uint8_t(b);
                    break;
                }
            }
        }
        for (int i = 0; i < 256; i++) {
            const uint8_t x = inv[i];
            const uint8_t s = uint8_t(x ^ Rotl(x, 1) ^ Rotl(x, 2) ^ Rotl(x, 3) ^ Rotl(x, 4) ^ 0x63);
            sbox[i] = s;
        }
        for (int i = 0; i < 256; i++) rsbox[sbox[i]] = uint8_t(i);
    }

    static uint8_t Gmul(uint8_t a, uint8_t b) {
        uint8_t p = 0;
        for (int i = 0; i < 8; i++) {
            if (b & 1) p ^= a;
            const uint8_t high = uint8_t(a & 0x80);
            a = uint8_t(a << 1);
            if (high) a ^= 0x1B;
            b >>= 1;
        }
        return p;
    }
    static uint8_t Rotl(uint8_t x, int s) { return uint8_t((x << s) | (x >> (8 - s))); }

    void Expand(const uint8_t key[16], uint8_t rk[176]) const {
        memcpy(rk, key, 16);
        uint8_t temp[4];
        for (int i = 16, rcon = 1; i < 176; i += 4) {
            memcpy(temp, rk + i - 4, 4);
            if (i % 16 == 0) {
                const uint8_t t = temp[0];
                temp[0] = uint8_t(sbox[temp[1]] ^ uint8_t(rcon));
                temp[1] = sbox[temp[2]];
                temp[2] = sbox[temp[3]];
                temp[3] = sbox[t];
                rcon = uint8_t((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
            }
            for (int j = 0; j < 4; j++) rk[i + j] = uint8_t(rk[i - 16 + j] ^ temp[j]);
        }
    }

    void Cipher(const uint8_t rk[176], uint8_t s[16]) const {
        AddRoundKey(rk, s);
        for (int round = 1; round < 10; round++) {
            SubBytes(s);
            ShiftRows(s);
            MixColumns(s);
            AddRoundKey(rk + round * 16, s);
        }
        SubBytes(s);
        ShiftRows(s);
        AddRoundKey(rk + 160, s);
    }

    void InvCipher(const uint8_t rk[176], uint8_t s[16]) const {
        AddRoundKey(rk + 160, s);
        for (int round = 9; round >= 1; round--) {
            InvShiftRows(s);
            InvSubBytes(s);
            AddRoundKey(rk + round * 16, s);
            InvMixColumns(s);
        }
        InvShiftRows(s);
        InvSubBytes(s);
        AddRoundKey(rk, s);
    }

    static void AddRoundKey(const uint8_t* rk, uint8_t s[16]) {
        for (int i = 0; i < 16; i++) s[i] ^= rk[i];
    }
    void SubBytes(uint8_t s[16]) const {
        for (int i = 0; i < 16; i++) s[i] = sbox[s[i]];
    }
    void InvSubBytes(uint8_t s[16]) const {
        for (int i = 0; i < 16; i++) s[i] = rsbox[s[i]];
    }
    static void ShiftRows(uint8_t s[16]) {
        uint8_t t = s[1];
        s[1] = s[5];
        s[5] = s[9];
        s[9] = s[13];
        s[13] = t;
        t = s[2];
        s[2] = s[10];
        s[10] = t;
        t = s[6];
        s[6] = s[14];
        s[14] = t;
        t = s[15];
        s[15] = s[11];
        s[11] = s[7];
        s[7] = s[3];
        s[3] = t;
    }
    static void InvShiftRows(uint8_t s[16]) {
        uint8_t t = s[13];
        s[13] = s[9];
        s[9] = s[5];
        s[5] = s[1];
        s[1] = t;
        t = s[2];
        s[2] = s[10];
        s[10] = t;
        t = s[6];
        s[6] = s[14];
        s[14] = t;
        t = s[3];
        s[3] = s[7];
        s[7] = s[11];
        s[11] = s[15];
        s[15] = t;
    }
    static void MixColumns(uint8_t s[16]) {
        for (int c = 0; c < 4; c++) {
            uint8_t* p = s + c * 4;
            const uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
            p[0] = uint8_t(Gmul(a0, 2) ^ Gmul(a1, 3) ^ a2 ^ a3);
            p[1] = uint8_t(a0 ^ Gmul(a1, 2) ^ Gmul(a2, 3) ^ a3);
            p[2] = uint8_t(a0 ^ a1 ^ Gmul(a2, 2) ^ Gmul(a3, 3));
            p[3] = uint8_t(Gmul(a0, 3) ^ a1 ^ a2 ^ Gmul(a3, 2));
        }
    }
    static void InvMixColumns(uint8_t s[16]) {
        for (int c = 0; c < 4; c++) {
            uint8_t* p = s + c * 4;
            const uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
            p[0] = uint8_t(Gmul(a0, 14) ^ Gmul(a1, 11) ^ Gmul(a2, 13) ^ Gmul(a3, 9));
            p[1] = uint8_t(Gmul(a0, 9) ^ Gmul(a1, 14) ^ Gmul(a2, 11) ^ Gmul(a3, 13));
            p[2] = uint8_t(Gmul(a0, 13) ^ Gmul(a1, 9) ^ Gmul(a2, 14) ^ Gmul(a3, 11));
            p[3] = uint8_t(Gmul(a0, 11) ^ Gmul(a1, 13) ^ Gmul(a2, 9) ^ Gmul(a3, 14));
        }
    }
};

const AesTables& Aes() {
    static const AesTables tables;
    return tables;
}

// AES-128-CBC decryption over whole blocks.
void CbcDecrypt(const uint8_t key[16], const uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t len) {
    const AesTables& aes = Aes();
    uint8_t rk[176];
    aes.Expand(key, rk);
    uint8_t prev[16];
    memcpy(prev, iv, 16);
    for (size_t off = 0; off + 16 <= len; off += 16) {
        uint8_t block[16];
        memcpy(block, in + off, 16);
        aes.InvCipher(rk, block);
        for (int i = 0; i < 16; i++) out[off + i] = uint8_t(block[i] ^ prev[i]);
        memcpy(prev, in + off, 16);
    }
}

bool AesSelfTest() {
    // FIPS-197 C.1: key 000102...0f, plaintext 00112233...ff.
    const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                             0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
    const uint8_t plain[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                               0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    const uint8_t want[16] = {0x69, 0xC4, 0xE0, 0xD8, 0x6A, 0x7B, 0x04, 0x30,
                              0xD8, 0xCD, 0xB7, 0x80, 0x70, 0xB4, 0xC5, 0x5A};
    const AesTables& aes = Aes();
    uint8_t rk[176];
    aes.Expand(key, rk);
    uint8_t block[16];
    memcpy(block, plain, 16);
    aes.Cipher(rk, block);
    if (memcmp(block, want, 16) != 0) return false;
    aes.InvCipher(rk, block);
    return memcmp(block, plain, 16) == 0;
}

// ---------------------------------------------------------------------------
// The partition
// ---------------------------------------------------------------------------
struct Partition {
    int fd = -1;
    uint64_t dataOffset = 0;  // byte offset of the partition's data in the file
    uint64_t dataSize = 0;    // encrypted size, hash blocks included
    uint64_t userSize = 0;    // decrypted bytes available
    bool encrypted = true;
    uint8_t key[16] = {};

    // One decrypted cluster, kept for the reads that walk a file.
    std::vector<uint8_t> cache;
    uint64_t cacheIndex = ~uint64_t(0);

    bool LoadCluster(uint64_t index) {
        if (cacheIndex == index) return true;
        const uint64_t at = dataOffset + index * kCluster;
        if (index * kCluster + kCluster > dataSize) return false;
        if (cache.size() != kUserPerCluster) cache.resize(kUserPerCluster);
        std::vector<uint8_t> raw(kCluster);
        if (!ReadAt(fd, at, raw.data(), raw.size())) return false;
        if (encrypted) {
            uint8_t iv[16];
            memcpy(iv, raw.data() + 0x3D0, 16);
            CbcDecrypt(key, iv, raw.data() + kHashBlock, cache.data(), kUserPerCluster);
        } else {
            memcpy(cache.data(), raw.data() + kHashBlock, kUserPerCluster);
        }
        cacheIndex = index;
        return true;
    }

    bool Read(uint64_t offset, void* dst, size_t len) {
        uint8_t* out = static_cast<uint8_t*>(dst);
        if (!encrypted) {
            // Unencrypted discs store the partition data as plain bytes: no
            // clusters and no hash blocks in front of it.
            if (offset + len > userSize) return false;
            return ReadAt(fd, dataOffset + offset, dst, len);
        }
        while (len > 0) {
            if (offset >= userSize) return false;
            const uint64_t cluster = offset / kUserPerCluster;
            const uint64_t inner = offset % kUserPerCluster;
            if (!LoadCluster(cluster)) return false;
            size_t n = size_t(kUserPerCluster - inner);
            if (n > len) n = len;
            if (offset + n > userSize) n = size_t(userSize - offset);
            memcpy(out, cache.data() + inner, n);
            out += n;
            offset += n;
            len -= n;
        }
        return true;
    }
};

struct Source {
    int fd = -1;
    int64_t size = 0;
};

bool ReadFst(Partition& part, uint8_t bootHeader[0x440], std::vector<uint8_t>* fst, std::string* error) {
    if (!part.Read(0, bootHeader, 0x440)) {
        *error = "No se pudo leer la cabecera de la partición del juego.";
        return false;
    }
    // The decrypted partition starts with a copy of the disc header: its Wii
    // magic tells whether the key and the AES block layout were right.
    if (Be32(bootHeader + 0x18) != kGameMagic) {
        port_log("[disc] boot header magic %08X (expected %08X), fst=0x%X/0x%X",
                 Be32(bootHeader + 0x18), kGameMagic, Be32(bootHeader + 0x424), Be32(bootHeader + 0x428));
        *error = "No se pudo descifrar la partición del juego. Comprueba que la copia no esté "
                 "dañada (una ISO limpia, sin recortar).";
        return false;
    }
    const uint64_t fstOffset = uint64_t(Be32(bootHeader + 0x424)) << 2;
    // The size is stored in 32-bit words as well (Dolphin shifts 0x428 like
    // 0x424); taking it as bytes cut the table short, so its entry count looked
    // bigger than the table and every disc was rejected.
    const uint64_t fstSize = uint64_t(Be32(bootHeader + 0x428)) << 2;
    port_log("[disc] fst at 0x%llX (%llu bytes)", (unsigned long long)fstOffset,
             (unsigned long long)fstSize);
    if (fstSize < 12 || fstSize > 32ull * 1024 * 1024) {
        *error = "No se encontró la tabla de archivos del juego.";
        return false;
    }
    fst->assign(size_t(fstSize), 0);
    if (!part.Read(fstOffset, fst->data(), fst->size())) {
        *error = "No se pudo leer la tabla de archivos del juego.";
        return false;
    }
    return true;
}

bool WriteFull(int fd, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    while (len > 0) {
        const ssize_t w = write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        len -= size_t(w);
    }
    return true;
}

bool WriteAll(const std::string& path, const void* data, size_t len) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    const bool ok = WriteFull(fd, data, len);
    close(fd);
    if (!ok) unlink(path.c_str());
    return ok;
}

// Copies `size` decrypted bytes from the partition to `path` (sys/main.dol and
// friends are not in the file table, so they are read straight from here).
bool WriteRange(Partition& part, uint64_t offset, uint64_t size, const std::string& path) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    std::vector<uint8_t> buffer(1 << 20);
    bool ok = true;
    while (size > 0) {
        const size_t n = size_t(size < buffer.size() ? size : buffer.size());
        if (!part.Read(offset, buffer.data(), n) || !WriteFull(fd, buffer.data(), n)) {
            ok = false;
            break;
        }
        offset += n;
        size -= n;
    }
    close(fd);
    if (!ok) unlink(path.c_str());
    return ok;
}

// The DOL's size is not stored anywhere: it is the end of its last section
// (7 code + 11 data sections, as in Dolphin's GetBootDOLSize).
bool DolSize(Partition& part, uint64_t offset, uint32_t* size) {
    // The header is 0x100 bytes; the last data-section size sits at 0xD4.
    uint8_t header[0x100];
    if (!part.Read(offset, header, sizeof header)) return false;
    uint64_t end = 0;
    for (int i = 0; i < 7; i++) {
        const uint64_t at = Be32(header + i * 4);
        const uint64_t len = Be32(header + 0x90 + i * 4);
        if (at + len > end) end = at + len;
    }
    for (int i = 0; i < 11; i++) {
        const uint64_t at = Be32(header + 0x1C + i * 4);
        const uint64_t len = Be32(header + 0xAC + i * 4);
        if (at + len > end) end = at + len;
    }
    if (end < 0x100 || end > 64ull * 1024 * 1024) return false;
    *size = uint32_t(end);
    return true;
}

struct FstEntry {
    bool isDir = false;
    std::string name;
    uint64_t offset = 0;  // file: byte offset in the partition's data
    uint64_t size = 0;    // file: bytes
    uint32_t next = 0;    // dir: index after its subtree
};

bool ParseFst(const std::vector<uint8_t>& data, std::vector<FstEntry>* out, std::string* error) {
    if (data.size() < 12) {
        *error = "Tabla de archivos del disco vacía.";
        return false;
    }
    const uint32_t root = Be32(data.data());
    const uint32_t count = Be32(data.data() + 8);
    // The first entry is the root directory: its high byte is the directory
    // flag (its name offset is 0, so testing the low byte rejected every disc).
    if ((root >> 24) == 0 || count == 0 || uint64_t(count) * 12 > data.size()) {
        port_log("[disc] invalid fst: root=%08X count=%u size=%u", root, count,
                 (unsigned)data.size());
        *error = "La tabla de archivos del disco no es válida.";
        return false;
    }
    const size_t strings = size_t(count) * 12;
    out->assign(count, FstEntry{});
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* e = data.data() + size_t(i) * 12;
        const uint32_t type = Be32(e);
        const uint32_t nameOffset = type & 0xFFFFFF;
        FstEntry& entry = (*out)[i];
        entry.isDir = (type >> 24) != 0;
        const uint64_t nameAt = uint64_t(strings) + nameOffset;
        if (nameAt < data.size()) {
            const size_t end = data.size();
            size_t p = size_t(nameAt);
            while (p < end && data[p] != 0) p++;
            entry.name.assign(reinterpret_cast<const char*>(data.data() + nameAt), p - size_t(nameAt));
        }
        const uint32_t a = Be32(e + 4);
        const uint32_t b = Be32(e + 8);
        if (entry.isDir) {
            entry.offset = a;  // parent index
            entry.next = b;
        } else {
            entry.offset = uint64_t(a) << 2;
            entry.size = b;
        }
    }
    return true;
}

bool MakeDirs(const std::string& path) {
    std::string partial;
    partial.reserve(path.size());
    for (size_t i = 0; i < path.size(); i++) {
        partial.push_back(path[i]);
        if (path[i] != '/' || i + 1 == path.size()) continue;
        if (partial == "/") continue;
        if (mkdir(partial.c_str(), 0777) != 0 && errno != EEXIST) return false;
    }
    if (mkdir(path.c_str(), 0777) != 0 && errno != EEXIST) return false;
    return true;
}

std::string Join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

bool CopyFile(Partition& part, const FstEntry& entry, const std::string& path, uint64_t* done,
              uint64_t total, const std::function<void(uint64_t, uint64_t)>& progress, bool* cancel) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    std::vector<uint8_t> buffer(1 << 20);
    uint64_t left = entry.size;
    uint64_t at = entry.offset;
    bool ok = true;
    while (left > 0) {
        if (cancel && *cancel) {
            ok = false;
            errno = ECANCELED;
            break;
        }
        size_t n = size_t(left < buffer.size() ? left : buffer.size());
        if (!part.Read(at, buffer.data(), n)) {
            ok = false;
            break;
        }
        size_t written = 0;
        while (written < n) {
            const ssize_t w = write(fd, buffer.data() + written, n - written);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            written += size_t(w);
        }
        if (!ok) break;
        at += n;
        left -= n;
        *done += n;
        if (progress) progress(*done, total);
    }
    close(fd);
    if (!ok) unlink(path.c_str());
    return ok;
}

}  // namespace

Format Identify(int fd, int64_t size, char gameCode[8]) {
    uint8_t header[0x20];
    if (size < 0x8000) return Format::Unknown;
    if (ReadAt(fd, 0, header, sizeof header)) {
        if (Be32(header + 0x18) == kGameMagic) {
            if (gameCode) {
                gameCode[0] = char(header[0]);
                gameCode[1] = char(header[1]);
                gameCode[2] = char(header[2]);
                gameCode[3] = char(header[3]);
                gameCode[4] = 0;
            }
            return Format::Iso;
        }
    }
    uint8_t magic[4];
    if (size > 8 && ReadAt(fd, 0, magic, 4) && memcmp(magic, "WBFS", 4) == 0) return Format::Wbfs;
    return Format::Unknown;
}

std::string ExtractGamePartition(int fd, int64_t size, const std::string& outDir,
                                 const std::function<void(uint64_t, uint64_t)>& progress, bool* cancel) {
    if (!AesSelfTest()) return "El descifrado AES no funciona en este dispositivo.";

    char code[8] = {};
    const Format format = Identify(fd, size, code);
    if (format != Format::Iso) {
        if (format == Format::Wbfs) {
            return "Las imágenes WBFS todavía no se pueden extraer en el teléfono. Convierte el "
                   "archivo a ISO (por ejemplo con WiiBackupManager) y vuelve a intentarlo.";
        }
        return "Ese archivo no es una copia de Super Mario Galaxy en formato ISO.";
    }

    // Partition table: the first data partition is the game.
    uint8_t table[0x20];
    if (!ReadAt(fd, 0x40000, table, sizeof table)) return "No se pudo leer la tabla de particiones.";
    uint64_t partitionOffset = 0;
    uint32_t count = Be32(table);
    const uint64_t tableOffset = uint64_t(Be32(table + 4)) << 2;
    if (count == 0 || count > 64) return "La imagen no tiene particiones de Wii.";
    for (uint32_t i = 0; i < count; i++) {
        uint8_t entry[8];
        if (!ReadAt(fd, uint64_t(tableOffset) + i * 8, entry, sizeof entry)) break;
        const uint64_t offset = uint64_t(Be32(entry)) << 2;
        const uint32_t type = Be32(entry + 4);
        if (partitionOffset == 0 || type == 0) {
            partitionOffset = offset;
            if (type == 0) break;
        }
    }
    if (partitionOffset == 0) return "La imagen no contiene la partición del juego.";

    uint8_t partHeader[0x2C0];
    if (!ReadAt(fd, partitionOffset, partHeader, sizeof partHeader)) return "No se pudo leer la partición del juego.";
    const uint8_t* titleKey = partHeader + 0x1BF;

    Partition part;
    part.fd = fd;
    part.encrypted = true;

    uint8_t discHeader[0x100];
    bool unencrypted = false;
    // 0x61 in the main disc header marks a disc stored without encryption.
    if (ReadAt(fd, 0, discHeader, sizeof discHeader) && discHeader[0x61] != 0) unencrypted = true;

    if (!unencrypted) {
        // The partition key: AES-CBC decrypt the ticket's title key with the
        // common key; the title ID is the IV (8 bytes, then zeros).
        uint8_t iv[16] = {};
        memcpy(iv, partHeader + 0x1DC, 8);
        CbcDecrypt(kCommonKey, iv, titleKey, part.key, 16);
    }
    part.encrypted = !unencrypted;
    // The offset in the partition header is relative to the start of the
    // partition (normally 0x20000), not to the disc: without the partition base
    // the clusters are read from the wrong place and nothing decrypts.
    part.dataOffset = uint64_t(partitionOffset) + (uint64_t(Be32(partHeader + 0x2B8)) << 2);
    part.dataSize = (uint64_t(Be32(partHeader + 0x2BC)) << 2);
    if (part.dataOffset == 0 || part.dataSize == 0) return "La partición del juego está vacía.";
    part.userSize = part.encrypted ? (part.dataSize / kCluster) * kUserPerCluster : part.dataSize;
    port_log("[disc] partition at 0x%llX, data at 0x%llX (0x%llX bytes, encrypted=%d)",
             (unsigned long long)partitionOffset, (unsigned long long)part.dataOffset,
             (unsigned long long)part.dataSize, part.encrypted ? 1 : 0);

    uint8_t bootHeader[0x440];
    std::vector<uint8_t> fst;
    std::string fstError;
    if (!ReadFst(part, bootHeader, &fst, &fstError)) return fstError;

    std::vector<FstEntry> entries;
    std::string error;
    if (!ParseFst(fst, &entries, &error)) return error;

    uint64_t total = 0;
    for (const FstEntry& entry : entries) {
        if (!entry.isDir) total += entry.size;
    }
    if (total < 1024 * 1024) return "La tabla de archivos no contiene los datos del juego.";
    if (progress) progress(0, total);

    if (!MakeDirs(outDir)) return "No se pudo crear la carpeta de extracción.";

    // Walk the tree from the root, writing every file with its path.
    struct Walker {
        const std::vector<FstEntry>& entries;
        Partition& part;
        const std::string& outDir;
        const std::function<void(uint64_t, uint64_t)>& progress;
        uint64_t* done;
        uint64_t total;
        bool* cancel;
        std::string error;

        bool Walk(uint32_t index, const std::string& path) {
            const uint32_t end = entries[index].next ? entries[index].next : uint32_t(entries.size());
            for (uint32_t i = index + 1; i < end && i < entries.size(); i++) {
                const FstEntry& entry = entries[i];
                const std::string child = Join(path, entry.name);
                if (entry.isDir) {
                    const std::string dir = Join(outDir, child);
                    if (!MakeDirs(dir)) {
                        error = "No se pudo crear " + dir;
                        return false;
                    }
                    if (!Walk(i, child)) return false;
                    i = entry.next ? entry.next - 1 : i;
                    if (i >= entries.size()) break;
                } else {
                    const std::string file = Join(outDir, child);
                    const size_t slash = file.find_last_of('/');
                    if (slash != std::string::npos && !MakeDirs(file.substr(0, slash))) {
                        error = "No se pudo crear " + file.substr(0, slash);
                        return false;
                    }
                    if (!CopyFile(part, entry, file, done, total, progress, cancel)) {
                        error = *cancel ? "Extracción cancelada."
                                        : "No se pudo escribir " + file + " (¿queda espacio?).";
                        return false;
                    }
                }
            }
            return true;
        }
    };
    uint64_t done = 0;
    // DolphinTool puts the disc's file table under files/ and the partition's
    // boot data under sys/, and the cooker expects exactly that layout (it
    // walks <disc>/files and reads <disc>/sys/main.dol).
    const std::string filesDir = Join(outDir, "files");
    if (!MakeDirs(filesDir)) return "No se pudo crear la carpeta de extracción.";
    Walker walker{entries, part, filesDir, progress, &done, total, cancel, {}, };
    if (!walker.Walk(0, std::string())) return walker.error.empty() ? "No se pudieron extraer los archivos." : walker.error;

    // The file table is not one of its own entries: DolphinTool writes it as
    // sys/fst.bin, and both the cooker and the game read it from there.
    const std::string sysDir = Join(outDir, "sys");
    if (!MakeDirs(sysDir)) return "No se pudo crear la carpeta sys.";
    if (!WriteAll(Join(sysDir, "fst.bin"), fst.data(), fst.size()))
        return "No se pudo escribir sys/fst.bin.";
    // The partition's boot data: boot.bin is the decrypted disc header, bi2.bin
    // follows it, and main.dol is where the cooker takes the error-message
    // archive and the tables from. DolphinTool writes all of them.
    if (!WriteAll(Join(sysDir, "boot.bin"), bootHeader, sizeof bootHeader))
        return "No se pudo escribir sys/boot.bin.";
    if (!WriteRange(part, 0x440, 0x2000, Join(sysDir, "bi2.bin")))
        return "No se pudo escribir sys/bi2.bin.";
    uint8_t apploader[0x20];
    if (part.Read(0x2440, apploader, sizeof apploader)) {
        const uint64_t apploaderSize = 0x20ull + Be32(apploader + 0x14) + Be32(apploader + 0x18);
        if (apploaderSize <= 8ull * 1024 * 1024)
            WriteRange(part, 0x2440, apploaderSize, Join(sysDir, "apploader.img"));
    }
    const uint64_t dolOffset = uint64_t(Be32(bootHeader + 0x420)) << 2;
    uint32_t dolSize = 0;
    if (dolOffset == 0 || !DolSize(part, dolOffset, &dolSize)) {
        return "No se pudo leer sys/main.dol de la imagen.";
    }
    port_log("[disc] main.dol at 0x%llX (%u bytes)", (unsigned long long)dolOffset, dolSize);
    if (!WriteRange(part, dolOffset, dolSize, Join(sysDir, "main.dol")))
        return "No se pudo escribir sys/main.dol.";
    return std::string();
}

}  // namespace disc
