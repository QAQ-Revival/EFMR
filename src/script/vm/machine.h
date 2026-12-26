#pragma once
#include "script/program.h"
#include "efmi/file_version.h"
#include "efmi/quantized_shape.h"
#include "script/material_fields.h"
#include "rig/skeleton.h"
#include "rig/pose_links.h"
#include "rolling_draw.h"
#include "frame_streams.h"
#include <chrono>

namespace ef::script {
struct Machine {
    Program program;
    // Built only for the first files request. A reload swaps the entire VM.
    std::optional<std::vector<std::string_view>> loadedFiles;
    NativeOptions options;
    Frame frame;
    struct Transition {float from,to,start;KeyTiming timing;};
    struct Override {const Key *owner;float previous;};
    std::unordered_map<Id,Transition> transitions;
    std::unordered_map<Id,std::vector<Override>> overrides;
    std::vector<Id> keyPosts;
    // Keys pressed by a control action, released on the next frame.
    std::vector<size_t> controlReleases;
    void control_keys();
    // Lists are immutable for the life of a VM. Repeated execution of
    // one trigger must not count as distinct command sites.
    std::vector<const Instruction *> presetEvents;
    float key_target(Id id);
    void release_key(Key &key);
    void press_key(Key &key,bool back);
    void update_keys();
    // A menu binding has both a menu index and a binding index. A script
    // key has just its index in program.keys.
    struct KeyClaim {u32 index; std::optional<u32> binding;};
    std::optional<KeyClaim> single_key_owner(std::string_view key) const;
    void update_presets();
    u32 frameNo=1,serial{},nextResource{};
    bool aborted{};
    unsigned hiddenUidThisFrame{};
    std::unordered_map<Id,rig::Skeleton> rigs;
    struct IdentityState {
        rig::IdentityPool pool;
        std::array<uint64_t,rig::IdentityPool::limit> generations{};
    };
    struct KeepOriginal {};
    std::unordered_map<Id,IdentityState> identities;
    std::optional<u32> identify(const SkeletonImport &op,const rig::Input &event);
    struct Route {Id query,config;};
    std::vector<Route> routes;
    bool collectingRoutes{};
    struct RoutedInstance {
        Id layout,config;
        u32 ordinal,slot;
        uint64_t generation,revision;
        View original;
        std::array<float,3> position;
    };
    std::optional<RoutedInstance> routedInstance,queriedInstance;
    std::optional<RoutedInstance> lookup_instance(Id layout,Id config,u32 ordinal);
    bool read_records(const View &view,std::span<rig::Observation> records);
    View identity_source(const Address &a,const std::optional<RoutedInstance> &claim,bool inlinePose=false);
    void query_identity(Id query);
    void resolve_routes();
    void lookup_records(Id layout,std::span<rig::Observation> records,std::span<rig::Identity> result) const;
    std::optional<u32> poseSlot;
    Id poseLayout{};
    rig::Selection pose;
    View palette,poseConfig,poseSource;
    View poseMatrices;
    RollingDraws rollingDraws;
    bool rollingPose{};
    float poseScale{};
    using PoseKey=std::tuple<Id,u32,uint64_t,u32,float>;
    std::map<PoseKey,std::weak_ptr<const rig::PoseTicket>> waiting;
    std::unordered_map<uint64_t,u32> posePasses;
    float pose_pass();
    PoseKey pose_key(u32 component) const;
    void require_pose(Id part,Id mask);
    void publish_pose(u32 component,const rig::Skeleton &rig);
    void import_skeleton(Id command);
    float pose_status(SV field,std::optional<u32> component={}) const;
    View &skeleton_config();
    struct ShapeResult {
        struct Source {
            std::weak_ptr<Data> data;
            uint64_t revision;
            size_t offset,length;
            float weight;
        };
        std::vector<Source> sources;
        struct Active {Id source,indices;float weight;};
        std::vector<Active> active;
        std::vector<ShapeWeight> weights,pending;
        View output;
        uint64_t revision{};
    };
    std::unordered_map<Id,ShapeResult> shapes;
    void apply_shape(Id id);
    void apply_quantized(const Shape &shape,ShapeResult &last);
    void apply_proportions(Id id);
    // A key retains the existing owner*8+lowBits ABI. Distinct actors can
    // share those bits. Scan only the live roots, never every possible slot.
    struct Anchor {std::array<float,3> root{},previous{};float scale{};u32 frame{},key{};};
    std::vector<Anchor> anchors,followCandidates;
    u32 scaledFrame{};
    std::array<u32,32> ownerScaled{};
    static bool recent(u32 frame,u32 now) {return frame && now-frame<=1;}
    bool follow_active() const {return recent(scaledFrame,frameNo);}
    void follow_anchor(Id id);
    void follow(Id id);
    void assign_binding(Id id,View &dst,View value);
    size_t budget{};
    const Input *input{};
    Output *out{};
    Slots slots;
    std::array<View,9> targets{};
    std::vector<OverlayItem> menu;
    std::unordered_map<const Data *,uint16_t> clearedLayers;
    ef::menu::Focus menuFocus;
    std::optional<ef::menu::Point> menuPad;
    void update_menus();
    void palette_command(Id id,bool draw,unsigned depth);
    const MaterialRule *material{};
    void capture_legacy(Packet &packet);
    bool smooth_normal_enabled() const;
    struct AppliedMaterial {
        std::array<View,3> active;
        View cutout,rain,emission,discard;
        std::array<float,AppliedCount> controls{};
        std::shared_ptr<const Glow> effects;
        std::optional<bool> noFade;
        bool applied{};
        bool bind(const Input &input,DrawSlots *slots,const NativeOptions &options) const;
        void capture(const Input &input,Packet &packet,const NativeOptions &options);
    };
    struct NativeMaterial : AppliedMaterial {
        std::array<View,3> pending;
        View glow,pendingCutout,pendingRain,pendingDiscard;
        std::array<float,5> parameters=colorDefaults;
        void apply_effects();
        View &texture(SV field);
    };
    std::optional<NativeMaterial> native;
    struct SavedMaterial { NativeMaterial values; bool activeOnly; };
    std::vector<SavedMaterial> materialStack;
    const List *drawing{};
    std::map<std::pair<const GraphicsPass *,u32>,std::shared_ptr<const GraphicsPass>> rebound;
    std::shared_ptr<const GraphicsPass> active_graphics(const GraphicsPass &pass,const DrawSlots &bindings);
    // One marker per snapshot, followed by the touched pixel slots. An empty
    // snapshot must still undo bindings introduced by a nested command.
    struct SavedTexture { u32 slot=SlotTable<128>::size(); View view; };
    std::vector<SavedTexture> snapshots;
    bool computeTouched{};
    Compute cs;
    // Operands of the native head and height commands. Constructing all of a
    // Compute costs more than either of its small kernels.
    Compute kernel;
    InstanceWindow instance;
    FrameStreams streams;
    struct VertexTimer {
        Statistics &stats;
        std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
        ~VertexTimer() {stats.vertexNs+=uint64_t((std::chrono::steady_clock::now()-start).count());}
    };
    // One 256-byte record of an instance array, read once per draw.
    std::span<const unsigned char> record_bytes(View window,size_t record=0);
    View copy_input(const View &view);
    Dispatch dispatch;
    struct CheckedTexture {Id id{};std::optional<int> element;};
    CheckedTexture checkedTexture;
    float frameScale=1;
    std::map<string,float> saved;
    std::unordered_set<Id> changedValues;
    bool loadedValues{};
    // Commands can abort before their matching unbind and post commands.
    // Save the first value of each modified symbol for this draw only.
    struct SavedValue { Id id,alias; float value; bool dirty; };
    struct SavedBinding { Symbol *symbol; View view; bool assigned; };
    std::vector<SavedValue> savedValues;
    bool menuTransaction{};
    std::vector<SavedBinding> savedBindings;
    struct SavedElement {
        Pool *pool;
        int index;
        bool scalar{},present{};
        Pool::Entry expiry{};
        float value{};
        View resource;
    };
    std::vector<SavedElement> savedElements;
    int write_element(Id id,int index,bool scalar);
    void finish_ranges(bool failed);
    struct ImageCopy {
        std::shared_ptr<Data> source,target;
        bool missing{};
    };
    std::vector<ImageCopy> imageCopies;
    std::array<float,1024> savedParams;
    bool paramsSaved{};

    struct LegacyValues {
        std::vector<std::pair<Id,float>> values;
        FileVersion version;
        bool current(const fs::path &file) const;
    };
    fs::path legacy_file(const fs::path &root) const;
    std::optional<LegacyValues> preload_legacy(const fs::path &root) const;
    void initialize(const fs::path &root,const LegacyValues *legacy=nullptr);
    bool omit_unavailable_texture();
    void remember_value(Id id);
    void finish_values(bool failed);
    void finish_draw(bool failed);
    Id target(Id id) const {
        for (int n=0;n<24 && id;++n) {
            if (!program.symbols[id].alias) return id;
            id=program.symbols[id].alias;
        }
        if (id) throw Fault{"reference cycle"};
        return id;
    }
    Output execute(const Input &draw);
    void run(Id id, unsigned depth=0);
    void set_material(const Instruction &instruction);
    void bind(const Transfer &transfer);
    void assign(const Transfer &transfer,View value,std::optional<int> element={});
    struct Range { Id name{}; int first{}; u32 count{}; bool pool{}; };
    Range resolve_range(const Address &address);
    void bind_range(const Transfer &transfer);
    void fill_pool(Id pool,float value);
    void clear_resource(const ClearCommand &command);
    View &range_view(const Range &range,u32 index);
    View &pool_item(Id id,int index);
    Pool &pool_state(Id id);
    std::array<u32,5> indirect_arguments(const Instruction &i);
    void dispatch_shader(const List &list,const Instruction &i);
    void present_frame(const Frame &f);
    void update_animations();
    void inherit_animations(const Machine &previous);
    void specialize_comparisons();
    // Most operands are plain numbers and variables. Read those in place.
    float eval(Id id) {
        const auto &e=program.exprs[id];
        if (e.op==Code::Num) return e.value;
        if (e.op==Code::Scalar) return program.symbols[e.a].val;
        if (e.op==Code::ScalarEq) return program.symbols[e.a].val==e.value;
        return evaluate(e);
    }
    float evaluate(const Expr &e);
    float read(Id id);
    float read_filter(Id id);
    float query(const Expr &e);
    void set(Id id,float value);
    Id indexed_slot(Id id,Id index);
    enum class Access { Read, Update, Replace };
    View &view(Id id,Id index=0,Access access=Access::Read);
    View source(const Address &a);
    View original_view(const Address &a);
    bool select_region(View &view,const Address &a,bool copying);
    int pool_index(Id id,float key,bool assign=false);
    void init_view(Id id);
    void texture_desc(Data &data,const Decl &decl);
    void emit(const Instruction &cmd);
    void capture(Packet &packet);
    void draw_text(u32 count,u32 start);
    bool clear_overlay(const View &view,const std::array<float,4> &color);
    void draw_overlay(const Instruction &i);
    void check_texture(Id id,std::optional<int> element,unsigned depth,Id phase);
    void record_fault(const string &reason) {
        ++program.stats.errors;
        if (program.failures.size()<512 || program.failures.contains(reason)) ++program.failures[reason];
        if (out) { out->failed=true; if (out->reason.empty()) out->reason=reason; }
    }
    // Chord names belong to the bindings, immutable from initialization
    // until reload. Only the latched input is shared, never the press edge.
    std::unordered_map<SV,std::optional<bool>> chordSamples;
    bool sample_chord(SV chord) {
        auto &sample=chordSamples[chord];
        if (!sample) sample=frame.pressed(chord);
        return *sample;
    }
};
} // namespace ef::script
