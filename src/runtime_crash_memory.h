/* sotc: the game's memory around a crash, for the crash report (see runtime_crash_memory.c). */
#ifndef RUNTIME_CRASH_MEMORY_H
#define RUNTIME_CRASH_MEMORY_H
#include <stdint.h>

/* rax rbx rcx rdx rsi rdi rbp rsp r8..r15 */
enum { CRASH_REGISTERS=16, CRASH_RBP=6 };
typedef struct {
    uint64_t registers[CRASH_REGISTERS];
    uint64_t rip, fault_address;
    uint32_t code, thread; /* exception code or signal; thread id */
} CrashMemoryRequest;

/* Before the game starts: the image and its data segments (code is never written to the file). */
void runtime_crash_memory_image(uintptr_t base);
void runtime_crash_memory_segment(uintptr_t start, uintptr_t end);
void runtime_crash_memory_prepare(void);
/* From the crash handler. Blocks written, or -1 (off, already done, or the file cannot be made). */
int runtime_crash_memory_write(const char *path, const CrashMemoryRequest *request);

/* runtime_memory.c: 1 when address is mapped game memory, with the always-readable view of it.
 * Takes no lock and gives up (0) when the table keeps changing. */
int runtime_memory_crash_region(uintptr_t address, const unsigned char **backing);
#endif
