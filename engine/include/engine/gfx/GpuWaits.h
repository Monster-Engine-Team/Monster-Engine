#pragma once
// Which GPU command waits for which. Commands are numbered as they are recorded (a render scope is one), and each picture and
// buffer remembers who wrote and read it last, so a command waits only for what it touches, in the stages that touch it.
// Bookkeeping alone: the backend asks, and records the barrier it is told to.
#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace se::vkgl {

// What a command does with a picture or a buffer, by the stages that do it.
enum class Use : uint8_t { Args, Vertex, Fragment, Target, Compute, Copy };
constexpr int kUses = 6;

struct Track {
    using Numbers = std::array<uint64_t, kUses>;
    Numbers  wrote{}, read{};  // the last command that did, as each use
    uint64_t last    = 0;      // the newest of `wrote`
    bool     live    = false;  // shaders or draws write it: who reads it is noted
    bool     touched = false;  // a command has used it since it was made
};

struct Part {  // of a picture; what is past its end is left out
    uint32_t level = 0, levels = ~0u, layer = 0, layers = ~0u;
};

struct PictureTrack : Track {
    uint32_t             levels = 1, layers = 1;
    std::vector<Numbers> parts;  // who wrote each level's layers, once written apart
    static PictureTrack  Of(uint32_t levels, uint32_t layers);
};

class GpuWaits {
public:
    struct Wait {
        uint32_t from = 0, to = 0;  // bits of Use: the commands before, as these, are done and seen by those after, as those
        explicit operator bool() const { return from != 0; }
    };

    // Asked for the next command, or for the next draw of the scope that is open.
    void Read(Track& t, Use as);
    void Read(PictureTrack& t, const Part& p, Use as);
    void Write(Track& t, Use as);
    void Write(PictureTrack& t, const Part& p, Use as);
    void DrawInto(PictureTrack& t, const Part& p, bool depth);  // a scope's target
    void AfterAllWrites(Use as);  // for a scope opened before its draws are known

    bool Needed() const { return due_.from != 0; }
    void Forget();  // the command is not recorded after all
    Wait Next(std::initializer_list<Use> does);  // it is: what it has to wait for
    Wait OpenScope();
    void DrawInScope() { Note(); }  // a draw that needed no wait
    void CloseScope() { inScope_ = false; }

    void Overlap(bool on);  // the dispatches while it is on do not wait for each other

    bool WorkSinceAll() const { return now_ > floor_; }
    void AllDone();  // a barrier for everything was recorded

private:
    struct Reading {
        Track* track;
        Use    as;
    };
    struct Writing {
        Track*        track;
        PictureTrack* picture;  // null: a buffer
        Part          part;
        Use           as;
    };
    void Behind(const Track::Numbers& done, Use as);
    void BehindWrites(PictureTrack& t, const Part& p, Use as);
    void BehindReads(const Track& t, Use as);
    void NoteWrite(const Writing& x);
    void Note();

    uint64_t             now_                  = 0;
    uint64_t             floor_                = 0;   // everything up to it is done for everyone
    uint64_t             ready_[kUses][kUses]  = {};  // [from][to]: what `from` did up to it, `to` sees
    Track::Numbers       did_{};                      // the last command that did anything as each
    uint64_t             overlapFrom_          = 0;
    bool                 overlap_ = false, inScope_ = false;
    Wait                 due_;
    std::vector<Reading> reads_;  // the next command's, noted once it has its number
    std::vector<Writing> writes_;
};

}  // namespace se::vkgl
