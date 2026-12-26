#pragma once
#include "efmi/resources.h"
#include "efmi/shader_rule.h"
#include "options.h"

namespace ef {
namespace rig {struct PoseLinks;}
class RedirectBatch;
using Dispatch = std::function<bool(const std::filesystem::path &, Compute &)>;
struct DrawArgs {
    u32 count{},first{};
    int base{};
    u32 instances=1,start{},vertices{};
};
struct Input {
    u32 hash{}, count{}, first{}, instances = 1, start{}, number{};
    int base{};
    DrawArgs arguments() const {return {count,first,base,instances,start,vertices};}
    u32 width = 1, height = 1;
    std::array<u32, 16> vsSize{}, psSize{};
    struct Stage {
        std::array<u32,128> type{},stride{},dimension{};
        std::array<u32,16> cbType{};
        bool declared{},bound{},filterSet{};
    };
    Stage vertex,pixel;
    std::array<u32, 128> imageHashes{};
    std::array<int,3> materials{-1,-1,-1};
    int rainSlot=-1,discardSlot=-1;
    bool singleRainSample{};
    u32 pixelViews{};
    float vertexFilter=-1, pixelFilter=-1;
    std::span<const ShaderCommands> shaderCommands;
    u32 outputs{};
    bool depth{};
    int targetWidth{},targetHeight{};
    unsigned uidControlled{},uidHidden{};
    std::function<View(std::string_view)> resolve;
    u32 vertices{};
    uint64_t posePass{};
    std::span<const std::pair<u32,float>> normalChecks;
    std::optional<FadeRule> fade;
    std::optional<SingleRule> single;
    RedirectBatch *redirect{};
    // Set by an explicit, verified depth-copy completion, never by Present.
    bool redirectAfterCopy{};
    // Unknown interfaces keep the offline VM behaviour. A known mismatch
    // cannot alone justify replaying an otherwise untouched game draw.
    bool allowImplicitGlow=true;
    bool auxiliaryGlow{};
    // The renderer clears this for a pass outside the shader families that
    // the camera fade preference covers.
    bool fadeFamily=true;
    const ShaderHooks *overrides{};
    bool indirect{};
    bool knownTargets{},fullTargetViewport{},translucentLit{},translucentShadow{};
    // VS constant slots that the fragment stage reads alongside the same
    // rolling VS t0 descriptor. Zero for independent stage bindings.
    u32 sharedPoseConfigs{};
};
struct Glow {
    View texture;
    std::array<float,4> shift{0,0,0,1};
};
enum class TargetRoute { Inherit, BackBuffer, Resource, Unsupported };
struct TargetBinding {
    TargetRoute route{};
    bool viewport{},uncached{},depth{},secondaryMask{};
    u32 references{},unbound{};
};
struct GraphicsPass {
    std::filesystem::path vertex,pixel;
    std::vector<std::pair<std::string,std::string>> states;
    bool redirected{},unsupported{};
    std::optional<std::array<u32,4>> blendExpressions;
    TargetBinding target;
    bool vertex_only() const {
        return !vertex.empty() && pixel.empty() && states.empty() && !redirected && !unsupported;
    }
};
struct Opacity {
    View mask;
    float alpha{};
    unsigned channel{};
    bool invert{},lit{};
};
struct Packet {
    DrawSlots slots;
    Draw draw;
    u32 instances{}, start{};
    std::shared_ptr<std::array<float,1024>> params;
    std::shared_ptr<const Glow> glow;
    std::shared_ptr<const GraphicsPass> graphics;
    View cutout,rainSample;
    bool namedMaterial{},noFade{},auxiliaryGlow{};
    std::shared_ptr<const Opacity> opacity;
    bool nonIndexed{};
    u32 maskRule{};
    std::optional<std::array<float,4>> blendConstants;
    bool smoothNormal{};
};
struct Output {
    std::vector<Packet> draws;
    bool matched{}, skip{}, failed{};
    std::string reason;
    bool missingTexture{};
    bool nativeOnly{};
    std::shared_ptr<rig::PoseLinks> poses;
};
struct MaterialFeatures {
    bool glow{},cutout{},rain{},state{},active{},discard{},skeleton{},shape{},identity{},proportions{},menu{},cameraFade{};
    bool identityConfig{},identityOnly{},poseStatus{},menuActions{},menuInput{},menuVisuals{},screenOpener{};
    bool sparseShape{},bindCorrection{},poseDependencies{},posePass{},menuPalette{},translucentDraws{},proportionControls{};
    bool identityComponents{},menuState{},wideIdentity{},quantizedShape{},identityQuery{},identityConfirmed{},weightedBones{};
    bool followScale{},animation{};
};
struct Statistics {
    size_t files{}, sections{}, actions{}, overrides{}, selectors{}, callbacks{}, shaders{}, keys{}, invalid{};
    size_t nativeEntries{},fallbackPacks{},graphicsPasses{};
    size_t privatePasses{};
    size_t shaderOverrides{},shaderConflicts{};
    size_t vertexSelectors{};
    size_t shaderPredicates{},unsupportedRegex{};
    size_t maskRules{},fadeRules{},singleRules{},materialRules{},normalRules{};
    bool opaqueTranslucency{};
    bool nativeTranslucency{};
    uint64_t skeletonImports{},skeletonReuses{},skeletonFallbacks{};
    uint64_t poseKeeps{};
    uint64_t identityOriginal{},identityAmbiguous{},identityRecycled{};
    uint64_t shapeBuilds{},shapeReuses{};
    // Game vertex windows that scripts copy or deform. A shared one was
    // already read or deformed by an earlier pass of the same frame.
    uint64_t vertexReads{},vertexShared{},vertexBytes{},vertexNs{};
    size_t uidLegacy{},uidConflicts{};
    // Variables read in an expression that nothing provides (see unprovided()).
    size_t unprovided{};
    MaterialFeatures features;
    uint64_t instructions{}, dispatches{}, matches{}, errors{}, keyActivations{},coreNs{},missingTextures{};
};
// An operation from the control channel. present() applies it where the
// same user input would apply and stores the outcome. Pending means it did
// not run in this frame. The span is not retained after present().
struct ControlAction {
    enum Kind : uint8_t {Key,Button,Slider} kind{};
    enum Outcome : uint8_t {Pending,Applied,NotFound,Unsupported,Inactive,Unavailable,Range,MenuDisabled,Failed};
    u32 target{},control{};
    // Back for a cycle key, secondary for a button.
    bool alternate{};
    float value{};
    Outcome outcome=Pending;
};
struct Animation {
    std::string scope,source,name,group;
    bool active=true,paused=false;
    float speed=1;
    double seconds{},frame{};
};
struct Frame {
    float time{}, cursorX{}, cursorY{};
    u32 width{}, height{};
    std::function<bool(std::string_view)> pressed;
    float dpi=96;
    bool focused=true;
    std::span<ControlAction> actions;
    bool mouseActivity{}; // device input, independent of the system cursor position
};
struct OverlayItem {
    std::filesystem::path vertex,pixel;
    View image;
    std::array<float,1024> params;
    u32 count{},start{};
    u32 textInstances{};
    bool widget{};
    u32 instances=1,firstInstance{};
    struct Image {int16_t source;View view;bool operator==(const Image &) const=default;};
    std::vector<Image> textures;
    // An attachment without vertices clears the private layer.
    View target;
    std::shared_ptr<const GraphicsPass> style;
    std::array<float,4> clearColor{};
};
namespace script { struct Machine; }
namespace control { struct Snapshot; struct Hotkeys; struct RuntimeKeys; }
class Scripts {
    friend class ScriptReload;
    friend class ScriptSetup;
    std::unique_ptr<script::Machine> impl;
public:
    Scripts();
    ~Scripts();
    Scripts(Scripts &&) noexcept;
    Scripts &operator=(Scripts &&) noexcept;
    void load(const std::filesystem::path &mods);
    void set_dispatch(Dispatch run);
    const NativeOptions &options() const;
    bool uses_single_key(std::string_view name) const;
    std::vector<std::filesystem::path> compute_files() const;
    bool reads_game_texture(u32 width,u32 height) const;
    void present(const Frame &frame = {});
    // Frame thread only. Indices and views expire at the next reload.
    std::span<const Animation> animations() const;
    bool play_animation(u32 index);
    bool pause_animation(u32 index,bool paused);
    bool speed_animation(u32 index,float speed);
    const std::vector<OverlayItem> &overlay() const;
    bool gamepad_menu() const;
    const std::vector<ShaderRule> &shader_rules() const;
    const std::vector<ShaderIssue> &shader_issues() const;
    const std::vector<ShaderPredicate> &shader_predicates() const;
    const std::vector<ShaderPredicate> &pipeline_predicates() const;
    bool persist(const std::filesystem::path &path);
    bool interested(u32 hash,const DrawArgs &draw) const;
    bool interested(u32 hash,u32 count,u32 first,int base=0) const {
        return interested(hash,DrawArgs{count,first,base});
    }
    float filter(u32 hash,const DrawArgs &draw,u32 format=0,const Data *image=nullptr) const;
    float filter(u32 hash,u32 count,u32 first,u32 format=0) const {
        return filter(hash,DrawArgs{count,first},format);
    }
    float material_filter(bool shadow) const;
    bool wants_draw(const DrawArgs &draw) const;
    // Some follow anchor had a scale other than 1 in this or the last frame.
    bool follow_active() const;
    std::shared_ptr<const ShaderHooks> shader_overrides(uint64_t vertex,uint64_t pixel) const;
    bool wants_draw(u32 count,u32 first,int base) const {return wants_draw(DrawArgs{count,first,base});}
    Output execute(const Input &draw);
    const Statistics &stats() const;
    std::string diagnostics(size_t limit = 6) const;
    // One line per variable that an expression reads and nothing provides.
    std::string unprovided() const;
    // Total count of recorded loading and execution faults.
    size_t failure_count() const;
    // Key bindings and native menu controls in the order that control
    // actions address them. Frame thread only.
    void describe(control::Snapshot &out);
    // Views of the current bindings, valid until the next load. No script
    // evaluation, variable reads or disk access.
    void hotkeys(control::Hotkeys &out,const control::RuntimeKeys &runtime) const;
    // Relative source paths in load order, including joined entry parts.
    // Frame thread only. Views remain valid until the next load.
    std::span<const std::string_view> loaded_files() const;
    float value(std::string name) const;
    bool defined(std::string name) const;
};
} // namespace ef
