#pragma once
#include "scripts.h"
#include "draw_match.h"
#include "efmi/core_kernels.h"
#include "symbols.h"
#include "rig/identity.h"
#include "menu/controller.h"
#include "palette.h"
#include <climits>
#include <map>

namespace ef::script {
constexpr Id none = 0;

enum class Code : unsigned char {
    Num,Value,Index,Query,FloorDiv,Identity,Neg,Not,Inv,Add,Sub,Mul,Div,Rem,Pow,
    Eq,Ne,Identical,Different,Lt,Le,Gt,Ge,Or,And,Bor,Band,Bxor,Shl,Shr,Func,Scalar,
    ScalarEq,ScalarNe,ScalarLt,ScalarLe,ScalarGt,ScalarGe
};
struct Expr {
    Code op{};
    Id a{},b{},c{};
    float value{};
};
enum class Op : unsigned char {
    Branch, Jump, Set, SetPool, Call, Alias, Bind, Clear, Skip, Draw, Instanced, Dispatch,
    Check, Wide, Invalid, Render, Store, Caller, AutoVertices, AutoIndexed, AutoInstanced,
    MaterialTexture, ApplyTextures, ClearMaterial, GlowTexture, GlowParameter, ApplyEffects,
    CutoutTexture, RainTexture, ClearTextures, ClearEffects, SaveMaterial, RestoreMaterial, DiscardTexture,
    ActiveTexture, ActiveParameter, ImportSkeleton, RequirePose, Shape, Proportions, NoFade, Translucent, Preset,
    Abort, ResetLimit, CheckRange, FillPool, CaptureOrOpaque, BindBackBuffer, IdentityQuery,
    DrawIndirect, RenderIndirect, DispatchIndirect, Palette, NativeTranslucent, FollowAnchor, Follow,
    BranchInstances
};
struct Instruction {
    Op op;
    Id a{},b{},c{};
};
// The third operand of Call and Check selects the callee's phases.
enum Invocation : Id { Inherit, PostOnly, Together };
constexpr Id allElements=UINT32_MAX;
struct Address { Id name{}, index{}, offset{}, length{}, last{}; };
struct ClearCommand {
    Address dest;
    std::array<float,4> values{};
    std::array<u32,4> bits{};
    bool integer{},outsideInteger{},depth{},stencil{},window{};
};
struct Proportions {
    Id output{},scale{},count{},bone{},weight{};
    Address config,vertices,field,palette;
};
// follow_anchor uses key, window and scale. follow uses the rest.
struct FollowOp {
    Id key{},scale{},output{},owner{},inner{},outer{},vertical{},moved{};
    Address window;
};
struct SkeletonLayout {
    struct Part {u32 offset{},bones{};std::vector<Id> maps,corrections;};
    struct Weight {u32 rows{},columns{};Id resource{};};
    u32 bones{},instances{};
    std::vector<Part> parts;
    std::map<std::pair<u32,u32>,Weight> weights;
    std::optional<float> meshScale;
    std::optional<rig::IdentityConfig> identification;
    // Entries outside the palette opt into identity lookup without a pose.
    std::array<u32,64> identityLods{};
};
struct SkeletonImport {
    Id layout{},component{},lod{},slot{},instance{},scale{};
    Address config,matrices,identityConfig;
    bool identityOnly{},observe{},confirmed{};
};
struct IdentityQuery {
    Id layout{},record{},slot{},callback{};
    Address config;
};
struct Shape {
    struct Target {Id source,weight,indices;};
    Id destination{},base{};
    std::vector<Target> keys;
    struct Quantized {
        Id config,vertices,offsets;
        std::vector<std::pair<u32,Id>> weights;
    };
    std::optional<Quantized> quantized;
};
struct Transfer { Address to,from; bool copy{},description{},unlessNull{}; };
struct Iteration {u32 count{},input{},output{},instructions{};};
struct FrameLimit {
    u32 maximum{},frame{},used{};
    bool acquire(u32 now) {
        if (!maximum) return true;
        if (frame!=now) {frame=now;used=0;}
        if (used>=maximum) return false;
        ++used;
        return true;
    }
};
struct List {
    std::vector<Instruction> code;
    fs::path shader;
    fs::path vertex,pixel;
    std::shared_ptr<GraphicsPass> graphics;
    FrameLimit executions;
    Id post{};
    CoreKernel kernel{};
    bool custom{},core{},textLayout{},textDraw{},nativeCommand{},inlinePost{};
    // A ShaderOverride that only acts while some follow anchor is scaled.
    bool scaledOnly{};
};
struct Decl {
    fs::path path;
    string fmt,initial;
    uint16_t viewFormat{};
    Id array{},stride{},width{},height{},mips{},widthMultiplier{},heightMultiplier{};
    bool image{},structured{},texture2D{},multisample{},volume{};
    bool private_color() const {
        return texture2D && !multisample && path.empty() && initial.empty() && viewFormat && width && height;
    }
};
struct Pool {
    std::unordered_map<int,float> values;
    std::unordered_map<int,View> resources;
    enum Mode { Ring, Fifo, Spatial } mode=Ring;
    Id sizeExpr{},radiusExpr{},expireExpr{},initialExpr{},refreshExpr{},resetExpr{},allocateExpr{};
    float initial{};
    int capacity=-1,radius=1;
    u32 expiry=UINT32_MAX,checked{};
    bool refresh{},reset=true,allocate{};
    struct Entry { u32 key{},frame{};bool used{}; };
    std::vector<Entry> objects;
    size_t next{};
};
struct Trigger {
    Id command{}, post{};
    u32 count{};
    bool indexRule{},native{},vertexRule{};
    u32 format{};
    int priority{};
    DrawRange range;
    ImageRange image;
    bool accepts(const DrawArgs &draw,bool scaled=true) const {
        return (draw.vertices?vertexRule:indexRule) && (!count || count==draw.count) && range.matches(draw,scaled);
    }
    std::optional<float> filter;
};
struct BufferRule {
    Id command{},post{};
    int priority{};
    DrawRange draw;
    DrawTest bytes,stride;
    std::optional<float> filter;
    bool matches(const Data &data,const DrawArgs &args) const;
};
struct MaterialRule {
    float filter{};
    std::array<int,3> sources{-1,-1,-1};
    int when=-1;
    Id before{},after{},fadeSwitch{};
    bool shadow{};
    bool converted{},explicitEffects{};
    int rain=-1,discard=-1,glow=-1,cutout=-1,shift=-1,effects=-1,fade=-1;
};
struct KeyTiming {
    u32 ms{};
    bool cosine{};
};
struct KeyStep {
    std::vector<std::pair<Id,Id>> values;
    Id condition{},down{},up{};
    KeyTiming press,release;
};
struct KeyButton {
    std::vector<string> chords;
    float since{};
    bool sampled{},pressed{};
};
// The section header identifies the declaring part even when its first
// directive is in the next part of a joined entry.
struct SectionSource {u32 file{},line{};};
struct Key {
    enum Type { Activate, Hold, Toggle, Cycle, Triggered } type=Activate;
    KeyButton forward,back;
    std::vector<KeyStep> steps;
    int current=-1;
    u32 delay{},releaseDelay{};
    bool wrap=true,smart=true,on{};
    // The declaring file's namespace or path and the section name.
    string scope,section;
    SectionSource source;
    bool restores() const {return type==Hold || type==Toggle || type==Triggered;}
};
struct Preset {
    Key action;
    u32 required=1;
    std::unordered_set<const Instruction *> sources;
    bool excluded{};
};
// A scalar variable that some expression reads but nothing can ever set:
// no declaration, assignment or runtime output. It always reads as zero.
struct UnprovidedRead {
    string name,file;
    u32 line{};
};
struct NativeMenu {
    menu::Controller controller;
    std::vector<Id> variables;
    Id enabled{},character{};
    Id held{};
    std::array<Id,6> outputs{};
    string scope,section;
    SectionSource source;
    bool inputActive{},inputCharacter{};
};

// Compiled command lists, lookups and the symbols they reference. The
// compiler's per-file scope and parser are released before the first draw.
struct Program {
    Statistics stats;
    fs::path userConfig;
    std::unordered_map<string,Id> names;
    Symbols symbols;
    std::vector<Expr> exprs{Expr{}};
    std::vector<Transfer> transfers;
    std::vector<Address> textureChecks;
    std::vector<Address> indirectSources;
    std::vector<ClearCommand> clears;
    std::vector<Iteration> iterations;
    std::unordered_map<Id,SkeletonLayout> skeletons;
    std::vector<SkeletonImport> imports;
    std::vector<IdentityQuery> identityQueries;
    std::vector<Shape> shapes;
    std::vector<Proportions> proportions;
    std::vector<Id> proportionReads;
    std::vector<FollowOp> follows;
    std::unordered_set<uint64_t> computeExtents;
    std::vector<std::array<Id,5>> args;
    std::unordered_map<Id,List> lists;
    std::unordered_map<Id,FrameLimit> copyLimits;
    std::vector<Id> constants,afterConstants,present,post;
    std::vector<std::pair<Id,unsigned>> legacyUidFlags;
    std::unordered_map<Id,Decl> declarations;
    std::unordered_map<Id,Pool> pools;
    std::unordered_map<u32,std::vector<Trigger>> triggers;
    // Format-only filters can be numerous. Only actual commands need a
    // resource lookup during CheckTextureOverride.
    std::vector<Trigger> imageCommands;
    std::vector<BufferRule> bufferRules;
    bool bufferCommands{};
    float buffer_filter(const Data &data,const DrawArgs &args,float fallback=0) const;
    struct ShaderGroup {
        std::vector<Id> ids;
        float filter=1;
        unsigned share{};
    };
    std::unordered_map<uint64_t,ShaderGroup> shaderOverrides;
    std::unordered_map<u32,std::vector<DrawRange>> ranges;
    std::vector<DrawRange> anyCount;
    std::unordered_map<u32,std::vector<DrawRange>> vertexRanges;
    std::vector<DrawRange> anyVertices;
    std::vector<Key> keys;
    std::map<Id,Preset> presets;
    std::map<string,size_t> failures;
    std::vector<ShaderRule> patches;
    std::vector<ShaderIssue> shaderIssues;
    std::vector<ShaderPredicate> predicates;
    std::vector<ShaderPredicate> pipelinePredicates;
    std::vector<NativeMenu> menus;
    struct AnimationClock {
        Id seconds{},frame{},active{};
        bool original{}; // Unmodified time/frame_number of an existing script.
        std::optional<float> previous;
    };
    std::vector<Animation> animations;
    std::vector<AnimationClock> animationClocks;
    std::unordered_map<Id,PaletteBindings> palettes;
    std::vector<Id> menuCommands;
    std::vector<MaterialRule> materials;
    struct { Id mask{},alpha{},channel{},invert{},kind{},composite{}; } translucency;
    // First expression read of each $ variable: source file index and line.
    struct Source { string path; std::vector<std::pair<u32,string>> parts; };
    std::vector<Source> sources;
    std::unordered_map<Id,std::pair<u32,u32>> reads;
    std::vector<UnprovidedRead> unprovided;

    Id intern(string n) {
        auto [it,added]=names.try_emplace(n,Id(symbols.size()));
        if (added) symbols.push_back(std::move(n));
        return it->second;
    }
    // One member of a register family, for an index known only at run time.
    std::unordered_map<Id,std::vector<Id>> elements;
    Id element(Id family,unsigned index) {
        auto &ids=elements[family];
        if (ids.empty()) ids.resize(symbols[family].slot);
        auto &id=ids[index];
        if (!id) id=intern(symbols[family].name+std::to_string(index));
        return id;
    }
    Id expr(Expr e) { exprs.push_back(e); return Id(exprs.size()-1); }
};
} // namespace ef::script
