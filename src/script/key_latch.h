#pragma once
#include "virtual_key.h"
#include <array>
#include <bitset>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace ef {
// Modifier state recorded with each press.
enum KeyModifier : uint8_t {ModShift=1,ModControl=2,ModAlt=4};

// One input between two game frames. A press that starts and ends between
// frames is reported for exactly one frame. A release and a new press
// between frames first report one released frame, so the new press is
// still an edge. Several presses within one frame interval count once.
struct KeyLatch {
    bool down{},reported{},pressed{},released{};
    uint8_t mods{};
    uint32_t order{};
    void sample(bool now,uint8_t modifiers,uint32_t sequence) {
        if (now && !down) {pressed=true;mods=modifiers;order=sequence;}
        else if (!now && down) released=true;
        down=now;
    }
    // Once per game frame. fresh marks the frame that reports a new press.
    bool consume(bool &fresh) {
        fresh=false;
        if (reported && released) {
            reported=released=false;
            return false;
        }
        fresh=pressed;
        reported=pressed || down;
        pressed=released=false;
        return reported;
    }
};

// The inputs of one game frame, read by chords on the render thread.
struct KeyFrame {
    std::bitset<input::Count> down,fresh;
    std::array<uint8_t,input::Count> mods{};
    std::array<uint32_t,input::Count> order{};
    bool focused{},interrupted{};
    // Codes read since the last frame. The sampler starts watching them.
    std::vector<int> requested;
    std::bitset<input::Count> asked;
    // Space-separated tokens that must all hold. no_X inverts a token and
    // no_modifiers rejects Shift, Ctrl and Alt. When a key in the chord was
    // pressed since the last frame, modifiers count as they were then.
    bool chord(std::string_view chord);
private:
    friend struct FrameworkKeys;
    void request(int code);
};

class Scripts;
// Acquire framework keys before the first poll of a new binding. Otherwise
// an unwatched, held key looks released for one frame and fires on the next.
struct FrameworkKeys {
    struct Binding {
        int code{};
        bool ctrl{},blocked=true;
        bool down(const KeyFrame &frame);
    };
    Binding reload,capture,skip;
    std::array<int,3> toggles{};
    void configure(const Scripts &scripts,bool hunting,std::ostream &log);
    void watch(KeyFrame &frame) const;
};

// Latches for the inputs that chords read. Callers serialise every call.
class KeyLatches {
    std::array<KeyLatch,input::Count> keys{};
    std::array<uint64_t,input::Count> wanted{};
    std::bitset<input::Count> watching;
    std::vector<int> codes;
    uint32_t sequence{};
    bool interrupted{};
public:
    // An input that no chord reads for this many milliseconds is dropped.
    static constexpr uint64_t Linger=5000;
    const std::vector<int> &watched() const {return codes;}
    const KeyLatch &operator[](int code) const {return keys[code];}
    // Takes the frame's requests. Returns true if the watched set changed.
    bool watch(KeyFrame &frame,uint64_t now);
    // Starts one poll. Presses seen by later polls are newer.
    void next() {++sequence;}
    void sample(int code,bool down,uint8_t mods) {keys[code].sample(down,mods,sequence);}
    // Focus loss forgets held inputs. A key still held afterwards presses anew.
    void release() {interrupted=true;for (int code:codes) keys[code]={};}
    void consume(KeyFrame &frame);
};

// Button bits of a DirectInput controller with its hat as d-pad bits.
uint32_t pad_buttons(uint32_t buttons,uint32_t pov);

// A negated controller button is only a constraint on the other keys.
bool presses_pad(std::string_view chord);

// Completes one binding's alternatives for controllers it does not name.
// A family named anywhere in the binding keeps exactly its own names.
// Each unnamed family copies the chords of the PlayStation names, or else
// of the Xbox, or else of the Switch names, button by physical position.
// A chord whose button has no counterpart is not copied.
void follow_pad_layout(std::vector<std::string> &chords);
}
