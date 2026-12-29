// sotc: the origin of the GPU marks behind stale readbacks (gpu/shadps4/video_core/mark_history.h).
// Prints its reports on stdout: tests/test_mark_history.py reads them with tools/mark_report.py.
#undef NDEBUG
#include "video_core/mark_history.h"

#include <cassert>

using VideoCore::MarkHistory;

namespace {
constexpr u64 Base = 0x1143bd8000;
std::array<u8, 0x5000> guest;

const auto read_bytes = [](u64 addr, void* out, u64 size) {
    if (addr < Base || addr + size > Base + guest.size()) {
        return false;
    }
    std::memcpy(out, guest.data() + (addr - Base), size);
    return true;
};
void Put(u64 addr, u64 value) {
    std::memcpy(guest.data() + (addr - Base), &value, 8);
}

/// The game reuses the memory (a 0x640 block at Write - 0x10) and the old zeros come back
constexpr u64 Write = 0x1143bd9820, Size = 0xfa0;
std::string Run(MarkHistory& history, u64 now, u64 expected_loss) {
    const std::array<u8, Size> zeros{};
    std::array<u8, Size> old;
    assert(read_bytes(Write, old.data(), Size));
    const auto loss = history.Compare(Write, old.data(), zeros.data(), Size);
    assert(loss.bytes == expected_loss);
    assert(history.TakeReport());
    const std::string text = history.Report({Write, Size, now - 5, zeros.data(), old.data(),
                                             Size, 0x20, Write - 0x10, false, loss},
                                            read_bytes, now);
    history.Copied(Write, Size, now);
    std::fputs(text.c_str(), stdout);
    return text;
}
void Reuse() {
    Put(Write - 0x8, 0x641);
    Put(Write, 0x1234560);
    Put(Write - 0x10 + 0x650, Write - 0x10);
    Put(Write - 0x10 + 0x658, 0x641);
}
bool Has(const std::string& text, const char* what) {
    return text.find(what) != std::string::npos;
}
} // namespace

int main() {
    const u64 stack = 0x1143bd9000, stack_end = 0x1143bdb000;
    { // marked while a stack, never again: old
        MarkHistory history;
        guest.fill(0);
        history.StackStart(stack, stack_end, 1000);
        history.Mark(Write, Size, 0xabc, nullptr, true, read_bytes, 2000);
        history.StackEnd(stack, stack_end, 3000);
        Reuse();
        const std::string text = Run(history, 9000, 4 + 5 + 2);
        assert(Has(text, "marked 7000 ms ago WHILE-A-STACK by shader 0xabc, last 7000 ms ago "
                         "WHILE-A-STACK"));
        assert(Has(text, "GPU bytes all zero") && Has(text, "0x640 bytes 0x1234560"));
        // copied: what the guest writes from here on is not lost
        Put(Write + 64, 77);
        const std::array<u8, Size> zeros{};
        std::array<u8, Size> old;
        assert(read_bytes(Write, old.data(), Size));
        assert(history.Compare(Write, old.data(), zeros.data(), Size).bytes == 0);
        assert(Has(history.CrashReport(9001), "stack ends"));
    }
    { // a shader writes to the old address after the block was reused
        MarkHistory history;
        guest.fill(0);
        history.StackStart(stack, stack_end, 1000);
        history.StackEnd(stack, stack_end, 3000);
        Reuse();
        history.Mark(Write, Size, 0xdef, nullptr, true, read_bytes, 8000);
        const std::string text = Run(history, 9000, 0);
        assert(Has(text, "marked 1000 ms ago AFTER-THE-STACK by shader 0xdef"));
    }
    { // old mark, then the same shader again after the stack ended
        MarkHistory history;
        guest.fill(0);
        history.Mark(Write, Size, 0xabc, nullptr, true, read_bytes, 500);
        history.StackStart(stack, stack_end, 1000);
        history.StackEnd(stack, stack_end, 3000);
        history.Mark(Write, Size, 0xabc, nullptr, false, read_bytes, 4000);
        const std::string text = Run(history, 9000, 0);
        assert(Has(text, "BEFORE-THE-STACK by shader 0xabc, last 5000 ms ago AFTER-THE-STACK"));
    }
    { // never a stack; the guest's write was seen; overlapping stacks count
        MarkHistory history;
        guest.fill(0);
        history.Mark(Write, Size, 1, nullptr, true, read_bytes, 500);
        history.GuestWrite(Write, 8, 600);
        const std::string text = Run(history, 9000, 0);
        assert(Has(text, "never a stack; last guest write seen 8400 ms ago"));
        assert(Has(text, "NEVER-A-STACK"));
        history.StackStart(stack, stack_end, 9100);
        history.StackStart(stack + 0x1000, stack_end + 0x1000, 9200);
        history.StackEnd(stack, stack_end, 9300);
        const std::string again = Run(history, 9400, 0);
        assert(Has(again, "page 0x1143bd9000: stack 1 times, last from 300 ms ago to 100 ms ago"));
        assert(Has(again, "page 0x1143bda000: stack 2 times, last from 300 ms ago and still"));
    }
    return 0;
}
