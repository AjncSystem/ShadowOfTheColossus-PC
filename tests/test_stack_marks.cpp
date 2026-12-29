// StackMarks: which GPU-written ranges are dropped when a fiber stack ends. Addresses as in the
// credits run of 29 Dec: stack pages 0x1280ce1000+0x1d000, three 4000-byte buffers in the margin.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "video_core/stack_marks.h"

using VideoCore::StackMarks;

static int failures = 0;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::printf("FAILED line %d: %s\n", __LINE__, #x);                                     \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static constexpr u64 Base = 0x1280ce0000, Begin = 0x1280ce1000, End = 0x1280cfe000;
static constexpr u64 Stack = 0x1280ce56b0, StackEnd = 0x1280cfd6b0;
static constexpr u64 A = 0x1280ce27a0, B = 0x1280ce3750, C = 0x1280ce4700, Size = 0xfa0;

struct Guest {
    std::vector<u8> memory = std::vector<u8>(0x20000, 0x5a);
    bool readable = true;
    auto Fetch() {
        return [this](u64 from, void* out, u64 bytes) {
            if (readable) {
                std::memcpy(out, &memory[from - Base], bytes);
            }
            return readable;
        };
    }
    void Write(u64 addr, u64 size, u8 value) {
        std::memset(&memory[addr - Base], value, size);
    }
};
using Ranges = std::vector<StackMarks::Range>;

int main() {
    { // The credits: every buffer freed and its memory used again before the stack ended.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        for (u64 b : {A, B, C}) {
            m.Mark(b, Size, g.Fetch());
        }
        for (u64 b : {A, B, C}) {
            g.Write(b + 0x100, 0x20, 1); // a few bytes are enough: the whole range is old
        }
        const auto copies = m.Untrack(Begin, End);
        const auto r = StackMarks::Plan(copies, {{A, A + Size}, {B, B + Size}, {C, C + Size}},
                                        Stack, StackEnd, g.Fetch());
        CHECK((r.drop == Ranges{{A, A + Size}, {B, B + Size}, {C, C + Size}}));
        CHECK(r.rewritten_bytes == 3 * Size && r.kept_bytes == 0 && r.unknown_bytes == 0);
    }
    { // Edge page with a live buffer (a read is still to come) beside one used again.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        m.Mark(A, Size, g.Fetch());
        m.Mark(B, Size, g.Fetch());
        g.Write(A, 8, 1);
        const auto r = StackMarks::Plan(m.Untrack(Begin, End), {{A, A + Size}, {B, B + Size}},
                                        Stack, StackEnd, g.Fetch());
        CHECK((r.drop == Ranges{{A, A + Size}}));
        CHECK(r.kept_bytes == Size);
    }
    { // The guest wrote before the last mark only: the GPU's data is the newest, kept.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        m.Mark(A, Size, g.Fetch());
        g.Write(A, 64, 1);
        m.Mark(A, Size, g.Fetch());
        const auto r =
            StackMarks::Plan(m.Untrack(Begin, End), {{A, A + Size}}, Stack, StackEnd, g.Fetch());
        CHECK(r.drop.empty() && r.kept_bytes == Size);
    }
    { // The stack's own memory goes, written or not; a range over its start is split there.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        m.Mark(Stack - 0x80, 0x180, g.Fetch());
        m.Mark(0x1280cf0000, 0x2000, g.Fetch());
        const auto r = StackMarks::Plan(m.Untrack(Begin, End),
                                        {{Stack - 0x80, Stack + 0x100}, {0x1280cf0000, 0x1280cf2000}},
                                        Stack, StackEnd, g.Fetch());
        CHECK((r.drop == Ranges{{Stack, Stack + 0x100}, {0x1280cf0000, 0x1280cf2000}}));
        CHECK(r.stack_bytes == 0x2100 && r.kept_bytes == 0x80);
    }
    { // Marked before the pages were a stack's: the copy taken when the stack started counts.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        m.Mark(0x1280ce2000, 0x1000, g.Fetch(), true);
        g.Write(A, 4, 1);
        const auto r = StackMarks::Plan(m.Untrack(Begin, End), {{A, 0x1280ce3000}}, Stack,
                                        StackEnd, g.Fetch());
        CHECK((r.drop == Ranges{{A, 0x1280ce3000}}));
    }
    { // only_missing does not replace the copy of an earlier mark.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        m.Mark(A, Size, g.Fetch());
        g.Write(A, 4, 1);
        m.Track(Begin, End); // a second stack over the same pages
        m.Mark(0x1280ce2000, 0x2000, g.Fetch(), true);
        CHECK(m.Untrack(Begin, End).empty()); // the pages are still a stack's
        const auto copies = m.Untrack(Begin, End);
        CHECK(copies.size() == (End - Begin) / 4096);
        const auto r = StackMarks::Plan(copies, {{A, A + Size}}, Stack, StackEnd, g.Fetch());
        CHECK((r.drop == Ranges{{A, A + Size}}));
    }
    { // A range that goes on past the stack's pages: only the part on them is judged.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        m.Mark(Base, 0x1800, g.Fetch());
        g.Write(Base + 0x10, 4, 1); // protected memory: not this class's business
        auto r = StackMarks::Plan(m.Untrack(Begin, End), {{Base, Base + 0x1800}}, Stack, StackEnd,
                                  g.Fetch());
        CHECK(r.drop.empty() && r.kept_bytes == 0x800);
    }
    { // No copy, or memory that cannot be read: nothing proves the mark old, it stays.
        Guest g;
        StackMarks m;
        m.Track(Begin, End);
        auto r = StackMarks::Plan(m.Untrack(Begin, End), {{A, A + Size}}, Stack, StackEnd,
                                  g.Fetch());
        CHECK(r.drop.empty() && r.unknown_bytes == Size);
        m.Track(Begin, End);
        m.Mark(A, Size, g.Fetch());
        m.Forget(Begin, End);
        g.Write(A, Size, 1);
        r = StackMarks::Plan(m.Untrack(Begin, End), {{A, A + Size}}, Stack, StackEnd, g.Fetch());
        CHECK(r.drop.empty() && r.unknown_bytes == Size);
        // Marks elsewhere, and after the stack left, keep no copy.
        m.Mark(A, Size, g.Fetch());
        CHECK(m.Untrack(Begin, End).empty());
    }
    std::printf(failures ? "%d checks failed\n" : "all checks passed\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
