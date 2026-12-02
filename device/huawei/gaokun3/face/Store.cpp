// SPDX-License-Identifier: Apache-2.0
// 格式（小端）："GK3F" | 版本（u32，为1）| 模型标识长度（u32）| 模型标识 | 特征维数（u32）| authenticatorId（i64）|
// SID（i64）| 失败次数（u32）| 人脸数（u32）| 每张脸：id（i32）、录入特征数、学到的特征数与人脸图数（各u32）、
// 特征（float）、人脸图（112x112x3字节）| SHA-256（覆盖前面全部字节）。
#include "Store.h"

#include "Engine.h"

#include <android-base/logging.h>
#include <fcntl.h>
#include <openssl/sha.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace gaokun3::face {
namespace {

constexpr uint32_t kVersion = 1;
constexpr size_t kMaxModelId = 128;
// 特征维度的上限，也用于文件大小的上限：库可能由维度不同的另一个识别模型写成。
constexpr size_t kMaxDim = 4096;

class Writer {
  public:
    template <typename T> void put(T v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        b.insert(b.end(), p, p + sizeof(T));
    }
    void bytes(const void* p, size_t n) {
        const auto* q = static_cast<const uint8_t*>(p);
        b.insert(b.end(), q, q + n);
    }
    std::vector<uint8_t> b;
};

class Reader {
  public:
    Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    template <typename T> bool get(T* v) { return bytes(v, sizeof(T)); }
    bool bytes(void* out, size_t n) {
        if (n > n_ - i_) return false;
        memcpy(out, p_ + i_, n);
        i_ += n;
        return true;
    }
    bool done() const { return i_ == n_; }
  private:
    const uint8_t* p_;
    size_t n_, i_ = 0;
};

constexpr size_t kMaxFileSize = 64 + kMaxModelId +
                                kMaxFaces * (16 + (kEnrollSamples + kMaxLearned) * kMaxDim * 4 + kEnrollSamples * kCropBytes) +
                                SHA256_DIGEST_LENGTH;

}  // namespace

bool Store::load(const std::string& modelId, size_t embeddingSize) {
    modelId_ = modelId;
    embeddingSize_ = embeddingSize;
    authenticatorId = secureUserId = 0;
    failures = 0;
    stale = false;
    faces.clear();
    const int fd = open(path_.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) return true;
        PLOG(ERROR) << "Face store open";
        return false;
    }
    struct stat st{};
    std::vector<uint8_t> b;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 0777) == 0600 &&
              size_t(st.st_size) > SHA256_DIGEST_LENGTH && size_t(st.st_size) <= kMaxFileSize;
    if (ok) {
        b.resize(size_t(st.st_size));
        ok = read(fd, b.data(), b.size()) == ssize_t(b.size());
    }
    close(fd);
    if (!ok) { LOG(ERROR) << "Face store: unexpected file type, owner, mode or size"; return false; }
    uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256(b.data(), b.size() - sizeof(digest), digest);
    if (memcmp(digest, b.data() + b.size() - sizeof(digest), sizeof(digest))) {
        LOG(ERROR) << "Face store: checksum mismatch";
        return false;
    }
    Reader r(b.data(), b.size() - sizeof(digest));
    char magic[4];
    uint32_t version = 0, idLen = 0, dim = 0, n = 0;
    std::string id;
    if (!r.bytes(magic, 4) || memcmp(magic, "GK3F", 4) || !r.get(&version) || version != kVersion ||
        !r.get(&idLen) || idLen > kMaxModelId) {
        LOG(ERROR) << "Face store: unknown format";
        return false;
    }
    id.resize(idLen);
    if (!r.bytes(id.data(), idLen) || !r.get(&dim) || !r.get(&authenticatorId) || !r.get(&secureUserId) ||
        !r.get(&failures) || !r.get(&n) || n > kMaxFaces) {
        LOG(ERROR) << "Face store: truncated header";
        return false;
    }
    for (uint32_t k = 0; k < n; k++) {
        Face f;
        uint32_t ne = 0, nl = 0, nc = 0;
        if (!r.get(&f.id) || !r.get(&ne) || !r.get(&nl) || !r.get(&nc) || ne > kEnrollSamples ||
            nl > kMaxLearned || nc > kEnrollSamples || dim == 0 || dim > kMaxDim) {
            LOG(ERROR) << "Face store: bad record";
            return false;
        }
        std::vector<std::vector<float>> all(ne + nl, std::vector<float>(dim));
        for (auto& e : all)
            if (!r.bytes(e.data(), dim * sizeof(float))) { LOG(ERROR) << "Face store: truncated"; return false; }
        f.crops.assign(nc, std::vector<uint8_t>(kCropBytes));
        for (auto& c : f.crops)
            if (!r.bytes(c.data(), c.size())) { LOG(ERROR) << "Face store: truncated"; return false; }
        f.enrolled.assign(all.begin(), all.begin() + ne);
        f.learned.assign(all.begin() + ne, all.end());
        faces.push_back(std::move(f));
    }
    if (!r.done()) { LOG(ERROR) << "Face store: trailing bytes"; return false; }
    // 没有人脸时无须重新计算，直接当作当前模型的库：否则之后录入的新脸会按旧模型的标识写回。
    if ((id != modelId || dim != embeddingSize) && !faces.empty()) {
        // 另一个识别模型的特征不能比较；保留录入的人脸图，以便重新计算。
        LOG(WARNING) << "Face store from model " << id << ", now " << modelId << ": features dropped";
        stale = true;
        staleModelId_ = id;
        staleSize_ = dim;
        for (Face& f : faces) f.enrolled.clear(), f.learned.clear();
    }
    return true;
}

bool Store::save() {
    // 过期的库在重新计算出当前模型的特征之前，仍按原模型写回：否则在那之前的任何一次写入（例如PIN解锁后
    // 框架调用的resetLockout）都会把它变成“当前模型、没有特征”的库，再也不会重新计算。
    if (faces.empty()) stale = false;
    const std::string& id = stale ? staleModelId_ : modelId_;
    const size_t dim = stale ? staleSize_ : embeddingSize_;
    Writer w;
    w.bytes("GK3F", 4);
    w.put(kVersion);
    w.put(uint32_t(id.size()));
    w.bytes(id.data(), id.size());
    w.put(uint32_t(dim));
    w.put(authenticatorId);
    w.put(secureUserId);
    w.put(failures);
    w.put(uint32_t(faces.size()));
    for (const Face& f : faces) {
        w.put(f.id);
        w.put(uint32_t(f.enrolled.size()));
        w.put(uint32_t(f.learned.size()));
        w.put(uint32_t(f.crops.size()));
        for (const auto* set : {&f.enrolled, &f.learned})
            for (const auto& e : *set) {
                if (e.size() != dim) { LOG(ERROR) << "Face store: feature size"; return false; }
                w.bytes(e.data(), e.size() * sizeof(float));
            }
        for (const auto& c : f.crops) {
            if (c.size() != kCropBytes) { LOG(ERROR) << "Face store: crop size"; return false; }
            w.bytes(c.data(), c.size());
        }
    }
    uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256(w.b.data(), w.b.size(), digest);
    w.bytes(digest, sizeof(digest));
    const std::string tmp = path_ + ".tmp";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) { PLOG(ERROR) << "Face store: create"; return false; }
    bool ok = fchmod(fd, 0600) == 0 && write(fd, w.b.data(), w.b.size()) == ssize_t(w.b.size()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (ok && rename(tmp.c_str(), path_.c_str()) == 0) {
        const int dfd = open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) { fsync(dfd); close(dfd); }
        return true;
    }
    PLOG(ERROR) << "Face store: write";
    unlink(tmp.c_str());
    return false;
}

}  // namespace gaokun3::face
