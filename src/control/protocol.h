#pragma once
#include "script/scripts.h"
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Requests and replies of the manager control pipe (docs/control.md).
// Parsing, admission and formatting only, without Windows or Vulkan.
namespace ef::camera {struct Settings;}
namespace ef::menu {struct Binding;}
namespace ef::control {
constexpr unsigned Protocol=1;
constexpr size_t MaxRequest=1024;
constexpr size_t MaxReply=size_t(1)<<20;
constexpr size_t MaxId=64;

enum class Command : uint8_t { Status, Reload, Mods, List, Key, Button, Slider, Hotkeys, Files, Play, Pause, Speed, Diagnostics };
enum class Error : uint8_t {
    None, Malformed, Version, TooLong, UnknownCommand, NotReady, Stale, NotFound, Unsupported,
    Inactive, Unavailable, Range, MenuDisabled, ModsHidden, Failed, ReloadFailed, TooLarge, Timeout, Closing
};
std::string_view error_name(Error error);
std::string_view command_name(Command command);

enum class DiagnosticPart { Logs, Hunting, Probe, All };

struct Request {
    std::string id;
    Command command{};
    uint32_t generation{},target{},control{}; // target is the cursor for files
    // back for a key, secondary for a button, hide for mods
    bool alternate{};
    float value{};
    DiagnosticPart diagnostics{};
};
// On error, request.id holds the identifier if it was valid.
struct Parsed {
    Request request;
    Error error=Error::None;
};
Parsed parse(std::string_view message);

// State the frame thread publishes for the pipe thread.
struct Status {
    bool ready{},hidden{},menuOnly{},reloading{};
    uint32_t generation{},scripts{},nativeEntries{},fallbackPacks{},failures{};
    bool operator==(const Status &) const=default;
};

// Frame-thread admission of a request that the pipe thread passed on.
Error admit(const Request &request,const Status &status);
Error animate(Scripts &scripts,const Request &request);
ControlAction action(const Request &request);
Error outcome_error(ControlAction::Outcome outcome);

struct Value {std::string name; float value{};};
struct Write {
    enum Kind : uint8_t {Set,Cycle,Copy,Other} kind{};
    std::string variable;
    float operand{}; // the value of set, the count of cycle
    float value{};
};
struct Action {
    std::vector<Write> writes;
    std::optional<uint32_t> page;
    bool close{},run{};
};
struct ControlItem {
    uint32_t id{};
    std::optional<uint32_t> page; // empty on every page
    std::string image;
    bool enabled{},slider{};
    std::optional<Action> primary,secondary;
    std::string variable;
    float value{},min{},max{};
};
struct MenuItem {
    std::string scope,section;
    bool active{},open{};
    uint32_t page{};
    std::vector<ControlItem> controls; // buttons and sliders only
};
struct KeyItem {
    std::string scope,section,type;
    std::vector<std::string> keys,back;
    uint32_t steps{};
    int current=-1;
    bool on{};
    std::vector<Value> variables;
};
struct Snapshot {
    std::vector<KeyItem> keys;
    std::vector<MenuItem> menus;
    std::vector<Animation> animations;
    // A large library can exceed the wire budget even without its text.
    // In that case the VM omits inactive controls before reading actions.
    size_t totalControls{};
    bool truncated{};
};

// Render-thread views only. The runtime reports which shortcuts survived
// configuration. An unbound shortcut is distinct from a lost claim.
struct RuntimeKeys {
    bool hud,mods,outline;
    const camera::Settings &camera;
    bool hunting{},capture{},skip{};
};
struct Hotkey {
    std::string_view scope,section,type;
    std::span<const std::string> keys,back;
    uint32_t steps;
    int current;
    bool on;
    std::optional<uint32_t> file;
};
struct HotMenu {
    std::string_view scope,section;
    bool active,open,character;
    uint32_t page;
    std::span<const menu::Binding> bindings;
    std::optional<uint32_t> file;
};
struct Shortcut {
    std::string id;
    std::string_view key;
    std::optional<uint32_t> index,binding; // script index, or menu index and binding
    std::string_view row; // a higher-priority runtime shortcut
};
struct Hotkeys {
    bool menuOnly{},menu{},outline{},hunting{};
    struct Camera {
        bool present{},enabled{},padToggle{},dof{},path{};
        std::vector<std::pair<std::string_view,std::string>> pad;
    } camera;
    std::vector<std::string_view> files;
    std::vector<Hotkey> keys;
    std::vector<HotMenu> menus;
    std::vector<Shortcut> shortcuts;
};

struct Reload {
    bool ok{};
    std::string_view reason; // loading, save or initialize when not ok
    uint32_t generation{},scripts{},nativeEntries{},fallbackPacks{},shaderConflicts{},failures{};
    uint32_t unprovided{}; // variables read in an expression that nothing provides
    double ms{};
};

std::string error_reply(std::string_view id,Error error);
std::string done_reply(std::string_view id);
std::string status_reply(std::string_view id,std::string_view version,const Status &status);
std::string mods_reply(std::string_view id,bool hidden,bool changed);
std::string reload_reply(std::string_view id,const Reload &reload);
// An oversize list returns a marked subset with original indices.
std::string list_reply(std::string_view id,uint32_t generation,const Snapshot &snapshot);
// A hotkey snapshot must fit in one reply or returns too_large.
std::string hotkeys_reply(std::string_view id,uint32_t generation,bool hidden,const Hotkeys &snapshot);
std::string files_reply(std::string_view id,uint32_t generation,uint32_t offset,std::span<const std::string_view> files);
// The fixed log line, without a newline. requests joins identifiers with commas.
std::string settled_line(std::string_view requests,const Reload &reload);
}
