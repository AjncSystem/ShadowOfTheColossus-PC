/* sotc: the game's memory around a crash. The minidump has only stacks and registers, so a bad
 * object in the game's heap could not be looked at afterwards (#551: a resource object whose
 * callback was 0x90). <user>/crashes/<date>_bb-probe.mem holds about 4 KiB around the fault
 * address, each register, each guest stack frame, and each pointer in the first frames' locals.
 *
 * It is a file of its own, written after the log and the minidump, so neither depends on it.
 * Only game memory is written: what the PS4 memory table maps and the data segments of the game's
 * image; never the loader's heaps, its stacks, the environment, or the game's code.
 *
 * Runs in the crash handler: no allocation, no stdio, no lock of the runtime, no direct read of
 * game memory (the kernel copies it, and an unreadable page is an error code, not a fault).
 * Other threads still run meanwhile, so blocks may be from slightly different moments.
 * SOTC_CRASH_MEMORY=0 turns it off. Read the file with tools/crash_memory.py. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "runtime_crash_memory.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

enum { BLOCK=1024, BLOCKS_MAX=1024, SEGMENTS_MAX=64, FRAMES_MAX=24, WORD_FRAMES=8, FRAME_WORDS=16 };
enum { BY_FAULT=1, BY_REGISTER, BY_FRAME, BY_FRAME_WORD };

typedef struct {
    char magic[8]; /* SOTCMEM1 */
    uint64_t image, rip, fault_address;
    uint32_t code, thread;
    uint64_t registers[CRASH_REGISTERS];
} FileHeader;
/* reason: BY_* << 16 | register number, frame number, or frame number * FRAME_WORDS + word */
typedef struct { uint64_t address; uint32_t reason, size; unsigned char data[BLOCK]; } FileBlock;
_Static_assert(sizeof(FileHeader)==168,"crash memory file header");
_Static_assert(sizeof(FileBlock)==16+BLOCK,"crash memory file block");

#ifdef _WIN32
typedef HANDLE File;
#else
typedef int File;
#endif

static struct { uintptr_t start, end; } segments[SEGMENTS_MAX];
static unsigned segment_count;
static uintptr_t image_base;
static int enabled, started;
/* Static: the crash may be a stack overflow. */
static FileHeader header;
static FileBlock block;
static uintptr_t seen[BLOCKS_MAX];
static unsigned block_count;
static int disk_failed;

void runtime_crash_memory_image(uintptr_t base) { image_base=base; }
void runtime_crash_memory_segment(uintptr_t start, uintptr_t end) {
    if (segment_count==SEGMENTS_MAX || end<=start) return;
    segments[segment_count].start=start;
    segments[segment_count++].end=end;
}
void runtime_crash_memory_prepare(void) {
    const char *v=getenv("SOTC_CRASH_MEMORY");
    enabled=!(v && v[0]=='0');
    /* The lookup reads its own settings the first time: here, not in the handler. */
    const unsigned char *unused;
    (void)runtime_memory_crash_region(0,&unused);
}

static int read_memory(const void *from, void *to, size_t size) {
#ifdef _WIN32
    SIZE_T done=0;
    return ReadProcessMemory(GetCurrentProcess(),from,to,size,&done) && done==size;
#else
    struct iovec local={to,size}, remote={(void *)(uintptr_t)from,size};
    return process_vm_readv(getpid(),&local,1,&remote,1,0)==(ssize_t)size;
#endif
}
static int write_file(File file, const void *data, size_t size) {
#ifdef _WIN32
    DWORD done=0;
    return WriteFile(file,data,(DWORD)size,&done,NULL) && done==size;
#else
    return write(file,data,size)==(ssize_t)size;
#endif
}

/* Where to read a block of game memory from, or NULL when it is not game data. */
static const unsigned char *block_source(uintptr_t address) {
    for (unsigned i=0;i<segment_count;++i)
        if (address>=segments[i].start && address<segments[i].end && segments[i].end-address>=BLOCK)
            return (const unsigned char *)address;
    /* Through the backing view: the GPU's page tracking takes read access from the game's own. */
    const unsigned char *backing=NULL;
    return runtime_memory_crash_region(address,&backing) ? backing : NULL;
}
static void add_block(File file, uintptr_t address, uint32_t reason) {
    if (disk_failed || block_count==BLOCKS_MAX) return;
    for (unsigned i=0;i<block_count;++i) if (seen[i]==address) return;
    const unsigned char *source=block_source(address);
    if (!source || !read_memory(source,block.data,BLOCK)) return;
    block.address=address; block.reason=reason; block.size=BLOCK;
    if (!write_file(file,&block,sizeof(block))) { disk_failed=1; return; }
    seen[block_count++]=address;
}
/* 4 KiB: the block of address, the one before (heap headers) and two after (the object). */
static void add_around(File file, uint64_t address, uint32_t kind, uint32_t index) {
    if (address<0x10000 || address>UINT64_C(0x7fffffffffff)) return;
    const uintptr_t at=(uintptr_t)address & ~(uintptr_t)(BLOCK-1);
    const uint32_t reason=kind<<16 | index;
    add_block(file,at,reason);
    add_block(file,at-BLOCK,reason);
    add_block(file,at+BLOCK,reason);
    add_block(file,at+2*BLOCK,reason);
}

int runtime_crash_memory_write(const char *path, const CrashMemoryRequest *request) {
    if (!enabled || __atomic_exchange_n(&started,1,__ATOMIC_ACQ_REL)) return -1;
#ifdef _WIN32
    const File file=CreateFileA(path,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return -1;
#else
    const File file=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
    if (file<0) return -1;
#endif
    memcpy(header.magic,"SOTCMEM1",8);
    header.image=image_base; header.rip=request->rip; header.fault_address=request->fault_address;
    header.code=request->code; header.thread=request->thread;
    memcpy(header.registers,request->registers,sizeof(header.registers));
    disk_failed=!write_file(file,&header,sizeof(header));

    /* The most useful first, in case the limit or the disk ends it. */
    add_around(file,request->fault_address,BY_FAULT,0);
    for (uint32_t i=0;i<CRASH_REGISTERS;++i) add_around(file,request->registers[i],BY_REGISTER,i);
    /* Frame pointers go up the stack; the log's walk (probe.c) stops at the same places. */
    static uintptr_t frame[2], words[FRAME_WORDS];
    uintptr_t rbp=(uintptr_t)request->registers[CRASH_RBP];
    for (uint32_t depth=0;depth<FRAMES_MAX && rbp;++depth) {
        if (!read_memory((const void *)rbp,frame,sizeof(frame))) break;
        const uintptr_t next=frame[0];
        add_around(file,rbp,BY_FRAME,depth);
        if (depth<WORD_FRAMES && read_memory((const void *)(rbp-sizeof(words)),words,sizeof(words)))
            for (uint32_t k=0;k<FRAME_WORDS;++k) add_around(file,words[k],BY_FRAME_WORD,depth*FRAME_WORDS+k);
        if (next<=rbp) break;
        rbp=next;
    }
#ifdef _WIN32
    CloseHandle(file);
#else
    close(file);
#endif
    return (int)block_count;
}
