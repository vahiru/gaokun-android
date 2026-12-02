// SPDX-License-Identifier: Apache-2.0
// Store的主机测试：更换识别模型后的人脸库。库由维度更大的旧模型写成时也能读取；在重新计算出当前模型的
// 特征之前，写回（例如PIN解锁后框架调用的resetLockout）不能让库失去“过期”状态。失败时以非零值退出。
#include "Engine.h"
#include "Store.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace gaokun3::face;

namespace {

int failures = 0;

#define EXPECT(cond)                                                                  \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::fprintf(stderr, "%s:%d: EXPECT(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                               \
        }                                                                             \
    } while (0)

// 特征全部录满（含学到的）、带人脸图的一张脸。
Face fullFace(size_t dim, float v) {
    Face f;
    f.id = 1;
    f.enrolled.assign(kEnrollSamples, std::vector<float>(dim, v));
    f.learned.assign(kMaxLearned, std::vector<float>(dim, v));
    f.crops.assign(kEnrollSamples, std::vector<uint8_t>(kCropBytes, 7));
    return f;
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/gaokun3-face-store-XXXXXX";
    const char* d = mkdtemp(tmpl);
    if (!d) return 2;
    const std::string dir = d;
    {
        // 旧模型：1024维，学到的特征也已录满，文件大于当前模型能写出的最大文件。
        Store s(dir);
        EXPECT(s.load("old", 1024));
        s.authenticatorId = 5;
        s.faces.push_back(fullFace(1024, 0.5f));
        EXPECT(s.save());
    }
    {
        Store s(dir);
        EXPECT(s.load("new", 512));
        EXPECT(s.stale);
        EXPECT(s.faces.size() == 1);
        if (s.faces.size() == 1) {
            EXPECT(s.faces[0].enrolled.empty() && s.faces[0].learned.empty());
            EXPECT(s.faces[0].crops.size() == kEnrollSamples);
        }
        // 重新计算之前的一次写回。
        s.failures = 0;
        EXPECT(s.save());
    }
    {
        Store s(dir);
        EXPECT(s.load("new", 512));
        EXPECT(s.stale);
        EXPECT(s.authenticatorId == 5);
        EXPECT(s.faces.size() == 1 && s.faces[0].crops.size() == kEnrollSamples);
        // 重新计算出当前模型的特征后，按当前模型写回。
        if (s.faces.size() == 1) s.faces[0].enrolled.assign(kEnrollSamples, std::vector<float>(512, 0.25f));
        s.stale = false;
        EXPECT(s.save());
    }
    {
        Store s(dir);
        EXPECT(s.load("new", 512));
        EXPECT(!s.stale);
        EXPECT(s.faces.size() == 1 && s.faces[0].enrolled.size() == kEnrollSamples &&
               s.faces[0].enrolled[0][3] == 0.25f);
    }
    {
        // 过期的库删掉人脸后按当前模型写回。
        Store s(dir);
        EXPECT(s.load("newer", 512));
        EXPECT(s.stale);
        s.faces.clear();
        EXPECT(s.save());
    }
    {
        Store s(dir);
        EXPECT(s.load("newer", 512));
        EXPECT(!s.stale && s.faces.empty());
    }
    {
        // 旧模型写下的空库（删除人脸后换了模型）：不算过期，录入的新脸按当前模型写回。
        Store s(dir);
        EXPECT(s.load("old", 1024));
        EXPECT(s.save());
    }
    {
        Store s(dir);
        EXPECT(s.load("new", 512));
        EXPECT(!s.stale);
        Face f = fullFace(512, 0.75f);
        f.learned.clear();
        s.faces.push_back(f);
        s.authenticatorId = 9;
        EXPECT(s.save());
    }
    {
        Store s(dir);
        EXPECT(s.load("new", 512));
        EXPECT(!s.stale);
        EXPECT(s.faces.size() == 1 && s.faces[0].enrolled.size() == kEnrollSamples &&
               s.faces[0].enrolled[0][0] == 0.75f);
    }
    unlink((dir + "/gaokun3-face.db").c_str());
    rmdir(dir.c_str());
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
