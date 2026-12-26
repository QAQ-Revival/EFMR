#include "compute/file_textures.h"
#include "vulkan/draw/file_meshes.h"
#include "vulkan/frame/memory_budget.h"
#include "vulkan/api.h"
#include <cstring>
#include <fstream>
#include <iostream>

#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed at "<<__LINE__<<": "<<#x<<"\n";return 1;}} while(0)
using namespace ef;
namespace {
constexpr uint64_t MiB=1ull<<20;
std::shared_ptr<Texture> image() {
    auto t=std::make_shared<Texture>();
    t->width=t->height=4096;t->mips=1;
    t->format=VK_FORMAT_R8G8B8A8_UNORM;
    t->allocation=64*MiB;
    return t;
}

int reload_meshes() {
    struct Mesh { Bytes bytes; unsigned maximum{}; };
    FileMeshes<Mesh> files;
    namespace fs=std::filesystem;
    const auto dir=fs::absolute("residency-case");
    fs::create_directories(dir);
    const auto path=dir/"mesh.vb";
    auto write=[&](const char *text){std::ofstream(path,std::ios::binary)<<text;};
    auto create=[](const Data &data){return std::make_shared<Mesh>(*data.bytes);};
    write("abc");
    const auto stamp=fs::last_write_time(path);
    Data first,alias,again,updated,missing;
    first.file=updated.file=missing.file=path;
    // Equivalent separators must find the same resident mesh and bounds,
    // including the first lookup after a reload.
    alias.file=again.file=fs::path(dir.native()+L"//mesh.vb");
    auto pinned=files.get(first,create);
    CHECK(pinned && files.get(alias,create)==pinned && !alias.bytes);
    pinned->maximum=42;
    files.reload(100);
    auto same=files.get(again,create);
    CHECK(same==pinned && same->maximum==42 && files.reused==1 && files.savedBytes==3);
    CHECK(files.get(again,create)==pinned && files.reused==1);
    files.reload(150);
    write("abd");
    fs::last_write_time(path,stamp);
    auto current=files.get(updated,create);
    CHECK(current && current!=pinned && files.changed==1 && files.uploaded==6 && !current->maximum);
    CHECK(current->bytes.back()=='d' && pinned->bytes.back()=='c');
    files.reload(200);
    write("");
    CHECK(!files.get(missing,create));
    std::weak_ptr stale=current;
    current.reset();
    files.expire(201,false); CHECK(!stale.expired());
    files.expire(202,true); CHECK(stale.expired());
    write("new");
    auto fresh=files.get(missing,create);
    CHECK(fresh && fresh->bytes.front()=='n');
    files.reload(210);
    stale=fresh;fresh.reset();
    files.expire(330,false);
    CHECK(stale.expired() && pinned->maximum==42);
    return 0;
}

int shared_images() {
    FileTextures files;
    const FileVersion version{4,9,8,1,2,3,42};
    Data first,other,color;
    first.file="a.dds";other.file="b.dds";color.file="c.dds";
    color.format="r8g8b8a8_unorm_srgb";
    files.add(first,image(),version);
    FileTextures::Probe missing,source;
    source.version=version;
    CHECK(!files.alias(other,missing) && !files.alias(color,source) && !files.alias(other,source,1024));
    auto pin=files.alias(other,source);
    CHECK(pin && pin==first.uploaded() && files.bytes==64*MiB && files.shared==1);
    files.frame(3500);
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    files.frame(3600);
    CHECK(!files.evicted && other.uploaded()==pin);
    pin.reset();
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    files.frame(3700);
    CHECK(files.evicted==1 && !files.bytes && files.freed==64*MiB);
    CHECK(!other.uploaded() && !first.uploaded() && !files.alias(other,source));
    return 0;
}

int independent_images(bool journal) {
    namespace fs=std::filesystem;
    const auto root=fs::absolute("residency-case");
    fs::create_directories(root);
    Data a,b,c;
    a.file=root/"first.dds";b.file=root/"copy.dds";c.file=root/"different.dds";
    Bytes pixels(65536,0);
    auto save=[&](Data &d) {
        std::ofstream(d.file,std::ios::binary).write(reinterpret_cast<char *>(pixels.data()),pixels.size());
    };
    save(a);save(b);
    pixels[4096]=1; // outside every sampled window
    save(c);
    FileTextures files;
    auto load=[&](Data &d) {
        FileTextures::Probe probe;
        probe.open(d.file);
        if (!journal) probe.version={};
        if (auto hit=files.alias(d,probe)) return hit;
        auto t=image();
        files.add(d,t,probe.version,0,probe.stamp);
        return t;
    };
    auto pin=load(a);
    CHECK(load(b)==pin && files.bytes==64*MiB);
    // The source path now has c's contents. A byte comparison against
    // the new file cannot establish what the original upload contained.
    save(a);
    CHECK(load(c)!=pin && files.bytes==128*MiB);
    files.frame(3000);
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    files.frame(3100);
    CHECK(files.evicted==1 && files.bytes==64*MiB && files.get(b)==pin);
    pin.reset();
    files.frame(6000);
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    files.frame(6100);
    CHECK(files.evicted==2 && !files.bytes && !a.uploaded() && !b.uploaded());
    CHECK(load(a) && files.bytes==64*MiB);
    return 0;
}

int reload_images() {
    FileTextures files;
    // An F10 that only changes menu scripts should not upload an
    // unchanged texture again. Look up each resident file at most once.
    namespace fs=std::filesystem;
    auto dir=fs::absolute("residency-case");
    fs::create_directories(dir);
    const auto path=dir/"source.dds",swap=dir/"new.dds";
    std::ofstream(path)<<"one";
    auto time=fs::last_write_time(path);
    Data first,second,third,explicitColor;
    explicitColor.format="r8g8b8a8_unorm_srgb";
    first.file=second.file=third.file=explicitColor.file=path;
    auto version=file_version(path);
    files.add(first,image());
    auto old=first.uploaded();
    files.reload();
    CHECK(!files.get(first) && old && !files.bytes);
    if (!version) {fs::remove(path);return 0;}
    {
        // A second path is replaced between reloads. Revalidating the
        // original first must not let the replaced path skip its own check.
        FileTextures aliases;
        Data a,b;
        a.file=path;
        b.file=swap;
        aliases.add(a,image(),version);
        FileTextures::Probe original;
        original.version=version;
        auto pin=aliases.alias(b,original);
        std::ofstream(swap)<<"two";
        aliases.reload();
        CHECK(aliases.get(a)==pin && !aliases.get(b) && !b.uploaded());
        CHECK(aliases.invalidated==1 && aliases.bytes==64*MiB);
        aliases.add(b,image(),file_version(swap));
        CHECK(aliases.get(b)!=pin && aliases.bytes==128*MiB);
    }
    files.add(first,image(),version);
    auto pinned=first.uploaded();
    files.reload();
    CHECK(!files.revalidated && files.bytes==64*MiB);
    CHECK(files.get(second)==pinned && files.revalidated==1);
    CHECK(files.get(third)==pinned && files.revalidated==1);
    CHECK(!files.get(explicitColor));

    // Keep both the length and write time, but replace the file itself.
    std::ofstream(swap)<<"two";
    fs::last_write_time(swap,time);
    fs::rename(swap,path);
    CHECK(files.get(second)==pinned);
    files.reload();
    CHECK(!files.get(first) && !files.get(second) && files.invalidated==1);
    CHECK(!files.bytes && pinned);
    files.add(second,image(),file_version(path));
    CHECK(files.get(third)==second.uploaded() && second.uploaded()!=pinned);
    // An in-place change with a restored mtime must also invalidate.
    std::ofstream(path)<<"six";
    fs::last_write_time(path,time);
    files.reload();
    CHECK(!files.get(third) && files.invalidated==2 && !files.bytes);
    files.add(third,image(),file_version(path));
    files.reload();
    files.frame(18000);
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    fs::remove(path);
    CHECK(!files.get(first) && !files.bytes && files.invalidated==3);
    files.frame(18001);

    std::ofstream(path)<<"one";
    files.add(first,image(),file_version(path));
    files.reload();
    CHECK(files.bytes==64*MiB);
    files.reload();
    CHECK(!files.bytes && !first.uploaded());
    fs::remove(path);
    return 0;
}
}

int main() {
    FileTextures files;
    files.frame(100);
    Data a,b,explicitColor;
    a.file=b.file=explicitColor.file=L"same.dds";
    explicitColor.format="r8g8b8a8_unorm_srgb";
    files.add(a,image());
    CHECK(!files.get(explicitColor));
    CHECK(files.get(b)==a.uploaded() && b.width==4096 && b.format=="dxgi28");
    CHECK(files.bytes==64*MiB && files.shared==1);
    auto alias=b;
    auto recording=b.uploaded();
    files.frame(5000);
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    files.frame(5010);
    CHECK(files.evicted==0 && recording==alias.uploaded());
    recording.reset();
    files.budget(1100*MiB,1000*MiB,1600*MiB);
    // A label or outfit reused after the sample is still live.
    CHECK(files.get(alias));
    files.frame(5020);
    CHECK(files.evicted==0);
    files.frame(8000);
    files.budget(350*MiB,1000*MiB,1600*MiB);
    files.frame(8010);
    CHECK(files.evicted==0);
    files.budget(950*MiB,1000*MiB,1600*MiB);
    files.frame(8020);
    CHECK(files.evicted==1 && !a.uploaded() && !b.uploaded() && !alias.uploaded());
    CHECK(files.bytes==0 && files.freed==64*MiB);
    files.add(a,image());
    auto edited=a;
    edited.texture=image();
    CHECK(edited.uploaded()!=files.get(a));
    recording=a.uploaded();
    files.clear();
    CHECK(recording && edited.uploaded() && !files.bytes);
    recording.reset();
    CHECK(!a.uploaded() && edited.uploaded());
    // A reduced material copy is its own entry. It keeps the file's own
    // description and never stands in for the full-size upload.
    Data material;
    material.file=L"same.dds";
    auto reduced=image();
    reduced->width=reduced->height=1024;
    files.add(material,reduced,{},1024);
    CHECK(!files.get(material) && files.get(material,1024)==reduced && !material.width && !material.uploaded());
    files.add(material,image());
    CHECK(files.get(material,1024)==reduced && material.width==4096);
    files.clear();
    reduced.reset();

    // No budget extension. Limit only reloadable images by heap size.
    for (int i=0;i<9;i++) {
        Data file;
        file.file=std::to_string(i)+".dds";
        files.add(file,image());
    }
    files.frame(11000);
    files.budget(0,0,6*64*MiB);
    files.frame(11010);
    CHECK(files.bytes==5*64*MiB);
    files.frame(11020);
    CHECK(files.bytes==64*MiB && files.peak==9*64*MiB);
    files.clear();

    CHECK(!shared_images());
    CHECK(!independent_images(true));
    CHECK(!independent_images(false));
    CHECK(!reload_images());
    CHECK(!reload_meshes());
    vk::MemoryBudget budget;
    VkPhysicalDeviceMemoryProperties props{};
    props.memoryHeapCount=3;
    props.memoryHeaps[0]={10000*MiB,0};
    props.memoryHeaps[1]={512*MiB,VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    props.memoryHeaps[2]={8192*MiB,VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    auto gpu=reinterpret_cast<VkPhysicalDevice>(1);
    budget.start(gpu,props,VK_API_VERSION_1_2);
    CHECK(budget.capacity==8192*MiB && !budget.gpu);
    vk::api.EnumerateDeviceExtensionProperties=[](VkPhysicalDevice,const char *,u32 *count,VkExtensionProperties *extensions) {
        *count=1;
        if (extensions) std::memcpy(extensions[0].extensionName,VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,sizeof(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME));
        return VK_SUCCESS;
    };
    vk::api.GetPhysicalDeviceMemoryProperties2=[](VkPhysicalDevice,VkPhysicalDeviceMemoryProperties2 *p) {
        p->memoryProperties.memoryHeapCount=3;
        auto *stats=static_cast<VkPhysicalDeviceMemoryBudgetPropertiesEXT *>(p->pNext);
        stats->heapBudget[2]=7300*MiB;stats->heapUsage[2]=7100*MiB;
    };
    budget.start(gpu,props,VK_API_VERSION_1_2);
    CHECK(budget.due(12) && !budget.due(1011) && budget.due(1012));
    budget.sample();
    CHECK(budget.usage==7100*MiB && budget.limit==7300*MiB && budget.peak==budget.usage);
}
