#include "efmi/rules.h"
#include <cstring>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) { std::cerr << "Check failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)
int main() {
    CHECK(ef::crc32c("123456789", 9) == 0xe3069283);
    alignas(64) unsigned char bytes[4096];
    for (size_t i=0;i<sizeof(bytes);++i) bytes[i]=static_cast<unsigned char>(i*19+(i>>8));
    for (unsigned off:{0,1,2,8,16}) for (unsigned n:{0,6,15,16,17,32,47,48,49,63,64,65,96,119,144,2048,4080}) {
        std::array<unsigned char,4096> copy{};
        ef::copy_mapped(copy.data()+3,bytes+off,n);
        CHECK(!std::memcmp(copy.data()+3,bytes+off,n) && !copy[2] && !copy[n+3]);
        std::array<unsigned char,64> expected{};
        if (n<=64) std::memcpy(expected.data(),bytes+off,n);
        else for (size_t i=0;i<4;++i)
            std::memcpy(expected.data()+16*i,bytes+off+(((n-16)*i/3)&~size_t(15)),16);
        CHECK(ef::region_sample(bytes+off,n)==expected);
    }
    // A full refresh must produce the same sample as the per-frame probe,
    // including a shrinking range and samples exactly on a chunk boundary.
    std::vector<unsigned char> mapped(65536);
    for (size_t i=0;i<mapped.size();++i) mapped[i]=static_cast<unsigned char>(i*23+(i>>9));
    std::array<unsigned char,64> sample;
    for (unsigned off:{0,2,15,16,24}) for (unsigned n:{65501,49168,32784,16385,16384,16383,65,64,48,32,6,0}) {
        const auto *src=mapped.data()+off;
        CHECK(ef::mapped_crc(src,n,37,&sample)==ef::crc32c(src,n,37));
        CHECK(sample==ef::region_sample(src,n));
    }
    fs::path root = "fixtures";
    fs::create_directories(root / "DISABLED-sample");
    std::ofstream(root / "DISABLED-sample/a.ini") << "[TextureOverrideA]\nhash=12345678\nhandling=skip\n";
    std::ofstream(root / "a.ini") << "[TextureOverrideA]\nhash=12345678\nhandling=skip\n";
    std::ofstream(root / "mesh.ib") << "012345";
    std::ofstream(root / "a.vkini") <<
        "\xef\xbb\xbf[TextureOverrideMesh]\r\nhash = AABBCCDD ; comment\n"
        "match_index_count = 9\nmatch_first_index = 3\nhandling=skip\nib=ResourceMesh\ndrawindexed=3, 0, -1\n"
        "[ResourceMesh]\nfilename=mesh.ib\nformat=DXGI_FORMAT_R16_UINT\n"
        "[TextureOverrideUnsupported]\nhash=01234567\nmatch_index_count=6\nmatch_first_index=3\nif $enabled\n"
        "CommandList\\EFMIv1\\Callback_Component_DrawCustom = ref CommandListMesh\nhandling=skip\nendif\n"
        "[TextureOverrideMissing]\nhash=23456789\nhandling=skip\nib=ResourceOther\ndrawindexed=3,0,0\n"
        "[TextureOverrideSkip]\nhash=90abcdef\nmatch_index_count=18\nhandling=skip\n";
    auto p = ef::load(root);
    CHECK(!p.interested(12) && p.interested(9));
    CHECK(p.by_hash.size() == 2 && p.ignored == 2);
    CHECK(p.interested(6) && !p.match(0x01234567, 6, 3));
    CHECK(!p.pending_match(0x01234567, 6, 0) && !p.pending_match(0x01234567, 7, 3));
    CHECK(p.pending_match(0x01234567, 6, 3) && p.pending_match(0x01234567, 6, 3)->callback);
    CHECK(!p.match(0xaabbccdd, 9, 0) && !p.match(0xaabbccdd, 8, 3));
    auto *r = p.match(0xaabbccdd, 9, 3);
    CHECK(r && r->bindings.size() == 1 && r->bindings[0].stride == 2 && r->replacement->base == -1);
    CHECK(p.match(0x90abcdef, 18, 0)->skip);
    p.by_hash[0x90abcdef].push_back(*p.match(0x90abcdef, 18, 0));
    CHECK(!p.match(0x90abcdef, 18, 0));
    return 0;
}
