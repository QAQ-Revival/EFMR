#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ef::menu {
using Id=std::uint32_t;
constexpr Id none=UINT32_MAX;

struct Point {float x{},y{};};
struct Rect {float x{},y{},width{},height{};};
enum class Unit { Pixels, Normalized };
struct Area {Rect rect; Unit unit=Unit::Pixels;};

// Preset load, save, reset and publish are separate ordered assignment lists.
// Variable zero is valid. Omitted destinations are never inferred or cleared.
struct Copy {
    Id source;
    float gain=1,offset=0;
    float low=std::numeric_limits<float>::lowest(),high=std::numeric_limits<float>::max();
};
struct Cycle {Id count;};
struct Aspect {float coefficient;};
struct Wheel {Id source,radius,center; bool inverse=false;};
struct Assignment {
    Id field;
    std::variant<float,Copy,Cycle,Aspect,Wheel> value;
};
struct Change {Id field; float value;};
struct Changes {
    bool valid=true;
    std::vector<Change> writes;
};
// Read only fields used by an edit or a visible slider. After commit the
// same view sees the final values, including writes from command lists.
struct Fields {
    std::size_t count;
    std::function<float(Id)> read;
};
Changes evaluate(std::span<const Assignment> program,const Fields &fields,float aspect);

struct Action {
    std::vector<Assignment> fields;
    Id page=none; // none leaves the current page unchanged
    bool close{};
    Id command=none;
};
struct Slider {
    Id field;
    float origin=0,length=1,inset=0;
    Id yField=none;
    float y{};
};
struct DragPad {Id x,y,held;};
struct Tooltip {Id image;Area area;float delay;};
struct Control {
    Id id;
    Area area;
    Id page=none; // none appears on every page
    Id image=none;
    Id primary=none,secondary=none; // indices in Definition::actions
    std::optional<Slider> slider;
    bool visible=true,enabled=true;
    std::optional<DragPad> pad;
    Id visibleIf=none,enabledIf=none,dx=none,dy=none;
    std::optional<Area> clip;
    std::optional<Tooltip> tooltip;
};

enum class Gate { Active, Open, Character };
enum class Event { Toggle, OpenAt, Shortcut, Primary, Secondary, Hold, Move, Accept, Alternate, Close };
struct Binding {
    Event event;
    Gate gate;
    std::vector<std::string> chords; // alternatives share one press edge
    Point step{}; // Move, in design pixels
    Id page=none; // Shortcut explicitly takes focus and opens this page
    bool enabled(bool active,bool open,bool character) const noexcept {
        return active && (gate==Gate::Active || (gate==Gate::Open && open) ||
                          (gate==Gate::Character && character));
    }
};
struct Definition {
    Id owner{}; // positive, unique among menus
    Id firstPage=1;
    Area canvas{{0,0,1,1},Unit::Normalized};
    Point design{}; // zero dimensions use the canvas's actual pixel size
    Point padStart{},padMin{},padMax{};
    float aspect=1;
    std::optional<Control> opener;
    std::vector<Binding> bindings;
    std::vector<Control> controls; // painter's order, last interactive item wins
    std::vector<Action> actions;
    std::optional<std::array<Id,4>> canvasExpressions;
    std::optional<std::array<Id,4>> screenOpener;
    std::optional<Tooltip> defaultTip;
};
enum class Pointer { Mouse, Keyboard, Gamepad };
struct Focus {
    Id owner{}; // zero means free
    std::optional<std::uint64_t> toggled;
    Pointer pointer=Pointer::Mouse;
    // An absent outfit owns no input. Only its controller may resume.
    struct Pending {Id owner;float since;};
    std::optional<Pending> resume;
};
// A control used from outside the game. A button runs its primary or
// secondary action. A slider takes a value it can reach. The page and the
// pointer do not matter, but the control must be visible and enabled.
struct Remote {
    Id control; // Control::id
    bool secondary{};
    std::optional<float> value; // set for a slider
};
enum class RemoteResult { None, Applied, Missing, Unsupported, Unavailable, Range, Failed };
struct Input {
    std::uint64_t frame{};
    Point viewport{},cursor{};
    Unit cursorUnit=Unit::Normalized;
    bool active{},character{},focused=true;
    std::function<bool(std::string_view)> pressed;
    // Commit the complete edit group with its ordered, statically linked
    // callbacks before a page switch. No callback is invoked on drag alone.
    std::function<bool(const Changes &,std::span<const Id>)> commit;
    std::function<float(Id)> scalar;
    float time{};
    std::optional<Remote> remote;
    bool mouseActivity{},allowResume{};
};
struct Item {
    Id id,image;
    Rect pixels,normalized;
    bool enabled,highlighted,dragging;
    std::optional<float> fraction;
    Rect uv{0,0,1,1};
};
struct Result {
    bool open{};
    Id page{},hot=none;
    Point pad{};
    std::optional<Point> padPointer; // normalized client coordinates while navigating
    Changes changes;
    std::vector<Item> items;
    Id heldField=none;
    RemoteResult remote=RemoteResult::None;
    bool inputActive{};
};

struct Status {
    bool open{},held{},usingPad{};
    Id page{};
    Point pad{};
};

// Keep one controller per loaded definition. Share Focus across all controllers
// and call hide before dropping an owner on reload. No input view is retained.
class Controller {
    Definition model;
    std::vector<unsigned char> held;
    Id page,drag=none;
    Point pad,lastCursor{};
    bool open{};
    Id hovered=none;
    float hoverSince{};
public:
    explicit Controller(Definition definition);
    const auto &bindings() const {return model.bindings;}
    void release_toggle_alias(std::string_view key);
    const Definition &definition() const {return model;}
    Id current_page() const noexcept {return page;}
    void hide(Focus &focus) noexcept;
    Status status(const Focus &focus) const noexcept;
    Result update(const Input &input,Focus &focus,const Fields &fields);
};
}
