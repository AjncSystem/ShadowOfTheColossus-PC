/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <cpuid.h>
#include "runtime.h"
#include "runtime_event.h"
#include "runtime_crash_memory.h"
#include "runtime_render_window.h"
#include "gpu/bbgpu.h"
#include "gpu/sotc/sotc_patches.h"
#include "runtime_probe_lock.h"
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <wchar.h>
#include <mmsystem.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <malloc.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sched.h>
#include <dirent.h>
#include <pthread.h>
#include <time.h>
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
int vulkan_smoke(void);

static void fail(const char *message) { fprintf(stderr, "ERROR: %s\n", message); exit(1); }
/* The PS4's Jaguar CPU has BMI1/LZCNT/MOVBE and the game uses them (ANDN, BEXTR, TZCNT, ...); older
   CPUs raise an illegal instruction or silently compute TZCNT/LZCNT wrong. sotc: the CPU patches
   replace them (gpu/sotc/cpu_patches_bmi.inc, issue #49). */
static int cpu_needs_bmi_emulation;
static void require_cpu_features(void) {
    unsigned a, b, c, d;
    /* The game's code is AVX throughout (VEX encoded): that is not emulated. */
    int avx = __get_cpuid(1, &a, &b, &c, &d) && (c & 1u << 28) && (c & 1u << 27);
    if (avx) { /* the OS saves the YMM state (XCR0 bits 1 and 2) */
        unsigned xcr0, xcr0_hi;
        __asm__ volatile("xgetbv" : "=a"(xcr0), "=d"(xcr0_hi) : "c"(0));
        avx = (xcr0 & 6) == 6;
    }
    if (!avx) {
        const char *msg = "This CPU is not supported: it lacks AVX (Intel Sandy Bridge / AMD Bulldozer or newer is required).";
#ifdef _WIN32
        MessageBoxA(NULL, msg, "Shadow of the Colossus", MB_OK | MB_ICONERROR);
#endif
        fail(msg);
    }
    int bmi1 = __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & 1u << 3);
    int lzcnt = __get_cpuid(0x80000001, &a, &b, &c, &d) && (c & 1u << 5);
    int movbe = __get_cpuid(1, &a, &b, &c, &d) && (c & 1u << 22);
    if (bmi1 && lzcnt && movbe) return;
    printf("CPU without%s%s%s: the game's uses of them are emulated\n",
           bmi1 ? "" : " BMI1", lzcnt ? "" : " LZCNT", movbe ? "" : " MOVBE");
    cpu_needs_bmi_emulation = 1;
}
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
#ifdef _WIN32
/* sotc: the PS4 maps the executable at 0x400000, and Shadow of the Colossus packs pointers
 * to its static data into 31 bits (bit 31 selects a heap-relative form). Windows already
 * uses 0x400000 before main, so, as shadPS4 does, the image goes to the first free range
 * above it, which must end below 2 GiB. It is claimed first thing in main, before the C
 * runtime, the drivers or anything else allocate there. */
#define EBOOT_MIN UINT64_C(0x400000)
#define EBOOT_LIMIT UINT64_C(0x80000000)
#define EBOOT_RESERVATION (UINT64_C(256) << 20)
static void *eboot_reservation;
static void reserve_eboot_range(void) {
    for (uintptr_t at=EBOOT_MIN; at+EBOOT_RESERVATION<=EBOOT_LIMIT;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at,&m,sizeof(m))) return;
        uintptr_t start=((uintptr_t)m.BaseAddress+0xffff)&~(uintptr_t)0xffff, end=(uintptr_t)m.BaseAddress+m.RegionSize;
        if (m.State==MEM_FREE && end>start && end-start>=EBOOT_RESERVATION) {
            eboot_reservation=VirtualAlloc((void *)start,EBOOT_RESERVATION,MEM_RESERVE,PAGE_NOACCESS);
            if (eboot_reservation) return;
        }
        at=end;
    }
}
/* The image (eboot, linked modules, patch trampolines) below 2 GiB. */
static void *allocate_image(size_t size) {
    if (!eboot_reservation) fail("no free 256 MiB range below 2 GiB for the eboot");
    if (size > EBOOT_RESERVATION) fail("the image does not fit the eboot reservation");
    void *p=VirtualAlloc(eboot_reservation, size, MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("cannot commit the eboot range");
    printf("Image at %p (below 2 GiB, as the game's 31-bit pointers need); loader at %p\n",p,(void *)GetModuleHandleA(NULL));
    return p;
}
#endif
#ifdef _WIN32
/* sotc: SOTC_HEAP_WATCH=1 (#146): every 5 s, the engine's heaps (the table at image+0x2dfaab0,
 * indexed by heap id) and the 64 KiB page pools with their bitmaps (set bit = free page: +0x50
 * bitmap, +0x58 words, +0x60 pages). The ending crashed when one bitmap had no free page
 * left (guest offset 0x1a371). Reads go through ReadProcessMemory, so a wrong guess is harmless. */
static unsigned char *heap_watch_image;
static int heap_read(uint64_t address, void *out, size_t size) {
    SIZE_T done=0;
    return ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)address,out,size,&done) && done==size;
}
static DWORD WINAPI heap_watch(void *unused) {
    (void)unused;
    enum { HEAPS=48 };
    uint64_t last_free[HEAPS]={0};
    for (unsigned tick=0;;++tick) {
        Sleep(5000);
        uint64_t table[HEAPS];
        if (!heap_read((uint64_t)(uintptr_t)(heap_watch_image+0x2dfaab0),table,sizeof(table))) continue;
        if (tick%12==1) {  /* raw layout, to check the guessed offsets */
            char raw[4096]; int r=snprintf(raw,sizeof(raw),"SOTC HEAP TABLE");
            for (int i=0;i<HEAPS && r<(int)sizeof(raw)-24;++i) r+=snprintf(raw+r,sizeof(raw)-r," %d:%llx",i,(unsigned long long)table[i]);
            puts(raw);
            for (int i=0;i<HEAPS;++i) {
                uint64_t q[24];
                if (!table[i] || !heap_read(table[i],q,sizeof(q))) continue;
                r=snprintf(raw,sizeof(raw),"SOTC HEAP %d @%llx:",i,(unsigned long long)table[i]);
                for (int k=0;k<24;++k) r+=snprintf(raw+r,sizeof(raw)-r," %llx",(unsigned long long)q[k]);
                puts(raw);
            }
            fflush(stdout);
        }
        char line[2048]; int n=0, changed=0;
        /* The two 64 KiB page pools (0x1000000000 + 0xa0 * index, #558's crash dump): the bitmaps are
         * theirs, not the heaps' (this printed nothing while it looked for them in the heaps).
         * +0x74: the pool's own count of free pages, which can drift from the bitmap. */
        for (int i=1;i<=2;++i) {
            const uint64_t pool=0x1000000000ull+0xa0u*(unsigned)i;
            uint64_t bitmap=0, pages=0; uint32_t words=0, tally=0;
            if (!heap_read(pool+0x50,&bitmap,8) || !heap_read(pool+0x58,&words,4) ||
                !heap_read(pool+0x60,&pages,8) || !heap_read(pool+0x74,&tally,4)) continue;
            if (!bitmap || !words || words>(1u<<20) || pages>(uint64_t)words*64) continue;
            uint64_t free_pages=0, chunk[512];
            for (uint32_t w=0;w<words;w+=512) {
                uint32_t count=words-w<512 ? words-w : 512;
                if (!heap_read(bitmap+(uint64_t)w*8,chunk,count*8)) { free_pages=UINT64_MAX; break; }
                for (uint32_t k=0;k<count;++k) free_pages+=(uint64_t)__builtin_popcountll(chunk[k]);
            }
            if (free_pages==UINT64_MAX) continue;
            if (free_pages!=last_free[i]) changed=1;
            last_free[i]=free_pages;
            n+=snprintf(line+n,sizeof(line)-n," pool%d %llu of %llu pages free (its count %u)",i,
                        (unsigned long long)free_pages,(unsigned long long)pages,tally);
        }
        /* The heaps that grow in 1 MiB pieces: +0x30 size, +0x58 pieces, +0xd0 the 1 MiB unit. */
        for (int i=1;i<HEAPS && n<(int)sizeof(line)-80;++i) {
            uint64_t size=0, pieces=0, unit=0;
            if (!table[i] || !heap_read(table[i]+0x30,&size,8) || !heap_read(table[i]+0x58,&pieces,8) ||
                !heap_read(table[i]+0xd0,&unit,8) || unit!=0x100000 || !size || pieces>4096) continue;
            n+=snprintf(line+n,sizeof(line)-n," h%d %llu MB (%llu in pieces)",i,
                        (unsigned long long)(size>>20),(unsigned long long)pieces);
        }
        if (n && (changed || tick%12==0)) { printf("SOTC HEAPS%s\n",line); fflush(stdout); }
    }
    return 0;
}
#endif
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    fflush(NULL);
    _exit(20); /* no destructors: GPU, audio and guest threads are still running */
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
/* T38 (runtime_memory.c): the aliases of a physical page and the page pool release's call site. */
uintptr_t runtime_memory_alias_of(uintptr_t address);
int runtime_memory_alias_release(uintptr_t address);
void runtime_memory_set_release_site(uintptr_t site);
/* sotc: with the user's own libSceNgs2/libSceUlt linked (link_modules.py --sys-modules) their
 * native code replaces the runtime's silent audio stand-ins. */
static int prefer_native(const char *name, int bound) {
    if (!bound) return 0;
    const char *symbol=runtime_import_name(name);
    return !strncmp(symbol,"sceNgs2",7) || !strncmp(symbol,"sceUlt",6);
}
/* sotc: game objects found cleared (their first qword 0) where the game uses them: crashes
 * after loading a save and at the ending, always under the frames 0x39a73/0x39ab6 <- 0x38ad2
 * <- 0x33586. Each case resumes where the game itself goes when the object is absent:
 *   0x564d24 / 0x564da6  eboot 0x660fc0 gave no component for a list entry (r12 = 0): the next
 *                        object (0x564d92) or the next entry (0x564d00); the most frequent
 *                        crash, 4 times since 3 Nov, 30-40 s after loading a save;
 *   0x144c60 / 0x14934f  destroying an object whose vtable is gone (rax = 0): its slot is
 *                        cleared without the destructor (0x144c71) / skipped (0x149360); the
 *                        "Fim" screen of the ending, 9 Nov;
 *   0x14cce7             a reference released on no object (r14 = 0): return (0x14ced6); the
 *                        ending, 5 Nov.
 * Returns the image offset to resume at, 0 for any other fault. SOTC_FIX_NULL_OBJECTS=0 (or
 * SOTC_FIX_564D24=0) off. */
static uintptr_t null_object_resume(uintptr_t at, uint64_t rax, uint64_t rcx, uint64_t rsi, uint64_t r12, uint64_t r14) {
    static int fix=-1;
    if (fix<0) {
        const char *v=getenv("SOTC_FIX_NULL_OBJECTS"), *w=getenv("SOTC_FIX_564D24");
        fix=!((v && v[0]=='0') || (w && w[0]=='0'));
    }
    uintptr_t resume;
    if (!fix) resume=0;
    else if (r12==0 && at==0x564d24) resume=0x564d92;
    else if (r12==0 && at==0x564da6) resume=0x564d00;
    else if (rax==0 && at==0x144c60) resume=0x144c71;
    else if (rax==0 && at==0x14934f) resume=0x149360;
    else if (r14==0 && at==0x14cce7) resume=0x14ced6;
    /* 0x499cc: the allocator (0x49960..0x49a00) unlinking a heap block from its size list found
     * the block's list links already zero (rax = rcx = 0: freed twice, or its memory cleared);
     * 19 Nov, right after a 0x564d24 skip, saving the profile. Treated as "not in the list": both
     * link writes and the count decrement skipped (0x499e0 clears the block's fields as the
     * normal path does). Logged below like the others, so the heap damage behind it stays visible
     * (SotC-Work, PR #464). */
    else if (rax==0 && rcx==0 && at==0x499cc) resume=0x499e0;
    /* 0x494ab: the heap free (ends at 0x4954d), after joining the freed block with its free
     * neighbours (0x495e0), reads the joined block's previous-block link (rsi = [rbx]) to see
     * whether the heap's trailing pages can be returned; the link was zero (the header of the free
     * block before it had been cleared). Issue #523, 2 Dec, 2 h 10 min on horseback (RTX 5070 Ti,
     * heap guard on). Resumes at 0x49512, the path where nothing is returned: the block is still
     * put in its free list, only the page trim is skipped. Same heap damage as 0x499cc. */
    else if (rsi==0 && at==0x494ab) resume=0x49512;
    else resume=0;
    if (resume) {
        static long skipped;
        const long n=__atomic_add_fetch(&skipped,1,__ATOMIC_RELAXED);
        if (n<=8 || (n & (n-1))==0)
            fprintf(stderr,"SOTC FIX null object at guest %#llx skipped (resumes at %#llx; %ld so far)\n",
                    (unsigned long long)at,(unsigned long long)resume,n);
    }
    return resume;
}
#ifdef _WIN32
static void describe_address(char *out, size_t size, uintptr_t address) {
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    if (image && address-(uintptr_t)image<0x20000000) { snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image); return; }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
    snprintf(out,size,"%p",(void *)address);
}
/* sotc: BB_STACKS_TRIGGER=<file>: when the file appears it is removed and every other thread is
 * suspended in turn and reported (name, rip, frame-pointer chain) to stderr: hangs without a
 * debugger. Guest code keeps frame pointers. */
static int read_word(uintptr_t address, uintptr_t *value) {
    SIZE_T n=0;
    return ReadProcessMemory(GetCurrentProcess(),(const void *)address,value,sizeof(*value),&n) && n==sizeof(*value);
}
static void dump_thread_stacks(void) {
    typedef HRESULT (WINAPI *GetDescription)(HANDLE,PWSTR *);
    static GetDescription get_description;
    if (!get_description) get_description=(GetDescription)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    if (snapshot==INVALID_HANDLE_VALUE) return;
    THREADENTRY32 entry={.dwSize=sizeof(entry)};
    DWORD self=GetCurrentThreadId(), pid=GetCurrentProcessId();
    fprintf(stderr,"STACKS: begin\n");
    for (BOOL more=Thread32First(snapshot,&entry); more; more=Thread32Next(snapshot,&entry)) {
        if (entry.th32OwnerProcessID!=pid || entry.th32ThreadID==self) continue;
        HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ThreadID);
        if (!thread) continue;
        char name[96]="";
        PWSTR wide=NULL;
        if (get_description && SUCCEEDED(get_description(thread,&wide)) && wide) {
            WideCharToMultiByte(CP_UTF8,0,wide,-1,name,sizeof(name),NULL,NULL);
            LocalFree(wide);
        }
        /* sotc: only registers and raw stack words are read while the thread is suspended
         * (syscalls, no locks); describing and printing wait until it runs again. stdio, the heap
         * or the loader lock (GetModuleHandleEx) held by the suspended thread would otherwise
         * block this one for good, and the watchdog would freeze the game it reports on. */
        static uintptr_t chain[24], words[0x3000/8];
        int chain_count=0, word_count=0, captured=0;
        CONTEXT c={.ContextFlags=CONTEXT_CONTROL|CONTEXT_INTEGER};
        if (SuspendThread(thread)!=(DWORD)-1) {
            if (GetThreadContext(thread,&c)) {
                captured=1;
                uintptr_t rbp=(uintptr_t)c.Rbp, frame[2];
                while (chain_count<24 && rbp) {
                    if (!read_word(rbp,&frame[0]) || !read_word(rbp+8,&frame[1]) || !frame[1]) break;
                    chain[chain_count++]=frame[1];
                    if (frame[0]<=rbp) break;
                    rbp=frame[0];
                }
                while (word_count<(int)(sizeof(words)/sizeof(words[0])) &&
                       read_word((uintptr_t)c.Rsp+(uintptr_t)word_count*8,&words[word_count])) ++word_count;
            }
            ResumeThread(thread);
        }
        if (captured) {
            char where[MAX_PATH+64];
            describe_address(where,sizeof(where),(uintptr_t)c.Rip);
            fprintf(stderr,"thread %lu '%s': rip %s rsp=%016llx\n",entry.th32ThreadID,name,where,c.Rsp);
            for (int depth=0;depth<chain_count;++depth) {
                describe_address(where,sizeof(where),chain[depth]);
                fprintf(stderr,"    #%d %s\n",depth,where);
            }
            /* Guest and loader return addresses near the top of the stack (frames without
             * rbp); loader ones as exe offsets for llvm-addr2line (ImageBase 0x140000000). */
            int found=0, host=0;
            const uintptr_t exe=(uintptr_t)GetModuleHandleA(NULL);
            for (int k=0; k<word_count && found<14+host; ++k) {
                const uintptr_t value=words[k];
                if (image && value-(uintptr_t)image<0x4000000) {
                    fprintf(stderr,"    [rsp+0x%llx] guest 0x%llx\n",(unsigned long long)k*8,
                            (unsigned long long)(value-(uintptr_t)image));
                    ++found;
                } else if (host<24 && value-exe>0x1000 && value-exe<0x4000000) {
                    fprintf(stderr,"    [rsp+0x%llx] exe 0x%llx\n",(unsigned long long)k*8,
                            (unsigned long long)(value-exe+0x140000000ull));
                    ++host;
                }
            }
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    fprintf(stderr,"STACKS: end\n");
    fflush(stderr);
}
/* sotc: SOTC_PEEK=<image offset>[,<offset>...]: after SOTC_PEEK_DELAY s (default 40) prints
 * 0xd8 bytes at each offset as 32-bit words (reading engine globals such as cvars). */
static DWORD WINAPI peek_thread(void *list) {
    const char *d=getenv("SOTC_PEEK_DELAY");
    Sleep((DWORD)(d ? atoi(d) : 40)*1000u);
    char buffer[512];
    snprintf(buffer,sizeof(buffer),"%s",(const char *)list);
    for (char *item=strtok(buffer,","); item; item=strtok(NULL,",")) {
        const uintptr_t at=(uintptr_t)image+(uintptr_t)strtoull(item,NULL,16);
        uint32_t words[0xd8/4];
        SIZE_T n=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(const void *)at,words,sizeof(words),&n) || n!=sizeof(words)) continue;
        fprintf(stderr,"SOTC PEEK %s:",item);
        for (size_t k=0;k<sizeof(words)/4;++k) fprintf(stderr," %x",words[k]);
        fprintf(stderr,"\n");
    }
    fflush(stderr);
    return 0;
}
/* sotc: 1 when the game's folder is on a hard disk (seek penalty), 0 on an SSD, -1 unknown. */
static int game_disk_hdd=-1;
/* sotc: the session's system in the event log: CPU, RAM, threads and whether the game's folder is
 * on a hard disk (seek penalty: new areas stall on scattered reads there) or an SSD. */
static void event_session_start(const char *app0) {
    unsigned regs[12]={0};
    char cpu[49]="?";
    unsigned max_ext=0;
    __cpuid(0x80000000,max_ext,regs[1],regs[2],regs[3]);
    if (max_ext>=0x80000004) {
        for (unsigned i=0;i<3;++i) __cpuid(0x80000002+i,regs[i*4],regs[i*4+1],regs[i*4+2],regs[i*4+3]);
        memcpy(cpu,regs,48); cpu[48]=0;
        char *p=cpu; while (*p==' ') ++p;
        memmove(cpu,p,strlen(p)+1);
    }
    MEMORYSTATUSEX mem={.dwLength=sizeof(mem)};
    GlobalMemoryStatusEx(&mem);
    const char *disk=SOTC_T("desconhecido","unknown");
    if (app0 && app0[0] && app0[1]==':') {
        char volume[16];
        snprintf(volume,sizeof(volume),"\\\\.\\%c:",app0[0]);
        HANDLE h=CreateFileA(volume,0,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
        if (h!=INVALID_HANDLE_VALUE) {
            STORAGE_PROPERTY_QUERY query={.PropertyId=StorageDeviceSeekPenaltyProperty,.QueryType=PropertyStandardQuery};
            DEVICE_SEEK_PENALTY_DESCRIPTOR seek={0};
            DWORD got=0;
            if (DeviceIoControl(h,IOCTL_STORAGE_QUERY_PROPERTY,&query,sizeof(query),&seek,sizeof(seek),&got,NULL) &&
                got>=sizeof(seek)) {
                disk=seek.IncursSeekPenalty ? SOTC_T("HD (disco mecânico: lugares novos podem travar)",
                                                     "HDD (spinning disk: new areas may stall)") : "SSD";
                game_disk_hdd=seek.IncursSeekPenalty ? 1 : 0;
            }
            CloseHandle(h);
        }
    }
    sotc_event("SESSION",SOTC_T("CPU: %s | %lu threads | RAM: %llu GB | pasta do jogo: %s (%s)",
                                "CPU: %s | %lu threads | RAM: %llu GB | game folder: %s (%s)"),
               cpu,(unsigned long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS),
               (unsigned long long)((mem.ullTotalPhys+(1ull<<29))>>30),app0 ? app0 : "?",disk);
}
/* sotc: read-ahead of the game's archives (SOTC_PREFETCH=0 turns it off). A new area makes the
 * game read many scattered pieces of pakN.psarc (12 GB); on a hard disk each waits for a seek and
 * the frame stalls (54 ms of 83 in "io" on the user's HDD, FPS down to 5). Once the game has
 * shown 20 s of frames the *.psarc files are read once, in order (~150 MB/s on a HDD), with a low
 * I/O priority hint so the game's own reads go first; Windows keeps them in its file cache (RAM), and later
 * reads of the game come from memory. Skipped when they are more than half the RAM. */
static char prefetch_dir[1024];
static DWORD WINAPI prefetch_thread(void *unused) {
    (void)unused;
    /* Not while the shader cache loads (thousands of small files, on the same disk as a rule: the
     * boot's loading screen took 2 minutes instead of 2 s with both; the game's logos already
     * flip then): once the preload is over and 20 s of game frames came after it. */
    while (!bbgpu_warmup_finished()) Sleep(500);
    const uint64_t after=bbgpu_flip_count()+1200;
    while (bbgpu_flip_count()<after) Sleep(1000);
    char pattern[1100];
    snprintf(pattern,sizeof(pattern),"%s\\*.psarc",prefetch_dir);
    WIN32_FIND_DATAA found;
    HANDLE find=FindFirstFileA(pattern,&found);
    if (find==INVALID_HANDLE_VALUE) return 0;
    char names[64][MAX_PATH]; unsigned long long sizes[64]; int count=0;
    unsigned long long total=0;
    do {
        if (count<64 && !(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            snprintf(names[count],MAX_PATH,"%s",found.cFileName);
            sizes[count]=((unsigned long long)found.nFileSizeHigh<<32)|found.nFileSizeLow;
            total+=sizes[count++];
        }
    } while (FindNextFileA(find,&found));
    FindClose(find);
    MEMORYSTATUSEX mem={.dwLength=sizeof(mem)};
    if (!GlobalMemoryStatusEx(&mem) || total>mem.ullTotalPhys/2) {
        fprintf(stderr,"SOTC prefetch: skipped (%llu MiB of archives, %llu MiB of RAM)\n",total>>20,
                (unsigned long long)(mem.ullTotalPhys>>20));
        return 0;
    }
    /* The small archives first (boot and common data), then the big one. */
    for (int i=0;i<count;++i) for (int j=i+1;j<count;++j) if (sizes[j]<sizes[i]) {
        unsigned long long s=sizes[i]; sizes[i]=sizes[j]; sizes[j]=s;
        char t[MAX_PATH]; memcpy(t,names[i],MAX_PATH); memcpy(names[i],names[j],MAX_PATH); memcpy(names[j],t,MAX_PATH);
    }
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_LOWEST);
    const DWORD chunk=4u<<20;
    void *buffer=VirtualAlloc(NULL,chunk,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!buffer) return 0;
    const DWORD start=GetTickCount();
    unsigned long long done=0;
    for (int i=0;i<count;++i) {
        char path[1400];
        snprintf(path,sizeof(path),"%s\\%s",prefetch_dir,names[i]);
        HANDLE f=CreateFileA(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,
                             OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN,NULL);
        if (f==INVALID_HANDLE_VALUE) continue;
        FILE_IO_PRIORITY_HINT_INFO hint={.PriorityHint=IoPriorityHintLow};
        SetFileInformationByHandle(f,FileIoPriorityHintInfo,&hint,sizeof(hint));
        DWORD n=0;
        while (ReadFile(f,buffer,chunk,&n,NULL) && n) done+=n;
        CloseHandle(f);
    }
    VirtualFree(buffer,0,MEM_RELEASE);
    sotc_event("DISK",SOTC_T("Arquivos do jogo lidos antecipadamente: %llu MiB em %.1f s (agora vêm da RAM)",
                             "Game archives read ahead: %llu MiB in %.1f s (now served from RAM)"),done>>20,
               (GetTickCount()-start)/1000.0);
    return 0;
}
/* sotc: hang watchdog (SOTC_WATCHDOG=0 turns it off). Now and then the game stops presenting for
 * good: no flip, PS4SyncEvent waits growing, the player has to close it (user, 20 Oct). It could
 * not be caught on purpose (8 attract runs without one), so after 15 s without a game frame the
 * thread stacks go to the log once per stall, like BB_STACKS_TRIGGER. */
static DWORD WINAPI hang_watchdog(void *unused) {
    (void)unused;
    uint64_t last=0;
    int still=0, dumped=0;
    for (;;) {
        Sleep(1000);
        const uint64_t flips=bbgpu_flip_count();
        if (flips!=last || flips<100) { last=flips; still=0; dumped=0; continue; }
        if (++still>=15 && !dumped) {
            dumped=1;
            sotc_event("ERROR",SOTC_T("Jogo parado: nenhum quadro há %d s (pilhas das threads no log da sessão)",
                                      "Game stalled: no frame for %d s (thread stacks in the session log)"),still);
            fprintf(stderr,"SOTC WATCHDOG: no game frame for %d s (flips %llu); thread stacks:\n",still,(unsigned long long)flips);
            dump_thread_stacks();
        }
    }
    return 0;
}
/* sotc: SOTC_PROFILE=<thread name part>: samples that thread every ~1 ms (SuspendThread +
 * GetThreadContext) from SOTC_PROFILE_DELAY (default 20) s for SOTC_PROFILE_SECONDS (default 15)
 * s, then prints the hottest instructions (leaf) and the hottest frames anywhere on the
 * frame-pointer chain (inclusive). exe offsets: llvm-symbolizer on out/gpu/bb-probe.exe.
 * SOTC_PROFILE_SLOW_MS=<ms>: only the samples of frames (flip to flip) longer than that count;
 * the samples of each frame wait until its flip decides (what a stutter frame spends time on). */
#define PROFILE_SLOTS 65536
typedef struct { uintptr_t address; unsigned leaf, inclusive; } ProfileSlot;
static ProfileSlot *profile_slots;
static void profile_add(uintptr_t address, int leaf) {
    size_t i=(address*0x9E3779B97F4A7C15ull)>>48;
    for (size_t n=0;n<PROFILE_SLOTS;++n,i=(i+1)&(PROFILE_SLOTS-1)) {
        ProfileSlot *s=&profile_slots[i];
        if (!s->address) s->address=address;
        if (s->address==address) { if (leaf) ++s->leaf; ++s->inclusive; return; }
    }
}
/* (system leaf, first own caller) pairs. */
typedef struct { uintptr_t leaf, caller; unsigned count; } ProfilePair;
static ProfilePair profile_pairs[4096];
static void profile_pair(uintptr_t exe, uintptr_t leaf, uintptr_t caller) {
    (void)exe;
    for (int i=0;i<4096;++i) {
        ProfilePair *p=&profile_pairs[i];
        if (!p->count) { p->leaf=leaf; p->caller=caller; }
        if (p->leaf==leaf && p->caller==caller) { ++p->count; return; }
    }
}
/* SOTC_PROFILE_SLOW_MS: the current frame's samples, kept until its flip. */
typedef struct { uintptr_t address, caller; int kind; } ProfilePending; /* 1 leaf, 0 caller, 2 pair */
#define PROFILE_PENDING 262144
static ProfilePending *profile_pending;
static size_t profile_pending_count;
static int profile_slow_ms;
static void profile_note(uintptr_t address, int leaf) {
    if (!profile_slow_ms) { profile_add(address,leaf); return; }
    if (profile_pending_count<PROFILE_PENDING)
        profile_pending[profile_pending_count++]=(ProfilePending){address,0,leaf};
}
static void profile_note_pair(uintptr_t exe, uintptr_t leaf, uintptr_t caller) {
    if (!profile_slow_ms) { profile_pair(exe,leaf,caller); return; }
    if (profile_pending_count<PROFILE_PENDING)
        profile_pending[profile_pending_count++]=(ProfilePending){leaf,caller,2};
}
static void profile_settle(int keep) {
    for (size_t i=0; keep && i<profile_pending_count; ++i) {
        const ProfilePending *p=&profile_pending[i];
        if (p->kind==2) profile_pair(0,p->address,p->caller);
        else profile_add(p->address,p->kind);
    }
    profile_pending_count=0;
}
static int profile_by_pair(const void *a, const void *b) {
    return (int)((const ProfilePair *)b)->count-(int)((const ProfilePair *)a)->count;
}
static int profile_by_leaf(const void *a, const void *b) {
    return (int)((const ProfileSlot *)b)->leaf-(int)((const ProfileSlot *)a)->leaf;
}
static int profile_by_inclusive(const void *a, const void *b) {
    return (int)((const ProfileSlot *)b)->inclusive-(int)((const ProfileSlot *)a)->inclusive;
}
/* sotc: SOTC_THREAD_TIMES=1: per-thread CPU time over the profile window (SOTC_PROFILE_DELAY to
 * +SOTC_PROFILE_SECONDS), with the flip count, to see which thread gains or loses busy time
 * between two flip modes without picking a thread up front. */
typedef struct { DWORD id; ULONGLONG cycles; char name[32]; } ThreadTimeRow;
static int thread_times_snapshot(ThreadTimeRow *rows, int max) {
    typedef HRESULT (WINAPI *Describe)(HANDLE, PWSTR *);
    static Describe describe;
    if (!describe) describe=(Describe)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    int n=0;
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    THREADENTRY32 te={.dwSize=sizeof(te)};
    for (BOOL ok=Thread32First(snapshot,&te); ok && n<max; ok=Thread32Next(snapshot,&te)) {
        if (te.th32OwnerProcessID!=GetCurrentProcessId()) continue;
        HANDLE t=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,te.th32ThreadID);
        if (!t) continue;
        ThreadTimeRow *r=&rows[n];
        r->id=te.th32ThreadID; r->name[0]=0;
        if (!QueryThreadCycleTime(t,&r->cycles)) r->cycles=0;
        PWSTR text=NULL;
        if (describe && SUCCEEDED(describe(t,&text)) && text) {
            WideCharToMultiByte(CP_UTF8,0,text,-1,r->name,sizeof(r->name),NULL,NULL);
            LocalFree(text);
        }
        CloseHandle(t); ++n;
    }
    CloseHandle(snapshot);
    return n;
}
/* sotc: SOTC_PIN (default: on for CPUs with SMT and 6 or more cores; SOTC_PIN=0 off, =1 forces).
 * The port's three heavy GPU threads (draw, command processor, recorder; each 55-80% of a core)
 * share physical cores with the game's four busy job workers and the rest, and a thread on a busy
 * SMT sibling runs far slower. Each of the three gets a physical core of its own (cores 1, 2, 3:
 * core 0 takes the OS interrupts), the other thread of those cores stays empty, and every other
 * thread of the process is kept on the remaining cores. On a Ryzen 5 5600X (Shrine of Worship,
 * 5880 draws/frame, no frame generation) this is 59 -> 65 FPS; leaving the siblings open to other
 * threads gives only 60.7. Re-applied every 2 s because threads come and go. */
static DWORD WINAPI thread_placement(void *unused) {
    (void)unused;
    typedef HRESULT (WINAPI *Describe)(HANDLE, PWSTR *);
    Describe describe=(Describe)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    const char *mode=getenv("SOTC_PIN");
    if (!describe || (mode && mode[0]=='0')) return 0;
    DWORD length=0;
    GetLogicalProcessorInformationEx(RelationProcessorCore,NULL,&length);
    if (!length) return 0;
    uint8_t *buffer=malloc(length);
    if (!buffer || !GetLogicalProcessorInformationEx(RelationProcessorCore,(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buffer,&length)) { free(buffer); return 0; }
    DWORD_PTR cores[64]; int core_count=0, smt=1;
    for (DWORD at=0; at<length && core_count<64;) {
        const PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX row=(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buffer+at);
        if (row->Relationship==RelationProcessorCore && row->Processor.GroupCount>=1 && row->Processor.GroupMask[0].Group==0) {
            const DWORD_PTR mask=row->Processor.GroupMask[0].Mask;
            if (__builtin_popcountll((unsigned long long)mask)<2) smt=0;
            cores[core_count++]=mask;
        }
        at+=row->Size;
    }
    free(buffer);
    DWORD_PTR process_mask=0, system_mask=0;
    GetProcessAffinityMask(GetCurrentProcess(),&process_mask,&system_mask);
    const int forced=mode && mode[0]=='1';
    if (core_count<4 || (!forced && (!smt || core_count<6))) return 0;
    /* One logical processor (the lowest) of cores 1-3 per heavy thread; the whole of those cores is
     * closed to every other thread. */
    DWORD_PTR pinned[3], closed=0;
    for (int i=0;i<3;++i) {
        pinned[i]=cores[i+1] & (~cores[i+1]+1);
        closed|=cores[i+1];
    }
    const DWORD_PTR others=process_mask & ~closed;
    if (!others) return 0;
    static const wchar_t *wanted[3]={L"GpuDraw",L"GpuCommandProcessor",L"GpuRecorder"};
    int told=0;
    const int priority=getenv("SOTC_PIN_PRIO") ? atoi(getenv("SOTC_PIN_PRIO")) : 0;
    /* Loading screens (no frames) use every thread at once (texture decompression, file reads,
     * shader work): with the placement on, the first load took 6.6 s instead of 3.8 s and a
     * new area about 8 s longer. So it only holds while the game shows 25 frames a second or more. */
    uint64_t flips_before=bbgpu_flip_count();
    ULONGLONG time_before=GetTickCount64();
    int placed_mode=-1;
    for (;;) {
        Sleep(told ? 1000 : 2000);
        const uint64_t flips_now=bbgpu_flip_count();
        const ULONGLONG time_now=GetTickCount64();
        const double fps=(double)(flips_now-flips_before)*1000.0/(double)(time_now>time_before ? time_now-time_before : 1);
        flips_before=flips_now; time_before=time_now;
        const int playing=fps>=25.0;
        if (playing==placed_mode && playing==0) continue; /* already released */
        placed_mode=playing;
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
        if (snapshot==INVALID_HANDLE_VALUE) continue;
        THREADENTRY32 te={.dwSize=sizeof(te)};
        int placed=0;
        for (BOOL ok=Thread32First(snapshot,&te); ok; ok=Thread32Next(snapshot,&te)) {
            if (te.th32OwnerProcessID!=GetCurrentProcessId() || te.th32ThreadID==GetCurrentThreadId()) continue;
            HANDLE t=OpenThread(THREAD_QUERY_LIMITED_INFORMATION|THREAD_SET_INFORMATION,FALSE,te.th32ThreadID);
            if (!t) continue;
            DWORD_PTR mask=playing ? others : process_mask;
            PWSTR text=NULL;
            if (SUCCEEDED(describe(t,&text)) && text) {
                for (int i=0;i<3;++i) if (wcsstr(text,wanted[i])) {
                    if (playing) mask=pinned[i];
                    ++placed;
                    if (priority && playing) SetThreadPriority(t,THREAD_PRIORITY_HIGHEST);
                }
                if (priority>=2 && wcsstr(text,L"BPE JobWorker")) SetThreadPriority(t,THREAD_PRIORITY_BELOW_NORMAL);
                LocalFree(text);
            }
            SetThreadAffinityMask(t,mask);
            CloseHandle(t);
        }
        CloseHandle(snapshot);
        if (!told && playing && placed==3) {
            told=1;
            fprintf(stderr,"Runtime: thread placement: GPU draw / command processor / recorder on logical CPUs %d, %d, %d (own cores); the rest on mask 0x%llx\n",
                    __builtin_ctzll((unsigned long long)pinned[0]),__builtin_ctzll((unsigned long long)pinned[1]),
                    __builtin_ctzll((unsigned long long)pinned[2]),(unsigned long long)others);
        }
    }
    return 0;
}
static DWORD WINAPI thread_times(void *unused) {
    (void)unused;
    const char *delay=getenv("SOTC_PROFILE_DELAY"), *seconds=getenv("SOTC_PROFILE_SECONDS");
    Sleep((delay ? atoi(delay) : 20)*1000);
    static ThreadTimeRow before[256], after[256];
    const uint64_t flips0=bbgpu_flip_count();
    const int nb=thread_times_snapshot(before,256);
    const ULONGLONG t0=GetTickCount64();
    Sleep((seconds ? atoi(seconds) : 15)*1000);
    const int na=thread_times_snapshot(after,256);
    const double ms=(double)(GetTickCount64()-t0);
    const uint64_t frames=bbgpu_flip_count()-flips0;
    fprintf(stderr,"SOTC thread times: %.0f ms, %llu flips\n",ms,(unsigned long long)frames);
    for (int i=0;i<na;++i) {
        ULONGLONG start=0;
        for (int j=0;j<nb;++j) if (before[j].id==after[i].id) { start=before[j].cycles; break; }
        if (after[i].cycles<=start) continue;
        /* Cycles, not time; report both raw and per-flip so two runs compare by share. */
        const double mcycles=(double)(after[i].cycles-start)/1e6;
        if (mcycles<1.0) continue;
        fprintf(stderr,"  tid %6lu %-32s %10.1f Mcycles  %8.3f Mc/flip\n",
                (unsigned long)after[i].id,after[i].name[0]?after[i].name:"?",
                mcycles,frames?mcycles/(double)frames:0.0);
    }
    return 0;
}
static DWORD WINAPI profiler(void *name) {
    typedef HRESULT (WINAPI *Describe)(HANDLE, PWSTR *);
    Describe describe=(Describe)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    const char *delay=getenv("SOTC_PROFILE_DELAY"), *seconds=getenv("SOTC_PROFILE_SECONDS");
    Sleep((delay ? atoi(delay) : 20)*1000);
    wchar_t wanted[128];
    MultiByteToWideChar(CP_UTF8,0,(const char *)name,-1,wanted,128);
    DWORD target=0;
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    THREADENTRY32 te={.dwSize=sizeof(te)};
    for (BOOL ok=Thread32First(snapshot,&te); ok && !target; ok=Thread32Next(snapshot,&te)) {
        if (te.th32OwnerProcessID!=GetCurrentProcessId()) continue;
        HANDLE t=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,te.th32ThreadID);
        PWSTR text=NULL;
        if (t && describe && SUCCEEDED(describe(t,&text)) && text) {
            if (wcsstr(text,wanted)) target=te.th32ThreadID;
            LocalFree(text);
        }
        if (t) CloseHandle(t);
    }
    CloseHandle(snapshot);
    if (!target) { fprintf(stderr,"SOTC profile: no thread named like %s\n",(const char *)name); return 0; }
    HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,target);
    profile_slots=calloc(PROFILE_SLOTS,sizeof(*profile_slots));
    if (getenv("SOTC_PROFILE_SLOW_MS")) profile_slow_ms=atoi(getenv("SOTC_PROFILE_SLOW_MS"));
    if (profile_slow_ms) profile_pending=calloc(PROFILE_PENDING,sizeof(*profile_pending));
    if (!thread || !profile_slots || (profile_slow_ms && !profile_pending)) return 0;
    const ULONGLONG end=GetTickCount64()+(ULONGLONG)(seconds ? atoi(seconds) : 15)*1000;
    unsigned samples=0, frame_samples=0, slow_frames=0;
    uint64_t frame_flips=bbgpu_flip_count();
    ULONGLONG frame_start=GetTickCount64();
    timeBeginPeriod(1);
    while (GetTickCount64()<end) {
        if (profile_slow_ms && bbgpu_flip_count()!=frame_flips) {
            const ULONGLONG now=GetTickCount64();
            const int slow=now-frame_start>=(ULONGLONG)profile_slow_ms;
            profile_settle(slow);
            if (slow) { samples+=frame_samples; ++slow_frames; }
            frame_samples=0; frame_flips=bbgpu_flip_count(); frame_start=now;
        }
        if (SuspendThread(thread)!=(DWORD)-1) {
            CONTEXT c={.ContextFlags=CONTEXT_CONTROL|CONTEXT_INTEGER};
            if (GetThreadContext(thread,&c)) {
                if (profile_slow_ms) ++frame_samples; else ++samples;
                profile_note((uintptr_t)c.Rip,1);
                const uintptr_t leaf=(uintptr_t)c.Rip;
                int first_own=1;
                /* sotc: RtlVirtualUnwind on a snapshot taken mid-prologue can read a garbage
                 * address; that fault ended the whole game (ntdll, "not ours", unhandled). The
                 * handler's recovery point resumes here instead and the rest of the stack is
                 * dropped. depth is volatile: it is read after the jump. */
                sigjmp_buf unwind_recover;
                volatile int depth=0;
                if (sigsetjmp(unwind_recover,0)) depth=32;
                else runtime_fault_recover=&unwind_recover;
                /* Callers through the unwind tables (.pdata): system DLLs keep no frame pointers. */
                for (; depth<32; ++depth) {
                    DWORD64 base=0;
                    PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry(c.Rip,&base,NULL);
                    if (fn) {
                        PVOID handler_data=NULL; DWORD64 establisher=0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,fn,&c,&handler_data,&establisher,NULL);
                    } else {
                        uintptr_t ret;
                        if (!read_word((uintptr_t)c.Rsp,&ret)) break;
                        c.Rip=ret; c.Rsp+=8;
                    }
                    if (!c.Rip) break;
                    profile_note((uintptr_t)c.Rip,0);
                    /* The first frame in the loader/GPU library that leads to a system leaf:
                     * who waits, locks or calls the driver. */
                    if (first_own && (uintptr_t)c.Rip-(uintptr_t)GetModuleHandleA(NULL)<0x4000000 &&
                        leaf-(uintptr_t)GetModuleHandleA(NULL)>=0x4000000) {
                        first_own=0;
                        profile_note_pair((uintptr_t)GetModuleHandleA(NULL),leaf,(uintptr_t)c.Rip);
                    }
                }
                runtime_fault_recover=NULL;
            }
            ResumeThread(thread);
        }
        Sleep(1);
    }
    timeEndPeriod(1);
    char where[MAX_PATH+64];
    fprintf(stderr,"SOTC profile of %s: %u samples\n",(const char *)name,samples);
    if (profile_slow_ms) fprintf(stderr,"SOTC profile: %u frames over %d ms\n",slow_frames,profile_slow_ms);
    if (!samples) return 0;
    /* SOTC_PROFILE_OUT=<file>: every sampled address (module offset, leaf, inclusive), for
     * per-function totals offline (tools/profile_sym.py --functions). */
    if (getenv("SOTC_PROFILE_OUT")) {
        FILE *out=fopen(getenv("SOTC_PROFILE_OUT"),"w");
        for (size_t i=0; out && i<PROFILE_SLOTS; ++i) {
            if (!profile_slots[i].address) continue;
            describe_address(where,sizeof(where),profile_slots[i].address);
            fprintf(out,"%s %u %u\n",where,profile_slots[i].leaf,profile_slots[i].inclusive);
        }
        if (out) { fprintf(out,"samples %u\n",samples); fclose(out); }
    }
    qsort(profile_slots,PROFILE_SLOTS,sizeof(*profile_slots),profile_by_leaf);
    fprintf(stderr,"  leaf:\n");
    for (int i=0;i<40 && profile_slots[i].leaf;++i) {
        describe_address(where,sizeof(where),profile_slots[i].address);
        fprintf(stderr,"  %5.1f%% %s\n",100.0*profile_slots[i].leaf/samples,where);
    }
    qsort(profile_pairs,4096,sizeof(*profile_pairs),profile_by_pair);
    fprintf(stderr,"  system leaf <- first own caller:\n");
    for (int i=0;i<30 && profile_pairs[i].count;++i) {
        char caller[MAX_PATH+64];
        describe_address(where,sizeof(where),profile_pairs[i].leaf);
        describe_address(caller,sizeof(caller),profile_pairs[i].caller);
        fprintf(stderr,"  %5.1f%% %s <- %s\n",100.0*profile_pairs[i].count/samples,where,caller);
    }
    qsort(profile_slots,PROFILE_SLOTS,sizeof(*profile_slots),profile_by_inclusive);
    fprintf(stderr,"  inclusive:\n");
    for (int i=0;i<60 && profile_slots[i].inclusive;++i) {
        describe_address(where,sizeof(where),profile_slots[i].address);
        fprintf(stderr,"  %5.1f%% %s\n",100.0*profile_slots[i].inclusive/samples,where);
    }
    fflush(stderr);
    return 0;
}
/* sotc: SOTC_PROFILE=*: every thread of the process, from SOTC_PROFILE_DELAY for
 * SOTC_PROFILE_SECONDS: loading stalls (a new area) had no single thread to blame. Every ~2 ms
 * each thread that ran since the last look (its cycle count moved) is sampled like the one-thread
 * profiler (leaf, then callers through the unwind tables); idle threads cost nothing. The report
 * lists the threads by busy samples with their kernel and user time, then the hottest frames of
 * the busiest; SOTC_PROFILE_OUT gets every (thread, address, leaf, inclusive) line for offline
 * symbolization. Guest threads have no description: SOTC_THREAD_IDS=1 logs their host ids. */
#define ALL_MAX_THREADS 192
#define ALL_SLOTS (1u<<18)
typedef struct { uint32_t thread; uintptr_t address; unsigned leaf, inclusive; } AllSlot;
typedef struct {
    DWORD tid; HANDLE handle; char name[64]; ULONG64 cycles; unsigned busy;
    FILETIME kernel0, user0, kernel1, user1;
} AllThread;
static AllSlot *all_slots;
static AllThread all_threads[ALL_MAX_THREADS];
static void all_add(uint32_t thread, uintptr_t address, int leaf) {
    size_t i=((address*0x9E3779B97F4A7C15ull)^((uint64_t)(thread+1)*0xC2B2AE3D27D4EB4Full))>>46;
    for (size_t n=0;n<ALL_SLOTS;++n,i=(i+1)&(ALL_SLOTS-1)) {
        AllSlot *s=&all_slots[i];
        if (!s->address) { s->address=address; s->thread=thread; }
        if (s->address==address && s->thread==thread) { if (leaf) ++s->leaf; ++s->inclusive; return; }
    }
}
static int all_by_busy(const void *a, const void *b) {
    return (int)all_threads[*(const uint32_t *)b].busy-(int)all_threads[*(const uint32_t *)a].busy;
}
static int all_by_inclusive(const void *a, const void *b) {
    return (int)((const AllSlot *)b)->inclusive-(int)((const AllSlot *)a)->inclusive;
}
static double filetime_ms(FILETIME a, FILETIME b) {
    const ULONGLONG x=((ULONGLONG)a.dwHighDateTime<<32)|a.dwLowDateTime;
    const ULONGLONG y=((ULONGLONG)b.dwHighDateTime<<32)|b.dwLowDateTime;
    return (double)(y-x)/10000.0;
}
static DWORD WINAPI profiler_all(void *unused) {
    (void)unused;
    typedef HRESULT (WINAPI *Describe)(HANDLE, PWSTR *);
    Describe describe=(Describe)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    const char *delay=getenv("SOTC_PROFILE_DELAY"), *seconds=getenv("SOTC_PROFILE_SECONDS");
    Sleep((delay ? atoi(delay) : 20)*1000);
    /* sotc: SOTC_PROFILE_TRIGGER_FPS=<fps>: after the delay, wait until the frame rate over half a
     * second (what the on-screen counter shows) drops under <fps> while frames still come (not a
     * loading screen), then sample for SOTC_PROFILE_SECONDS: the dip itself, wherever it falls. */
    if (getenv("SOTC_PROFILE_TRIGGER_FPS")) {
        const double limit=atof(getenv("SOTC_PROFILE_TRIGGER_FPS"));
        uint64_t window_flips=bbgpu_flip_count();
        ULONGLONG window_start=GetTickCount64();
        for (;;) {
            Sleep(50);
            const ULONGLONG now=GetTickCount64();
            if (now-window_start<500) continue;
            const uint64_t flips=bbgpu_flip_count();
            const double fps=(double)(flips-window_flips)*1000.0/(double)(now-window_start);
            window_flips=flips; window_start=now;
            if (fps>=5.0 && fps<limit) {
                fprintf(stderr,"SOTC profile: triggered at %.1f FPS\n",fps);
                break;
            }
        }
    }
    all_slots=calloc(ALL_SLOTS,sizeof(*all_slots));
    if (!all_slots) return 0;
    uint32_t count=0;
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    THREADENTRY32 te={.dwSize=sizeof(te)};
    for (BOOL ok=Thread32First(snapshot,&te); ok && count<ALL_MAX_THREADS; ok=Thread32Next(snapshot,&te)) {
        if (te.th32OwnerProcessID!=GetCurrentProcessId() || te.th32ThreadID==GetCurrentThreadId()) continue;
        HANDLE h=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,te.th32ThreadID);
        if (!h) continue;
        AllThread *t=&all_threads[count++];
        t->tid=te.th32ThreadID;
        t->handle=h;
        PWSTR text=NULL;
        if (describe && SUCCEEDED(describe(h,&text)) && text) {
            WideCharToMultiByte(CP_UTF8,0,text,-1,t->name,sizeof(t->name),NULL,NULL);
            LocalFree(text);
        }
        QueryThreadCycleTime(h,&t->cycles);
        FILETIME created,exited;
        GetThreadTimes(h,&created,&exited,&t->kernel0,&t->user0);
    }
    CloseHandle(snapshot);
    const ULONGLONG end=GetTickCount64()+(ULONGLONG)(seconds ? atoi(seconds) : 10)*1000;
    unsigned rounds=0;
    timeBeginPeriod(1);
    while (GetTickCount64()<end) {
        ++rounds;
        for (uint32_t i=0;i<count;++i) {
            AllThread *t=&all_threads[i];
            ULONG64 cycles;
            if (!QueryThreadCycleTime(t->handle,&cycles) || cycles==t->cycles) continue;
            t->cycles=cycles;
            if (SuspendThread(t->handle)==(DWORD)-1) continue;
            CONTEXT c={.ContextFlags=CONTEXT_CONTROL|CONTEXT_INTEGER};
            if (GetThreadContext(t->handle,&c)) {
                ++t->busy;
                all_add(i,(uintptr_t)c.Rip,1);
                /* As the one-thread profiler: a bad unwind resumes here instead of ending the game. */
                sigjmp_buf unwind_recover;
                volatile int depth=0;
                if (sigsetjmp(unwind_recover,0)) depth=24;
                else runtime_fault_recover=&unwind_recover;
                for (; depth<24; ++depth) {
                    DWORD64 base=0;
                    PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry(c.Rip,&base,NULL);
                    if (fn) {
                        PVOID handler_data=NULL; DWORD64 establisher=0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,fn,&c,&handler_data,&establisher,NULL);
                    } else {
                        uintptr_t ret;
                        if (!read_word((uintptr_t)c.Rsp,&ret)) break;
                        c.Rip=ret; c.Rsp+=8;
                    }
                    if (!c.Rip) break;
                    all_add(i,(uintptr_t)c.Rip,0);
                }
                runtime_fault_recover=NULL;
            }
            ResumeThread(t->handle);
        }
        Sleep(2);
    }
    timeEndPeriod(1);
    uint32_t order[ALL_MAX_THREADS];
    for (uint32_t i=0;i<count;++i) {
        FILETIME created,exited;
        GetThreadTimes(all_threads[i].handle,&created,&exited,&all_threads[i].kernel1,&all_threads[i].user1);
        order[i]=i;
    }
    qsort(order,count,sizeof(*order),all_by_busy);
    char where[MAX_PATH+64];
    fprintf(stderr,"SOTC profile of all %u threads: %u rounds\n",count,rounds);
    for (uint32_t r=0;r<count && r<30 && all_threads[order[r]].busy;++r) {
        const AllThread *t=&all_threads[order[r]];
        fprintf(stderr,"  %6u busy  kernel %7.0f ms  user %7.0f ms  tid %5lu  '%s'\n",t->busy,
                filetime_ms(t->kernel0,t->kernel1),filetime_ms(t->user0,t->user1),t->tid,t->name);
    }
    /* The hottest frames (leaf and callers) of the busiest threads. */
    AllSlot *mine=calloc(4096,sizeof(*mine));
    for (uint32_t r=0;mine && r<count && r<8 && all_threads[order[r]].busy;++r) {
        size_t n=0;
        for (size_t s=0;s<ALL_SLOTS && n<4096;++s)
            if (all_slots[s].address && all_slots[s].thread==order[r]) mine[n++]=all_slots[s];
        qsort(mine,n,sizeof(*mine),all_by_inclusive);
        const AllThread *t=&all_threads[order[r]];
        fprintf(stderr,"  thread %lu '%s' (%u busy):\n",t->tid,t->name,t->busy);
        for (size_t s=0;s<n && s<14;++s) {
            describe_address(where,sizeof(where),mine[s].address);
            fprintf(stderr,"    %5.1f%% incl %5.1f%% leaf %s\n",100.0*mine[s].inclusive/t->busy,
                    100.0*mine[s].leaf/t->busy,where);
        }
    }
    free(mine);
    if (getenv("SOTC_PROFILE_OUT")) {
        FILE *out=fopen(getenv("SOTC_PROFILE_OUT"),"w");
        for (uint32_t i=0;out && i<count;++i)
            fprintf(out,"thread %lu %u %s\n",all_threads[i].tid,all_threads[i].busy,all_threads[i].name);
        for (size_t s=0;out && s<ALL_SLOTS;++s) {
            if (!all_slots[s].address) continue;
            describe_address(where,sizeof(where),all_slots[s].address);
            fprintf(out,"%lu %s %u %u\n",all_threads[all_slots[s].thread].tid,where,all_slots[s].leaf,all_slots[s].inclusive);
        }
        if (out) fclose(out);
    }
    fflush(stderr);
    return 0;
}
static DWORD WINAPI stacks_watcher(void *path) {
    for (;;) {
        Sleep(500);
        if (!remove((const char *)path)) dump_thread_stacks();
    }
    return 0;
}
/* sotc: a fatal fault also writes a minidump (threads, stacks and registers; the game's memory
 * around the crash goes to a .mem file next to it, runtime_crash_memory.c) to
 * <user>/crashes/, where the launcher keeps the session log of a crash. dbghelp is loaded at
 * start-up, not in the handler. SOTC_MINIDUMP=0 turns it off. */
typedef BOOL (WINAPI *MiniDumpWriteDumpFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                           PMINIDUMP_EXCEPTION_INFORMATION,
                                           PMINIDUMP_USER_STREAM_INFORMATION,
                                           PMINIDUMP_CALLBACK_INFORMATION);
static MiniDumpWriteDumpFn minidump_write;
static char crash_dump_dir[MAX_PATH];
static void minidump_prepare(const char *user_dir) {
    const char *v=getenv("SOTC_MINIDUMP");
    if (v && v[0]=='0') return;
    HMODULE dbghelp=LoadLibraryA("dbghelp.dll");
    if (dbghelp) minidump_write=(MiniDumpWriteDumpFn)(void *)GetProcAddress(dbghelp,"MiniDumpWriteDump");
    snprintf(crash_dump_dir,sizeof(crash_dump_dir),"%s/crashes",user_dir);
}
/* <user>/crashes/<time of the crash>_bb-probe.<extension> */
static void crash_file_path(char *path, size_t capacity, const SYSTEMTIME *t, const char *extension) {
    CreateDirectoryA(crash_dump_dir,NULL);
    snprintf(path,capacity,"%s/%04u-%02u-%02u_%02u-%02u-%02u_bb-probe.%s",crash_dump_dir,
             t->wYear,t->wMonth,t->wDay,t->wHour,t->wMinute,t->wSecond,extension);
}
static void minidump_write_now(EXCEPTION_POINTERS *info, const SYSTEMTIME *t) {
    if (!minidump_write || !crash_dump_dir[0]) return;
    char path[MAX_PATH+64];
    crash_file_path(path,sizeof(path),t,"dmp");
    HANDLE file=CreateFileA(path,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION exception={GetCurrentThreadId(),info,FALSE};
    const BOOL ok=minidump_write(GetCurrentProcess(),GetCurrentProcessId(),file,
                                 (MINIDUMP_TYPE)(MiniDumpWithThreadInfo|MiniDumpWithUnloadedModules),
                                 &exception,NULL,NULL);
    CloseHandle(file);
    fprintf(stderr,ok ? "Crash dump: %s\n" : "Crash dump failed: %s\n",path);
}
/* The thread writing the game's memory: a fault there must end the process, not wait for itself. */
static DWORD crash_memory_thread;
static void crash_memory_write_now(EXCEPTION_POINTERS *info, const SYSTEMTIME *t) {
    if (!crash_dump_dir[0]) return;
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    const CrashMemoryRequest request={
        .registers={c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp,
                    c->R8,c->R9,c->R10,c->R11,c->R12,c->R13,c->R14,c->R15},
        .rip=c->Rip,
        .fault_address=record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2 ?
                       record->ExceptionInformation[1] : 0,
        .code=record->ExceptionCode, .thread=GetCurrentThreadId()};
    char path[MAX_PATH+64];
    crash_file_path(path,sizeof(path),t,"mem");
    crash_memory_thread=GetCurrentThreadId();
    const int blocks=runtime_crash_memory_write(path,&request);
    if (blocks>=0) fprintf(stderr,"Crash memory: %s (%d KiB of the game's memory)\n",path,blocks);
}
static int fatal_reported;
static LONG fatal_exception(EXCEPTION_POINTERS *info) {
    if (crash_memory_thread==GetCurrentThreadId()) TerminateProcess(GetCurrentProcess(),3);
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) { Sleep(INFINITE); }
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2)
        fprintf(stderr,"Fault: %s access to %p at %s (thread %lu)\n",
                record->ExceptionInformation[0]==1 ? "write" : record->ExceptionInformation[0]==8 ? "execute" : "read",
                (void *)record->ExceptionInformation[1],where,GetCurrentThreadId());
    else
        fprintf(stderr,"Fault: exception 0x%08lx at %s (thread %lu)\n",record->ExceptionCode,where,GetCurrentThreadId());
    {
        /* sotc: the event log names the known faults (runtime_event.h). */
        const uintptr_t offset=(uintptr_t)c->Rip-(uintptr_t)image;
        const char *meaning=NULL;
        if (image && offset==0x1a371)
            meaning=SOTC_T("memória de páginas de textura do jogo esgotada (texturas Máxima ou vistas muito amplas)",
                           "the game's texture page pool ran out (Maximum textures or very wide views)");
        else if (image && (offset==0x49500 || offset==0x12c2b))
            meaning=SOTC_T("lista de memória livre de um heap do jogo corrompida (escrita da GPU sobre memória reaproveitada)",
                           "a game heap's free list was corrupted (a GPU write over reused memory)");
        else if (image && offset==0xa5d064)
            meaning=SOTC_T("o jogo não achou um arquivo dele ao iniciar (abra de novo)",
                           "the game did not find one of its files at start (start it again)");
        sotc_event("ERROR",SOTC_T("Queda em %s%s%s (código 0x%08lx)","Crash at %s%s%s (code 0x%08lx)"),where,
                   meaning ? ": " : "",meaning ? meaning : "",record->ExceptionCode);
    }
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    fprintf(stderr,"  r8=%016llx r9=%016llx r10=%016llx r11=%016llx\n  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
            c->R8,c->R9,c->R10,c->R11,c->R12,c->R13,c->R14,c->R15);
    if (gpu_enabled) bbgpu_dump_guest_writes(info);
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        /* The frame's locals and saved registers (rbp-0x80..rbp), for the arguments. */
        uintptr_t locals[16];
        if (depth<8 && ReadProcessMemory(GetCurrentProcess(),(void *)(rbp-0x80),locals,sizeof(locals),&got) && got==sizeof(locals)) {
            fprintf(stderr,"     rbp-80:");
            for (int k=0;k<16;++k) fprintf(stderr," %llx",(unsigned long long)locals[k]);
            fprintf(stderr,"\n");
        }
        rbp=frame[0];
    }
    fflush(NULL);
    SYSTEMTIME now;
    GetLocalTime(&now);
    minidump_write_now(info,&now);
    fflush(NULL); /* the log and the minidump are complete before anything below */
    crash_memory_write_now(info,&now);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(),3);
    return EXCEPTION_CONTINUE_SEARCH;
}
/* sotc: with precise readbacks GPU-written pages are read-protected. A loader or GPU helper
 * thread (draw preparation, recording, copies) reading one must not request a readback: the
 * command processor serving it waits for those very threads. The page is opened for the one
 * faulting instruction (trap flag) and its protection restored on the single-step trap. Those
 * threads need the CPU-side bytes only; GPU results reach the guest through its own faults. */
static _Thread_local uintptr_t step_page;
static _Thread_local DWORD step_protect;
static int helper_read_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    if (record->ExceptionInformation[0]!=0 || step_page || runtime_thread_is_guest() ||
        bbgpu_is_gpu_side_thread() || bbgpu_readbacks_mode()!=2) return 0;
    const uintptr_t page=(uintptr_t)record->ExceptionInformation[1] & ~(uintptr_t)4095;
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery((void *)page,&m,sizeof(m)) || m.State!=MEM_COMMIT || m.Protect!=PAGE_NOACCESS) return 0;
    DWORD old;
    if (!VirtualProtect((void *)page,4096,PAGE_READONLY,&old)) return 0;
    step_page=page; step_protect=old;
    info->ContextRecord->EFlags|=0x100;
    return 1;
}
static int helper_single_step(EXCEPTION_POINTERS *info) {
    if (!step_page) return 0;
    MEMORY_BASIC_INFORMATION m;
    DWORD old;
    /* Only if nobody (the tracker) changed the page meanwhile. Read-only does not prove that: it is
     * also what the tracker leaves when a readback lifts the read protection of a page it still
     * watches for writes. Restoring no-access then left a page no tracker change would ever touch
     * again, and whoever read it next faulted forever (HandleGuestFault repairs that now). */
    if (VirtualQuery((void *)step_page,&m,sizeof(m)) && m.Protect==PAGE_READONLY) {
        if (step_protect!=PAGE_NOACCESS || bbgpu_page_read_watched(step_page))
            VirtualProtect((void *)step_page,4096,step_protect,&old);
        else {
            static LONG logged;
            if (InterlockedIncrement(&logged)<=32) fprintf(stderr,"SOTC helper read: the tracker lifted %p during the step, kept\n",(void *)step_page);
        }
    }
    step_page=0;
    info->ContextRecord->EFlags&=~(DWORD)0x100;
    return 1;
}
/* sotc: the BPE heap of Shadow of the Colossus (EU 1.01 / US 1.00, the same eboot). GPU writes
 * of dispatches on stale descriptors land in freed heap blocks and readbacks then overwrite the
 * allocator's metadata (access violations in eboot+0x48xxx/0x49xxx). The GPU side keeps that
 * metadata (video_core/buffer_cache/bpe_heap_guard.cpp, from Pink-shadPS4) but needs the heap
 * object: a breakpoint on the heap's free function (eboot+0x495e0) records its first argument for
 * the first calls, then is removed. SOTC_HEAP_GUARD=0 leaves it off. */
#define HEAP_FREE_OFFSET 0x495e0
const unsigned char *runtime_memory_backing_pointer(uintptr_t address);
const unsigned char *runtime_memory_backing_view(uint64_t *size);
#define HEAP_HOOK_CALLS 2000
static unsigned char heap_hook_original;
static volatile LONG heap_hook_calls, heap_hook_done;
static _Thread_local int heap_hook_rearm;
static struct { uintptr_t heap; LONG count; } heap_seen[8];
static volatile uintptr_t heap_chosen;
static void heap_hook_write(unsigned char value) {
    DWORD old;
    unsigned char *at=image+HEAP_FREE_OFFSET;
    if (VirtualProtect(at,1,PAGE_EXECUTE_READWRITE,&old)) { *at=value; VirtualProtect(at,1,old,&old); FlushInstructionCache(GetCurrentProcess(),at,1); }
}
static void install_heap_hook(void) {
    static const unsigned char expected[8]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56};
    const char *v=getenv("SOTC_HEAP_GUARD");
    if ((v && v[0]=='0') || memcmp(image+HEAP_FREE_OFFSET,expected,sizeof(expected))) return;
    heap_hook_original=image[HEAP_FREE_OFFSET];
    image[HEAP_FREE_OFFSET]=0xCC; /* the image is still writable here */
}
static void choose_heap(void) {
    uintptr_t best=0; LONG best_count=0;
    for (int i=0;i<8;++i) {
        uint64_t size=0;
        const unsigned char *backing=heap_seen[i].heap ? runtime_memory_backing_pointer(heap_seen[i].heap+0x30) : NULL;
        if (backing) memcpy(&size,backing,8);
        else if (heap_seen[i].heap-(uintptr_t)image<0x20000000) memcpy(&size,(const void *)(heap_seen[i].heap+0x30),8); /* a global of the eboot */
        if (heap_seen[i].heap && size>=0x1000000 && size<0x100000000ull && heap_seen[i].count>best_count) {
            best=heap_seen[i].heap; best_count=heap_seen[i].count;
        }
    }
    heap_chosen=best;
    fprintf(stderr,"Runtime: BPE heap guard on heap %p (%ld of %d frees)\n",(void *)best,best_count,HEAP_HOOK_CALLS);
    for (int i=0;i<8 && heap_seen[i].heap;++i) {
        uint64_t words[0x10]={0};
        const unsigned char *backing=runtime_memory_backing_pointer(heap_seen[i].heap);
        if (backing) memcpy(words,backing,sizeof(words));
        else if (heap_seen[i].heap-(uintptr_t)image<0x20000000) memcpy(words,(const void *)heap_seen[i].heap,sizeof(words));
        fprintf(stderr,"  heap %p: %ld frees; +0x28 %#llx +0x30 %#llx +0x38 %#llx +0x40 %#llx\n",(void *)heap_seen[i].heap,
                heap_seen[i].count,(unsigned long long)words[5],(unsigned long long)words[6],(unsigned long long)words[7],
                (unsigned long long)words[8]);
    }
}
uintptr_t runtime_sotc_heap(void) { return heap_chosen; }
/* sotc (#146): the engine's heap table (heap id -> heap object, eboot EU 1.01 / US 1.00). The world's own
 * heaps (created when a world loads, e.g. the last colossus' area) include more heaps of the
 * guarded heap's class; the GPU side guards those too. 0 until the guarded heap is chosen. */
#define HEAP_TABLE_OFFSET 0x2dfaab0
uintptr_t runtime_sotc_heap_table(void) { return heap_chosen ? (uintptr_t)(image+HEAP_TABLE_OFFSET) : 0; }
static int heap_hook_trap(EXCEPTION_POINTERS *info) {
    CONTEXT *c=info->ContextRecord;
    if (info->ExceptionRecord->ExceptionCode==EXCEPTION_SINGLE_STEP) {
        if (!heap_hook_rearm) return 0;
        heap_hook_rearm=0;
        if (!heap_hook_done) heap_hook_write(0xCC);
        c->EFlags&=~(DWORD)0x100;
        return 1;
    }
    if (!image || c->Rip!=(DWORD64)(uintptr_t)(image+HEAP_FREE_OFFSET)) return 0;
    if (image[HEAP_FREE_OFFSET]!=0xCC) return 1; /* another thread restored it: just run it */
    const uintptr_t heap=(uintptr_t)c->Rdi;
    for (int i=0;i<8;++i) {
        if (heap_seen[i].heap==heap) { InterlockedIncrement(&heap_seen[i].count); break; }
        if (!heap_seen[i].heap && !InterlockedCompareExchangePointer((void *volatile *)&heap_seen[i].heap,(void *)heap,NULL)) {
            InterlockedIncrement(&heap_seen[i].count); break;
        }
    }
    heap_hook_write(heap_hook_original);
    if (InterlockedIncrement(&heap_hook_calls)>=HEAP_HOOK_CALLS) {
        if (!InterlockedExchange(&heap_hook_done,1)) choose_heap();
    } else {
        heap_hook_rearm=1;
        c->EFlags|=0x100; /* put the breakpoint back after this instruction */
    }
    return 1;
}
/* sotc: SOTC_POOL_LOCK_CHECK=1 (diagnostic, T38): the game's 64 KiB page pool (textures and the
 * world's heaps) hands out pages still under live textures after loads, and its heaps break in the
 * same moments. Its allocator (eboot+0x19e00) runs under a spinlock (eboot+0x2dfc8a0, cmpxchg -1,
 * freed by xchg), but eboot+0x19660, which it calls, is also called from the free path
 * (eboot+0x18aa0) with no lock taken nearby. A breakpoint on 0x19660 counts the calls made while
 * that spinlock is free, by caller and thread: calls from two threads outside the lock would race
 * on the pool's bitmap and free-page tally (the drift POOL_FIX works around). */
#define POOL_FN_OFFSET 0x19660
#define POOL_LOCK_OFFSET 0x2dfc8a0
static unsigned char pool_hook_original;
static volatile LONG pool_hook_on, pool_calls, pool_unlocked;
static _Thread_local int pool_hook_rearm;
static struct { uintptr_t ret; volatile LONG count; } pool_callers[16];
static struct { DWORD tid; volatile LONG count; } pool_threads[16];
static void pool_hook_write(unsigned char value) {
    DWORD old;
    unsigned char *at=image+POOL_FN_OFFSET;
    if (VirtualProtect(at,1,PAGE_EXECUTE_READWRITE,&old)) { *at=value; VirtualProtect(at,1,old,&old); FlushInstructionCache(GetCurrentProcess(),at,1); }
}
static void install_pool_hook(void) {
    static const unsigned char expected[8]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48};
    const char *v=getenv("SOTC_POOL_LOCK_CHECK");
    if (!v || v[0]!='1' || memcmp(image+POOL_FN_OFFSET,expected,sizeof(expected))) return;
    pool_hook_original=image[POOL_FN_OFFSET];
    image[POOL_FN_OFFSET]=0xCC; /* the image is still writable here */
    pool_hook_on=1;
    fprintf(stderr,"Runtime: page pool lock check on (eboot+%#x)\n",POOL_FN_OFFSET);
}
static void pool_hook_report(void) {
    fprintf(stderr,"SOTC POOL LOCK: %ld calls, %ld with the pool lock free; by caller:",pool_calls,pool_unlocked);
    for (int i=0;i<16 && pool_callers[i].ret;++i)
        fprintf(stderr," eboot+%#llx %ld",(unsigned long long)(pool_callers[i].ret-(uintptr_t)image),pool_callers[i].count);
    fprintf(stderr,"; by thread:");
    for (int i=0;i<16 && pool_threads[i].tid;++i) fprintf(stderr," %lu %ld",pool_threads[i].tid,pool_threads[i].count);
    fprintf(stderr,"\n");
}
static int pool_hook_trap(EXCEPTION_POINTERS *info) {
    CONTEXT *c=info->ContextRecord;
    if (!pool_hook_on) return 0;
    if (info->ExceptionRecord->ExceptionCode==EXCEPTION_SINGLE_STEP) {
        if (!pool_hook_rearm) return 0;
        pool_hook_rearm=0;
        pool_hook_write(0xCC);
        c->EFlags&=~(DWORD)0x100;
        return 1;
    }
    if (!image || c->Rip!=(DWORD64)(uintptr_t)(image+POOL_FN_OFFSET)) return 0;
    if (image[POOL_FN_OFFSET]!=0xCC) return 1; /* another thread restored it: just run it */
    const LONG calls=InterlockedIncrement(&pool_calls);
    if (!*(volatile uint64_t *)(image+POOL_LOCK_OFFSET)) {
        InterlockedIncrement(&pool_unlocked);
        const uintptr_t ret=*(const uintptr_t *)(uintptr_t)c->Rsp;
        for (int i=0;i<16;++i) {
            if (pool_callers[i].ret==ret) { InterlockedIncrement(&pool_callers[i].count); break; }
            if (!pool_callers[i].ret && !InterlockedCompareExchangePointer((void *volatile *)&pool_callers[i].ret,(void *)ret,NULL)) {
                InterlockedIncrement(&pool_callers[i].count); break;
            }
        }
        const DWORD tid=GetCurrentThreadId();
        for (int i=0;i<16;++i) {
            if (pool_threads[i].tid==tid) { InterlockedIncrement(&pool_threads[i].count); break; }
            if (!pool_threads[i].tid && !InterlockedCompareExchange((volatile LONG *)&pool_threads[i].tid,(LONG)tid,0)) {
                InterlockedIncrement(&pool_threads[i].count); break;
            }
        }
    }
    if (calls<=4096 ? !(calls&(calls-1)) : !(calls%20000)) pool_hook_report();
    pool_hook_write(pool_hook_original);
    pool_hook_rearm=1;
    c->EFlags|=0x100; /* put the breakpoint back after this instruction */
    return 1;
}
/* sotc: SOTC_POOL_FREE_TRACE=1 (diagnostic, T38): every call of the page pool's release function
 * (eboot+0x1abf0: sets the free bits, raises the free tally; called by the allocator itself at
 * 0x1a173/0x1a2f0 and by eboot+0x1b0e0) is kept in a ring with its range, thread and the game's
 * frame-pointer call stack. When the GPU side sees a page of a texture still drawn handed out
 * again (SOTC_POOL_WATCH), it asks for the release that freed that page
 * (runtime_pool_release_dump): which part of the game decided to free it. */
#define POOL_RELEASE_OFFSET 0x1abf0
#define POOL_RING 16384
static unsigned char release_hook_original;
static volatile LONG release_hook_on, release_dumps;
static volatile LONG64 release_head;
static _Thread_local int release_hook_rearm;
static struct { uintptr_t addr; uint64_t size; DWORD tid; uintptr_t stack[10]; } release_ring[POOL_RING];
static void release_hook_write(unsigned char value) {
    DWORD old;
    unsigned char *at=image+POOL_RELEASE_OFFSET;
    if (VirtualProtect(at,1,PAGE_EXECUTE_READWRITE,&old)) { *at=value; VirtualProtect(at,1,old,&old); FlushInstructionCache(GetCurrentProcess(),at,1); }
}
static void install_release_hook(void) {
    static const unsigned char expected[8]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56};
    const char *v=getenv("SOTC_POOL_FREE_TRACE");
    if (!v || v[0]!='1' || memcmp(image+POOL_RELEASE_OFFSET,expected,sizeof(expected))) return;
    release_hook_original=image[POOL_RELEASE_OFFSET];
    image[POOL_RELEASE_OFFSET]=0xCC; /* the image is still writable here */
    release_hook_on=1;
    fprintf(stderr,"Runtime: page pool release trace on (eboot+%#x)\n",POOL_RELEASE_OFFSET);
}
/* sotc: SOTC_WRITE_TRACE=1 (diagnostic, T38): every write fault (the first CPU write to a page
 * the GPU watches, and with SOTC_ALIAS_SYNC=1 to its second address too) in a ring with its code
 * address and stack; runtime_write_fault_dump prints the ones inside a range when a live
 * texture's memory turned out to hold other content (texture_cache.cpp, SOTC_POOL_WATCH). */
#define WRITE_RING 65536
static struct { uintptr_t addr, also; DWORD tid; int guest; uint64_t when; uintptr_t stack[8]; } write_ring[WRITE_RING];
static volatile LONG64 write_head;
static int write_trace_on(void) {
    static int on=-1;
    if (on<0) { const char *v=getenv("SOTC_WRITE_TRACE"); on=v && v[0]=='1'; }
    return on;
}
static void write_trace_note(const CONTEXT *c, uintptr_t addr, uintptr_t also) {
    const LONG64 slot=InterlockedIncrement64(&write_head)-1;
    __typeof__(write_ring[0]) *e=&write_ring[slot%WRITE_RING];
    e->addr=addr; e->also=also; e->tid=GetCurrentThreadId(); e->guest=runtime_thread_is_guest();
    e->when=GetTickCount64();
    memset(e->stack,0,sizeof(e->stack));
    e->stack[0]=(uintptr_t)c->Rip;
    uintptr_t fp=(uintptr_t)c->Rbp;
    for (int i=1;i<8;++i) {
        if (fp<(uintptr_t)c->Rsp || fp>(uintptr_t)c->Rsp+0x40000 || (fp&7)) break;
        e->stack[i]=((const uintptr_t *)fp)[1];
        const uintptr_t next=((const uintptr_t *)fp)[0];
        if (next<=fp) break;
        fp=next;
    }
}
void runtime_write_fault_dump(uintptr_t start, uint64_t size) {
    if (!write_trace_on()) return;
    static LONG dumps;
    if (InterlockedIncrement(&dumps)>60) return;
    const LONG64 head=write_head, n=head<WRITE_RING ? head : WRITE_RING;
    const uint64_t now=GetTickCount64();
    int shown=0;
    for (LONG64 k=1; k<=n && shown<6; ++k) {
        const __typeof__(write_ring[0]) *e=&write_ring[(head-k)%WRITE_RING];
        const int in=(e->addr>=start && e->addr<start+size) || (e->also && e->also>=start && e->also<start+size);
        if (!in) continue;
        ++shown;
        fprintf(stderr,"SOTC WRITE into %#llx+%#llx: at %#llx (other address %#llx), thread %lu (%s), %llu ms ago:",
                (unsigned long long)start,(unsigned long long)size,(unsigned long long)e->addr,
                (unsigned long long)e->also,e->tid,e->guest ? "guest" : "host",
                (unsigned long long)(now-e->when));
        for (int i=0;i<8 && e->stack[i];++i) {
            const uintptr_t r=e->stack[i];
            if (image && r-(uintptr_t)image<0x10000000) fprintf(stderr," eboot+%#llx",(unsigned long long)(r-(uintptr_t)image));
            else fprintf(stderr," %#llx",(unsigned long long)r);
        }
        fprintf(stderr,"\n");
    }
    if (!shown) fprintf(stderr,"SOTC WRITE into %#llx+%#llx: no write fault there in the last %lld\n",
                        (unsigned long long)start,(unsigned long long)size,(long long)n);
}
static int release_hook_trap(EXCEPTION_POINTERS *info) {
    CONTEXT *c=info->ContextRecord;
    if (!release_hook_on) return 0;
    if (info->ExceptionRecord->ExceptionCode==EXCEPTION_SINGLE_STEP) {
        if (!release_hook_rearm) return 0;
        release_hook_rearm=0;
        release_hook_write(0xCC);
        c->EFlags&=~(DWORD)0x100;
        return 1;
    }
    if (!image || c->Rip!=(DWORD64)(uintptr_t)(image+POOL_RELEASE_OFFSET)) return 0;
    if (image[POOL_RELEASE_OFFSET]!=0xCC) return 1; /* another thread restored it: just run it */
    const LONG64 slot=InterlockedIncrement64(&release_head)-1;
    __typeof__(release_ring[0]) *e=&release_ring[slot%POOL_RING];
    e->addr=(uintptr_t)c->Rdx; e->size=(uint64_t)c->Rcx; e->tid=GetCurrentThreadId();
    if (slot<24)
        fprintf(stderr,"SOTC POOL RELEASE call %lld: rdi %#llx rsi %#llx rdx %#llx rcx %#llx r8 %#llx from eboot+%#llx\n",
                (long long)slot,(unsigned long long)c->Rdi,(unsigned long long)c->Rsi,(unsigned long long)c->Rdx,
                (unsigned long long)c->Rcx,(unsigned long long)c->R8,
                (unsigned long long)(*(const uintptr_t *)(uintptr_t)c->Rsp-(uintptr_t)image));
    { /* the bit index is (VirtualQuery offset of rdx - this base) >> 16 */
        uint64_t view=0; const unsigned char *base=runtime_memory_backing_view(&view), *at=runtime_memory_backing_pointer((uintptr_t)c->Rdx);
        /* SOTC_POOL_WATCH reads bit n as 0x1000300000 + n * 64 KiB: report releases off that map
         * (pages the game remapped elsewhere) */
        static LONG remapped;
        if (at && base && c->Rdi==0x1000000140 && (uint64_t)(at-base)!=(uint64_t)c->Rdx-0x1000200000 &&
            InterlockedIncrement(&remapped)<=40)
            fprintf(stderr,"SOTC POOL RELEASE off the map: rdx %#llx +%#llx is physical %#llx\n",
                    (unsigned long long)c->Rdx,(unsigned long long)c->Rcx,(unsigned long long)(at-base));
    }
    if (slot<24) {
        uint64_t view=0; const unsigned char *base=runtime_memory_backing_view(&view), *at=runtime_memory_backing_pointer((uintptr_t)c->Rdx);
        fprintf(stderr,"SOTC POOL RELEASE base %#llx, phys of rdx %#llx (rdx - 0x1000000000 = %#llx)\n",
                (unsigned long long)*(const uint64_t *)(image+0x2dfca70),(unsigned long long)(at && base ? at-base : 0),
                (unsigned long long)(c->Rdx-0x1000000000));
    }
    memset(e->stack,0,sizeof(e->stack));
    /* At the entry the return address is at rsp and rbp is the caller's frame: walk the chain
     * while it stays on this stack (guest stacks are committed; fibers' are 16-64 KiB). */
    e->stack[0]=*(const uintptr_t *)(uintptr_t)c->Rsp;
    uintptr_t fp=(uintptr_t)c->Rbp;
    for (int i=1;i<10;++i) {
        if (fp<(uintptr_t)c->Rsp || fp>(uintptr_t)c->Rsp+0x40000 || (fp&7)) break;
        e->stack[i]=((const uintptr_t *)fp)[1];
        const uintptr_t next=((const uintptr_t *)fp)[0];
        if (next<=fp) break;
        fp=next;
    }
    { /* a page released while its bit already says free: a double free (or a release through a
       * mapping that no longer holds the pages the game thinks) */
        static LONG doubles, pages_double; static LONG64 pages_released;
        const uint64_t pbase=*(const uint64_t *)(image+0x2dfca70);
        const uint64_t *bits=*(const uint64_t *const *)(uintptr_t)(c->Rdi+0x50);
        const uint64_t words=*(const uint64_t *)(uintptr_t)(c->Rdi+0x58);
        uint64_t view=0; const unsigned char *backing=runtime_memory_backing_view(&view);
        unsigned already=0, total=0; uint64_t first_phys=0; uintptr_t first_at=0; LONG64 first_prev=-1; uintptr_t first_prev_at=0;
        /* per pool page: the release that last freed it (ring slot + 1, and the address used) */
        static struct { LONG64 slot; uintptr_t at; } *last_free; static uint64_t last_free_pages;
        if (!last_free && words) { last_free_pages=words*64; last_free=calloc(last_free_pages,sizeof(*last_free)); }
        for (uintptr_t at=(uintptr_t)c->Rdx; bits && backing && at<(uintptr_t)c->Rdx+(uintptr_t)c->Rcx; at+=0x10000, ++total) {
            const unsigned char *p=runtime_memory_backing_pointer(at);
            if (!p) continue;
            const uint64_t phys=(uint64_t)(p-backing), bit=(phys-pbase)>>16;
            if (phys<pbase || bit/64>=words) continue;
            if (bits[bit/64]>>(bit%64)&1) {
                if (!already) {
                    first_phys=phys; first_at=at;
                    if (last_free && bit<last_free_pages) { first_prev=last_free[bit].slot-1; first_prev_at=last_free[bit].at; }
                }
                ++already;
            }
            if (last_free && bit<last_free_pages) { last_free[bit].slot=slot+1; last_free[bit].at=at; }
        }
        InterlockedAdd64(&pages_released,total);
        if (already) {
            InterlockedAdd(&pages_double,(LONG)already);
            if (InterlockedIncrement(&doubles)<=40) {
                fprintf(stderr,"SOTC POOL DOUBLE FREE: pool %#llx range %#llx+%#llx: %u of %u pages already free (first physical %#llx); %ld pages so far of %lld released; stack:",
                        (unsigned long long)c->Rdi,(unsigned long long)c->Rdx,(unsigned long long)c->Rcx,already,total,
                        (unsigned long long)first_phys,(long)pages_double,(long long)pages_released);
                for (int i=0;i<10 && e->stack[i];++i) {
                    const uintptr_t r=e->stack[i];
                    if (r-(uintptr_t)image<0x10000000) fprintf(stderr," eboot+%#llx",(unsigned long long)(r-(uintptr_t)image));
                    else fprintf(stderr," %#llx",(unsigned long long)r);
                }
                fprintf(stderr,"\n");
                if (first_prev>=0 && slot-first_prev<POOL_RING) {
                    const __typeof__(release_ring[0]) *p=&release_ring[first_prev%POOL_RING];
                    fprintf(stderr,"SOTC POOL DOUBLE FREE: page at %#llx was freed before through %#llx (range %#llx+%#llx, thread %lu, %lld releases ago); stack:",
                            (unsigned long long)first_at,(unsigned long long)first_prev_at,(unsigned long long)p->addr,(unsigned long long)p->size,
                            p->tid,(long long)(slot-first_prev));
                    for (int i=0;i<10 && p->stack[i];++i) {
                        const uintptr_t r=p->stack[i];
                        if (r-(uintptr_t)image<0x10000000) fprintf(stderr," eboot+%#llx",(unsigned long long)(r-(uintptr_t)image));
                        else fprintf(stderr," %#llx",(unsigned long long)r);
                    }
                    fprintf(stderr,"\n");
                } else fprintf(stderr,"SOTC POOL DOUBLE FREE: page at %#llx: earlier release not seen (slot %lld)\n",
                               (unsigned long long)first_at,(long long)first_prev);
            }
        }
    }
    release_hook_write(release_hook_original);
    release_hook_rearm=1;
    c->EFlags|=0x100; /* put the breakpoint back after this instruction */
    return 1;
}
/* The latest release that freed the 64 KiB page at page_addr, with its call stack (stderr). */
void runtime_pool_release_dump(uintptr_t page_addr, uintptr_t image_addr) {
    if (!release_hook_on || InterlockedIncrement(&release_dumps)>120) return;
    const LONG64 head=release_head;
    for (LONG64 i=head-1;i>=0 && i>head-POOL_RING;--i) {
        const __typeof__(release_ring[0]) *e=&release_ring[i%POOL_RING];
        /* rdx: the range's address, rcx: its size in bytes (the allocator passes a 1 MiB-rounded
         * byte count, eboot+0x1a2c0) */
        if (page_addr<e->addr || page_addr>=e->addr+e->size) continue;
        fprintf(stderr,"SOTC POOL RELEASE of page %#llx (image %#llx): range %#llx+%#llx by thread %lu, %lld releases ago; stack:",
                (unsigned long long)page_addr,(unsigned long long)image_addr,(unsigned long long)e->addr,
                (unsigned long long)e->size,e->tid,(long long)(head-1-i));
        for (int k=0;k<10 && e->stack[k];++k) {
            const uintptr_t r=e->stack[k];
            if (r-(uintptr_t)image<0x10000000) fprintf(stderr," eboot+%#llx",(unsigned long long)(r-(uintptr_t)image));
            else fprintf(stderr," %#llx",(unsigned long long)r);
        }
        fprintf(stderr,"\n");
        return;
    }
    fprintf(stderr,"SOTC POOL RELEASE of page %#llx (image %#llx): not in the last %d releases\n",
            (unsigned long long)page_addr,(unsigned long long)image_addr,POOL_RING);
}
static LONG vectored_fault_impl(EXCEPTION_POINTERS *info);
/* sotc (from the shadPS4 SotC fork, signals.cpp): Shadow of the Colossus runs its jobs on fibers
 * with 16-64 KiB stacks packed back to back without guard pages. The exception handler runs on
 * whatever stack faulted, and the GPU page-tracking path needs far more: it overflowed into the
 * neighbouring stack or the process died without any report. A fault on a stack that is not the
 * thread's own runs the handler on a per-thread 512 KiB stack; the TEB bounds point at it
 * meanwhile so stack probes and nested faults see a consistent stack. */
LONG call_on_stack(EXCEPTION_POINTERS *info, LONG (*fn)(EXCEPTION_POINTERS *), void *top);
__asm__(".text\n.p2align 4\n.globl call_on_stack\ncall_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n mov %r8,%rsp\n sub $32,%rsp\n call *%rdx\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#define ALT_STACK_SIZE (512u * 1024u)
static _Thread_local unsigned char *alt_stack;
/* BB_FAULT_RING=<file>: every exception is recorded in a file-backed ring so the last ones
 * survive a process the kernel kills without dispatching (diagnostics). */
struct fault_entry { uint64_t tick, tid, code, addr, rip, rsp, region, below, outcome; }; /* region/below: TEB stack limit/base; outcome: handler path << 8 | 1 if execution continued */
static struct fault_entry *fault_ring;
static volatile LONG fault_ring_next;
static void fault_ring_open(const char *path) {
    HANDLE file=CreateFileA(path,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_ALWAYS,0,NULL);
    if (file==INVALID_HANDLE_VALUE) return;
    HANDLE map=CreateFileMappingA(file,NULL,PAGE_READWRITE,0,8192*sizeof(struct fault_entry),NULL);
    if (map) fault_ring=MapViewOfFile(map,FILE_MAP_WRITE,0,0,0);
}
static struct fault_entry *fault_ring_add(const EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    struct fault_entry *e=&fault_ring[(InterlockedIncrement(&fault_ring_next)-1)&8191];
    const uintptr_t rsp=(uintptr_t)info->ContextRecord->Rsp;
    const NT_TIB *tib=(const NT_TIB *)NtCurrentTeb();
    e->tick=GetTickCount64(); e->tid=GetCurrentThreadId(); e->code=record->ExceptionCode;
    e->addr=record->NumberParameters>=2 ? record->ExceptionInformation[1] : 0;
    e->rip=info->ContextRecord->Rip; e->rsp=rsp;
    e->region=(uintptr_t)tib->StackLimit; e->below=(uintptr_t)tib->StackBase; e->outcome=0;
    return e;
}
/* Which handler path resolved the current exception (fault ring diagnostics). */
static _Thread_local int fault_path;
/* sotc: faults raised while this thread is already handling one (nested in the handler). A
 * handler that keeps faulting recursed until its stack ran out, and the process died without a
 * report (once, 4 Nov, ride benchmark: a call at the top of the GPU fault path on a spent stack).
 * The chain is logged at 12 levels and reported as a crash (fatal_exception: log, minidump) at 24;
 * legitimate nesting stays at 2 or 3. */
static _Thread_local int fault_depth;
static _Thread_local struct { uint64_t code, addr, rip; } fault_chain[12];
static LONG vectored_fault_body(EXCEPTION_POINTERS *info);
static LONG fatal_exception(EXCEPTION_POINTERS *info);
/* sotc: the same access fault resolved over and over on one thread: the handler says it fixed the
 * page and it did not, a freeze with one thread busy in the exception dispatcher (seen once in ~70
 * rides, draw thread, nothing in the log). Names the place at 4096 repeats and at each 16x after; changes nothing. */
void runtime_memory_describe(uintptr_t address, char *out, size_t capacity);
static _Thread_local uintptr_t fault_loop_addr, fault_loop_rip;
static _Thread_local unsigned long fault_loop_count;
static void fault_loop_note(EXCEPTION_POINTERS *info, LONG result) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    if (record->ExceptionCode!=EXCEPTION_ACCESS_VIOLATION || record->NumberParameters<2 || result!=EXCEPTION_CONTINUE_EXECUTION) return;
    const uintptr_t addr=(uintptr_t)record->ExceptionInformation[1], rip=(uintptr_t)info->ContextRecord->Rip;
    if (addr!=fault_loop_addr || rip!=fault_loop_rip) {
        fault_loop_addr=addr; fault_loop_rip=rip; fault_loop_count=0;
        return;
    }
    const unsigned long count=++fault_loop_count;
    if (count<4096 || (count & (count-1))) return;
    if ((count & 0x11111111UL)==0) return; /* powers of 16 only */
    char state[160]="";
    runtime_memory_describe(addr,state,sizeof(state));
    MEMORY_BASIC_INFORMATION m={0};
    VirtualQuery((void *)addr,&m,sizeof(m));
    fprintf(stderr,"SOTC FAULT LOOP: %lu times %s at %p, rip %#llx (exe+%#llx, image+%#llx), thread %lu, path %d, host protect %#lx; %s\n",
            count,record->ExceptionInformation[0]==1 ? "write" : "read",(void *)addr,(unsigned long long)rip,
            (unsigned long long)(rip-(uintptr_t)GetModuleHandleA(NULL)),(unsigned long long)(rip-(uintptr_t)image),
            GetCurrentThreadId(),fault_path,(unsigned long)m.Protect,state);
    fflush(stderr);
}
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    if (fault_depth<12) {
        fault_chain[fault_depth].code=record->ExceptionCode;
        fault_chain[fault_depth].addr=record->NumberParameters>=2 ? record->ExceptionInformation[1] : 0;
        fault_chain[fault_depth].rip=info->ContextRecord->Rip;
    }
    if (fault_depth==12 || fault_depth==24) {
        fprintf(stderr,"SOTC NESTED FAULTS: %d levels in the exception handler (thread %lu), first ones:\n",fault_depth,GetCurrentThreadId());
        for (int i=0;i<12;++i)
            fprintf(stderr,"  #%d code %#llx addr %#llx rip %#llx (image+%#llx)\n",i,(unsigned long long)fault_chain[i].code,
                    (unsigned long long)fault_chain[i].addr,(unsigned long long)fault_chain[i].rip,
                    (unsigned long long)(fault_chain[i].rip-(uintptr_t)GetModuleHandleA(NULL)));
        fflush(stderr);
        if (fault_depth==24) return fatal_exception(info);
    }
    ++fault_depth;
    const LONG result=vectored_fault_body(info);
    --fault_depth;
    fault_loop_note(info,result);
    return result;
}
extern _Thread_local uintptr_t bb_fiber_stack_lo, bb_fiber_stack_hi; /* runtime_fiber.c */
static LONG vectored_fault_body(EXCEPTION_POINTERS *info) {
    NT_TIB *tib=(NT_TIB *)NtCurrentTeb();
    const uintptr_t sp=(uintptr_t)__builtin_frame_address(0);
    struct fault_entry *entry=fault_ring ? fault_ring_add(info) : NULL;
    fault_path=0;
    /* sotc: a fiber stack has the TEB limits now (runtime_fiber.c, issue #322) but stays too
     * small for this handler: it moves to its own stack there as before. */
    const int on_fiber=sp>=bb_fiber_stack_lo && sp<bb_fiber_stack_hi;
    if (!on_fiber && sp>=(uintptr_t)tib->StackLimit && sp<(uintptr_t)tib->StackBase) {
        const LONG own=vectored_fault_impl(info);
        if (entry) entry->outcome=((uint64_t)fault_path<<8)|(own==EXCEPTION_CONTINUE_EXECUTION);
        return own;
    }
    if (!alt_stack) alt_stack=VirtualAlloc(NULL,ALT_STACK_SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!alt_stack) return vectored_fault_impl(info);
    void *const base=tib->StackBase, *const limit=tib->StackLimit;
    tib->StackBase=alt_stack+ALT_STACK_SIZE;
    tib->StackLimit=alt_stack;
    const LONG result=call_on_stack(info,vectored_fault_impl,alt_stack+ALT_STACK_SIZE);
    tib->StackBase=base;
    tib->StackLimit=limit;
    if (entry) entry->outcome=((uint64_t)fault_path<<8)|(result==EXCEPTION_CONTINUE_EXECUTION)|0x10000;
    return result;
}
/* sotc: SOTC_COPY_GUEST_VIEW (gpu/shim/bbgpu.cpp GuardedGuestCopy; HiddenUserHere, upstream PR
 * #339). A host thread copying guest memory through the guest's own addresses arms this guard; a
 * fault inside [lo, hi) (a page the GPU tracking read-protected, or one the guest unmapped)
 * resumes at the copy's recovery point before any other handler runs, and the copy falls back to
 * the backing view. Page tracking must not see that fault: its readback could wait for the
 * command processor, which may be waiting for this thread. Single shot: the handler clears buf. */
__thread uintptr_t bb_copy_guard_lo, bb_copy_guard_hi;
__thread unsigned long long *bb_copy_guard_buf;
static LONG vectored_fault_impl(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if ((code==EXCEPTION_BREAKPOINT || code==EXCEPTION_SINGLE_STEP) && heap_hook_trap(info)) { fault_path=1; return EXCEPTION_CONTINUE_EXECUTION; }
    if ((code==EXCEPTION_BREAKPOINT || code==EXCEPTION_SINGLE_STEP) && pool_hook_trap(info)) { fault_path=1; return EXCEPTION_CONTINUE_EXECUTION; }
    if ((code==EXCEPTION_BREAKPOINT || code==EXCEPTION_SINGLE_STEP) && release_hook_trap(info)) { fault_path=1; return EXCEPTION_CONTINUE_EXECUTION; }
    if (code==EXCEPTION_SINGLE_STEP && helper_single_step(info)) { fault_path=2; return EXCEPTION_CONTINUE_EXECUTION; }
    if (code==EXCEPTION_ACCESS_VIOLATION && image) {
        CONTEXT *c=info->ContextRecord;
        const uintptr_t resume=null_object_resume((uintptr_t)c->Rip-(uintptr_t)image,c->Rax,c->Rcx,c->Rsi,c->R12,c->R14);
        if (resume) {
            c->Rip=(DWORD64)(uintptr_t)(image+resume);
            fault_path=3;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2 && bb_copy_guard_buf &&
        (uintptr_t)record->ExceptionInformation[1]>=bb_copy_guard_lo &&
        (uintptr_t)record->ExceptionInformation[1]<bb_copy_guard_hi) {
        unsigned long long *buffer=bb_copy_guard_buf;
        bb_copy_guard_buf=NULL;
        CONTEXT *c=info->ContextRecord;
        c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
        c->Rcx=(DWORD64)(uintptr_t)buffer;
        c->Rdx=1;
        c->Rip=(DWORD64)(uintptr_t)bb_longjmp;
        fault_path=13;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2 && gpu_enabled && helper_read_fault(info)) {
        fault_path=3;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* sotc: T38: a write to a page mapped at two addresses (runtime_memory.c, SOTC_ALIAS_SYNC)
         * goes to the GPU's trackers at both, which may each watch theirs; then the page is
         * writable here, which is what both believe after a write. */
        if (gpu_enabled && record->ExceptionInformation[0]==1) {
            const uintptr_t at=(uintptr_t)record->ExceptionInformation[1], other=runtime_memory_alias_of(at);
            if (write_trace_on()) write_trace_note(info->ContextRecord,at,other);
            if (other) {
                const int here=bbgpu_handle_fault(info,(void *)at), there=bbgpu_handle_fault(info,(void *)other);
                if (runtime_memory_alias_release(at)) {
                    static LONG logged;
                    if (InterlockedIncrement(&logged)<=30)
                        fprintf(stderr,"SOTC ALIAS write at %p (also %p): trackers here %d there %d, rip %#llx, guest %d\n",
                                (void *)at,(void *)other,here,there,
                                (unsigned long long)(info->ContextRecord->Rip-(image ? (uintptr_t)image : 0)),runtime_thread_is_guest());
                    fault_path=5;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
                if (here) { fault_path=4; return EXCEPTION_CONTINUE_EXECUTION; }
            }
        }
        /* GPU page tracking (write-protected guest pages) is resolved first. */
        if (gpu_enabled && bbgpu_handle_fault(info,(void *)record->ExceptionInformation[1])) { fault_path=4; return EXCEPTION_CONTINUE_EXECUTION; }
        fault_path=10; /* page tracking declined */
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in bb_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)bb_longjmp;
            fault_path=5;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    /* sotc: an SSE4a site the load-time patchers could not rewrite is interpreted. */
    if (code==EXCEPTION_ILLEGAL_INSTRUCTION && image && sotc_handle_illegal(info)) { fault_path=6; return EXCEPTION_CONTINUE_EXECUTION; }
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        if (ours) { fault_path=7; return fatal_exception(info); }
        fault_path=fault_path ? fault_path : 9; /* not ours: passed on */
    }
    /* BB_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info); }
/* Guest code reads its TCB with `mov rax, gs:[0]` (link_*.py rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    static const unsigned char load[]={0x65,0x48,0x8b,0x04,0x25,0,0,0,0};
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1) || segments[s].size<sizeof(load)) continue;
        unsigned char *at=image+segments[s].address, *end=at+segments[s].size-sizeof(load);
        for (; at<=end; ++at)
            if (at[0]==0x65 && !memcmp(at,load,sizeof(load))) { memcpy(at+5,&displacement,4); ++patched; at+=sizeof(load)-1; }
    }
    return patched;
}
#endif
#ifndef _WIN32
/* sotc: SOTC_PIN on Linux, the same placement as the Windows thread_placement above (#464):
 * draw / command processor / recorder each get the lowest logical CPU of physical cores 1, 2, 3,
 * the rest of those cores stays empty and every other thread of the process keeps the remaining
 * CPUs, only while the game shows 25 frames a second or more. Topology from sysfs, threads from
 * /proc/self/task; Linux keeps 15 characters of a thread name ("shadPS4:GpuDraw",
 * "shadPS4:GpuComm...", "shadPS4:GpuReco..."). Thread priorities (SOTC_PIN_PRIO) are not changed:
 * raising them needs privileges a game does not have. */
typedef struct { cpu_set_t cpus; int first; } PinCore;
static int pin_core_order(const void *a, const void *b) {
    return ((const PinCore *)a)->first-((const PinCore *)b)->first;
}
static int pin_parse_list(const char *text, cpu_set_t *set) {
    CPU_ZERO(set);
    int count=0;
    for (const char *p=text; *p && *p!='\n';) {
        char *end; long lo=strtol(p,&end,10), hi=lo;
        if (end==p) break;
        if (*end=='-') { p=end+1; hi=strtol(p,&end,10); }
        for (long c=lo; c<=hi && c<CPU_SETSIZE; ++c) { CPU_SET((int)c,set); ++count; }
        p=*end==',' ? end+1 : end;
    }
    return count;
}
static void *thread_placement(void *unused) {
    (void)unused;
    const char *mode=getenv("SOTC_PIN");
    if (mode && mode[0]=='0') return NULL;
    cpu_set_t process_mask;
    if (sched_getaffinity(0,sizeof(process_mask),&process_mask)) return NULL;
    static PinCore cores[256];
    int core_count=0, smt=1;
    cpu_set_t seen; CPU_ZERO(&seen);
    for (int cpu=0; cpu<CPU_SETSIZE && core_count<256; ++cpu) {
        if (!CPU_ISSET(cpu,&process_mask) || CPU_ISSET(cpu,&seen)) continue;
        char path[96], text[256];
        snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list",cpu);
        FILE *f=fopen(path,"r");
        if (!f) return NULL;
        const int ok=fgets(text,sizeof(text),f)!=NULL;
        fclose(f);
        if (!ok) return NULL;
        PinCore *core=&cores[core_count];
        const int threads=pin_parse_list(text,&core->cpus);
        if (threads<1) return NULL;
        if (threads<2) smt=0;
        CPU_AND(&core->cpus,&core->cpus,&process_mask);
        CPU_OR(&seen,&seen,&core->cpus);
        core->first=cpu;
        ++core_count;
    }
    qsort(cores,core_count,sizeof(cores[0]),pin_core_order);
    const int forced=mode && mode[0]=='1';
    if (core_count<4 || (!forced && (!smt || core_count<6))) return NULL;
    cpu_set_t pinned[3], others=process_mask;
    for (int i=0;i<3;++i) {
        CPU_ZERO(&pinned[i]);
        CPU_SET(cores[i+1].first,&pinned[i]);
        for (int c=0;c<CPU_SETSIZE;++c) if (CPU_ISSET(c,&cores[i+1].cpus)) CPU_CLR(c,&others);
    }
    if (!CPU_COUNT(&others)) return NULL;
    static const char *wanted[3]={"GpuDraw","GpuComm","GpuReco"};
    const pid_t self=(pid_t)syscall(SYS_gettid);
    int told=0, placed_mode=-1;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    uint64_t flips_before=bbgpu_flip_count();
    double time_before=(double)now.tv_sec*1000.0+(double)now.tv_nsec/1e6;
    for (;;) {
        sleep(told ? 1 : 2);
        const uint64_t flips_now=bbgpu_flip_count();
        clock_gettime(CLOCK_MONOTONIC,&now);
        const double time_now=(double)now.tv_sec*1000.0+(double)now.tv_nsec/1e6;
        const double elapsed=time_now>time_before ? time_now-time_before : 1.0;
        const double fps=(double)(flips_now-flips_before)*1000.0/elapsed;
        flips_before=flips_now; time_before=time_now;
        const int playing=fps>=25.0;
        if (playing==placed_mode && playing==0) continue; /* already released */
        placed_mode=playing;
        DIR *tasks=opendir("/proc/self/task");
        if (!tasks) continue;
        int placed=0;
        for (struct dirent *e; (e=readdir(tasks));) {
            const pid_t tid=(pid_t)atoi(e->d_name);
            if (tid<=0 || tid==self) continue;
            const cpu_set_t *mask=playing ? &others : &process_mask;
            char path[64], name[32]={0};
            snprintf(path,sizeof(path),"/proc/self/task/%d/comm",(int)tid);
            FILE *f=fopen(path,"r");
            if (f) { if (!fgets(name,sizeof(name),f)) name[0]=0; fclose(f); }
            for (int i=0;i<3;++i) if (strstr(name,wanted[i])) {
                if (playing) mask=&pinned[i];
                ++placed;
            }
            sched_setaffinity(tid,sizeof(*mask),mask); /* a thread that just ended: ESRCH, ignored */
        }
        closedir(tasks);
        if (!told && playing && placed==3) {
            told=1;
            int first_other=-1;
            for (int c=0;c<CPU_SETSIZE;++c) if (CPU_ISSET(c,&others)) { first_other=c; break; }
            fprintf(stderr,"Runtime: thread placement: GPU draw / command processor / recorder on logical CPUs %d, %d, %d (own cores); the rest on %d CPUs from %d\n",
                    cores[1].first,cores[2].first,cores[3].first,CPU_COUNT(&others),first_other);
        }
    }
    return NULL;
}
#endif
#ifdef _WIN32
/* The engine times itself with inline rdtsc ((now - start) / frequency, unsigned). Some
 * systems do not keep the cores' TSCs in step (a Ryzen 9 5900X under Hyper-V: each core about
 * 1.4 ms behind the previous one, core 0 three seconds ahead), so a thread that changes core
 * sees time run backwards: timers wrap to hundreds of hours, a keyframe lookup indexes before
 * its array (fault at 0x28b133 on the title screen) or a wait never ends. There every rdtsc of
 * the eboot and sceKernelReadTsc read QPC instead. SOTC_TSC=qpc forces that, =native skips the
 * check. */
static void *tsc_clock;
static void choose_tsc(void) {
    const char *mode=getenv("SOTC_TSC");
    if (mode && !strcmp(mode,"native")) return;
    if (!mode || strcmp(mode,"qpc")) {
        unsigned core; double offset_us;
        int skew=compat_tsc_skew(&core,&offset_us);
        if (skew<0) { puts("Runtime: TSC check across cores failed; using the TSC"); return; }
        if (!skew) return;
        printf("Runtime: the CPU cores disagree on the TSC (core %u is %+.3f ms from core 0); "
               "the game's clock reads QPC instead (SOTC_TSC=native keeps the TSC)\n",core,offset_us/1000);
    } else puts("Runtime: SOTC_TSC=qpc: the game's clock reads QPC instead of the TSC");
    tsc_clock=(void *)compat_qpc_tsc;
    runtime_tsc_use_qpc();
}
#endif
/* sotc: SSE4a and red-zone patches of the eboot (gpu/sotc), described by scripts/sotc_cpu.py. */
#define SOTC_TRAMPOLINE_SIZE (UINT64_C(16) << 20)
/* The end of that area: the light probe lock's code (runtime_probe_lock.c), then the command line. */
#define SOTC_CMDLINE_ROOM 16384
#define SOTC_PROBE_LOCK_ROOM 4096
#ifndef _WIN32
/* sotc (Linux): counterparts of the Windows exception paths above.
 * The image below 2 GiB: Shadow of the Colossus packs pointers to its static data into 31 bits.
 * The range is claimed at the start of main, top down from 2 GiB so the non-PIE loader's brk
 * heap (growing up from just above 0x400000) keeps its room. */
#define EBOOT_MIN UINT64_C(0x10000000)
#define EBOOT_LIMIT UINT64_C(0x80000000)
#define EBOOT_RESERVATION (UINT64_C(256) << 20)
static void *eboot_reservation;
static void reserve_eboot_range(void) {
    for (uintptr_t at=EBOOT_LIMIT-EBOOT_RESERVATION; at>=EBOOT_MIN; at-=UINT64_C(16)<<20) {
        void *p=mmap((void *)at,EBOOT_RESERVATION,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED_NOREPLACE,-1,0);
        if (p!=MAP_FAILED) { eboot_reservation=p; return; }
    }
}
static void *allocate_image(size_t size) {
    if (!eboot_reservation) fail("no free 256 MiB range below 2 GiB for the eboot");
    if (size > EBOOT_RESERVATION) fail("the image does not fit the eboot reservation");
    if (mprotect(eboot_reservation,size,PROT_READ|PROT_WRITE)) fail("cannot commit the eboot range");
    printf("Image at %p (below 2 GiB, as the game's 31-bit pointers need)\n",eboot_reservation);
    return eboot_reservation;
}
/* BPE heap guard (see the Windows version): int3 on the heap's free function, single step to
 * put it back. On Linux int3 reports RIP after the breakpoint byte. */
#define HEAP_FREE_OFFSET 0x495e0
#define HEAP_HOOK_CALLS 2000
#define TRAP_FLAG 0x100
const unsigned char *runtime_memory_backing_pointer(uintptr_t address);
static unsigned char heap_hook_original;
static int heap_hook_calls, heap_hook_done, heap_hook_lock;
static __thread int heap_hook_rearm;
static struct { uintptr_t heap; int count; } heap_seen[8];
static volatile uintptr_t heap_chosen;
static void heap_hook_write(unsigned char value) {
    unsigned char *at=image+HEAP_FREE_OFFSET;
    void *page=(void *)((uintptr_t)at&~(uintptr_t)(page_size-1));
    while (__atomic_exchange_n(&heap_hook_lock,1,__ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    if (!mprotect(page,page_size,PROT_READ|PROT_WRITE|PROT_EXEC)) {
        __atomic_store_n(at,value,__ATOMIC_SEQ_CST);
        mprotect(page,page_size,PROT_READ|PROT_EXEC);
    }
    __atomic_store_n(&heap_hook_lock,0,__ATOMIC_RELEASE);
}
static void install_heap_hook(void) {
    static const unsigned char expected[8]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56};
    const char *v=getenv("SOTC_HEAP_GUARD");
    if ((v && v[0]=='0') || memcmp(image+HEAP_FREE_OFFSET,expected,sizeof(expected))) return;
    heap_hook_original=image[HEAP_FREE_OFFSET];
    image[HEAP_FREE_OFFSET]=0xCC; /* the image is still writable here */
}
static void choose_heap(void) {
    uintptr_t best=0; int best_count=0;
    for (int i=0;i<8;++i) {
        uint64_t size=0;
        const unsigned char *backing=heap_seen[i].heap ? runtime_memory_backing_pointer(heap_seen[i].heap+0x30) : NULL;
        if (backing) memcpy(&size,backing,8);
        else if (heap_seen[i].heap-(uintptr_t)image<0x20000000) memcpy(&size,(const void *)(heap_seen[i].heap+0x30),8);
        if (heap_seen[i].heap && size>=0x1000000 && size<0x100000000ull && heap_seen[i].count>best_count) {
            best=heap_seen[i].heap; best_count=heap_seen[i].count;
        }
    }
    heap_chosen=best;
    fprintf(stderr,"Runtime: BPE heap guard on heap %p (%d of %d frees)\n",(void *)best,best_count,HEAP_HOOK_CALLS);
}
uintptr_t runtime_sotc_heap(void) { return heap_chosen; }
/* The engine's heap table (#146, see the Windows version). */
#define HEAP_TABLE_OFFSET 0x2dfaab0
uintptr_t runtime_sotc_heap_table(void) { return heap_chosen ? (uintptr_t)(image+HEAP_TABLE_OFFSET) : 0; }
static int heap_hook_trap(ucontext_t *uc) {
    greg_t *g=uc->uc_mcontext.gregs;
    /* The single step comes first: after the restored push rbp (1 byte) RIP is the hook + 1,
     * exactly where an int3 would leave it. */
    if (heap_hook_rearm) {
        heap_hook_rearm=0;
        if (!__atomic_load_n(&heap_hook_done,__ATOMIC_ACQUIRE)) heap_hook_write(0xCC);
        g[REG_EFL]&=~(greg_t)TRAP_FLAG;
        return 1;
    }
    if (image && (uintptr_t)g[REG_RIP]-1==(uintptr_t)(image+HEAP_FREE_OFFSET)) {
        g[REG_RIP]-=1;
        if (image[HEAP_FREE_OFFSET]!=0xCC) return 1; /* another thread restored it: just run it */
        const uintptr_t heap=(uintptr_t)g[REG_RDI];
        for (int i=0;i<8;++i) {
            if (__atomic_load_n(&heap_seen[i].heap,__ATOMIC_ACQUIRE)==heap) { __atomic_add_fetch(&heap_seen[i].count,1,__ATOMIC_RELAXED); break; }
            uintptr_t empty=0;
            if (__atomic_compare_exchange_n(&heap_seen[i].heap,&empty,heap,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
                __atomic_add_fetch(&heap_seen[i].count,1,__ATOMIC_RELAXED); break;
            }
        }
        heap_hook_write(heap_hook_original);
        if (__atomic_add_fetch(&heap_hook_calls,1,__ATOMIC_ACQ_REL)>=HEAP_HOOK_CALLS) {
            if (!__atomic_exchange_n(&heap_hook_done,1,__ATOMIC_ACQ_REL)) choose_heap();
        } else {
            heap_hook_rearm=1;
            g[REG_EFL]|=TRAP_FLAG; /* put the breakpoint back after this instruction */
        }
        return 1;
    }
    return 0;
}
/* Helper threads reading a page the tracker read-protected (precise readbacks): the page is
 * opened for the one faulting instruction, as on Windows, and the tracker's own protection is
 * put back on the single-step trap (the page manager decides it under its page lock). */
static __thread uintptr_t step_page;
static int helper_read_fault(siginfo_t *info, ucontext_t *uc) {
    if ((uc->uc_mcontext.gregs[REG_ERR]&2) || info->si_code!=SEGV_ACCERR || step_page ||
        runtime_thread_is_guest() || bbgpu_is_gpu_side_thread() || bbgpu_readbacks_mode()!=2) return 0;
    const uintptr_t page=(uintptr_t)info->si_addr&~(uintptr_t)4095;
    if (!bbgpu_page_read_tracked(page) || mprotect((void *)page,4096,PROT_READ)) return 0;
    step_page=page;
    uc->uc_mcontext.gregs[REG_EFL]|=TRAP_FLAG;
    return 1;
}
static int helper_single_step(ucontext_t *uc) {
    if (!step_page) return 0;
    const uintptr_t page=step_page;
    step_page=0;
    if (!bbgpu_page_restore(page)) mprotect((void *)page,4096,PROT_NONE);
    uc->uc_mcontext.gregs[REG_EFL]&=~(greg_t)TRAP_FLAG;
    return 1;
}
static void trap(int sig, siginfo_t *info, void *context) {
    (void)sig; (void)info;
    if (heap_hook_trap(context) || helper_single_step(context)) return;
    const char line[]="Unexpected SIGTRAP\n";
    { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
    _exit(128+SIGTRAP);
}
#endif
static void apply_sotc_cpu_patches(const char *path, const Segment *segments, uint64_t count, uint64_t size) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || (memcmp(magic,"SOTCCPU1",8) && memcmp(magic,"SOTCCPU2",8)))
        fail("bad --sotc-cpu file (run scripts/sotc_cpu.py)");
    uint64_t eh=read64(f), eh_size=read64(f), functions=read64(f), offsets[16];
    if (functions>16) fail("too many red-zone functions");
    for (uint64_t i=0;i<functions;++i) offsets[i]=read64(f);
    /* SOTCCPU2: the linked modules' function tables (BMI1/LZCNT/MOVBE patches of their code). */
    SotcCodeSegment tables[16]; uint64_t table_count=0;
    if (!memcmp(magic,"SOTCCPU2",8)) {
        table_count=read64(f);
        if (table_count>16) fail("too many module function tables");
        for (uint64_t i=0;i<table_count;++i) {
            tables[i].offset=read64(f); tables[i].size=read64(f);
            if (tables[i].offset>=size || tables[i].size>size-tables[i].offset) fail("module function table outside the image");
        }
    }
    fclose(f);
    uint64_t eboot_end=module_count ? modules[0].base : size;
    if (eh_size && (eh>=eboot_end || eh_size>eboot_end-eh)) fail("eh_frame_hdr outside the eboot");
    SotcCodeSegment code[32]; uint32_t n=0;
    for (uint64_t s=0;s<count && n<32;++s)
        if (segments[s].flags&1)
            code[n++]=(SotcCodeSegment){segments[s].address,segments[s].size};
    /* The last 20 KiB of the trampoline area are taken: see SOTC_PROBE_LOCK_ROOM. */
    SotcPatchRequest request={image,size,image+round_page(size),SOTC_TRAMPOLINE_SIZE-SOTC_CMDLINE_ROOM-SOTC_PROBE_LOCK_ROOM,eh,eh_size,
                              code,n,offsets,(uint32_t)functions,tables,(uint32_t)table_count,eboot_end,NULL};
#ifdef _WIN32
    request.tsc_clock=tsc_clock;
#endif
    SotcPatchResult result;
    if (sotc_patch_eboot(&request,&result)) fail("CPU patches: cannot decode the eboot function table");
    printf("CPU patches: SSE4a %s, BMI1/LZCNT/MOVBE %s, %" PRIu64 " functions, %" PRIu64 " short SSE4a/BMI relocated, "
           "red zone: %" PRIu64 " functions / %" PRIu64 " instructions\n",
           result.needs_sse4a ? "emulated" : "native", result.needs_bmi ? "emulated" : "native",
           result.function_starts, result.short_sse4a,
           result.red_zone_functions, result.red_zone_instructions);
    if (request.tsc_clock)
        printf("CPU patches: %" PRIu64 " rdtsc read QPC, %" PRIu64 " left on the TSC\n",
               result.rdtsc, result.rdtsc_unpatched);
}
/* sotc: extra engine command line (cvars such as +r_motionBlurEnable=0), described by
 * scripts/sotc_modes.py: SOTCCMD1, the image offset of the `lea rsi,[rip+x]` that loads the
 * string the game appends to its command line ("+VSyncWindow=10%"), then the new text. The text
 * is placed at the end of the trampoline area (loader memory right after the image, within the
 * lea's reach) instead of over strings of the game. */
static void apply_sotc_cmdline(const char *path, uint64_t size) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"SOTCCMD1",8)) fail("bad --sotc-cmdline file (run scripts/sotc_modes.py)");
    uint64_t lea=read64(f);
    char text[SOTC_CMDLINE_ROOM];
    size_t length=fread(text,1,sizeof(text)-1,f);
    fclose(f);
    text[length]=0;
    unsigned char *at=image+lea;
    if (lea+7>size || at[0]!=0x48 || at[1]!=0x8d || at[2]!=0x35) fail("--sotc-cmdline: no lea rsi at the given offset");
    unsigned char *place=image+round_page(size)+SOTC_TRAMPOLINE_SIZE-sizeof(text);
    memcpy(place,text,length+1);
    const int64_t disp=(int64_t)(place-(at+7));
    if (disp<INT32_MIN || disp>INT32_MAX) fail("--sotc-cmdline: text out of reach");
    const int32_t disp32=(int32_t)disp;
    memcpy(at+3,&disp32,4);
    printf("Engine command line: %s\n",text);
}
#ifndef _WIN32
/* sotc: <user>/crashes/<start of the session>_bb-probe.mem, made up before the game starts. */
static char crash_memory_dir[4096], crash_memory_path[4200];
static void crash_memory_path_prepare(const char *user_dir) {
    char stamp[32]="";
    const time_t now=time(NULL);
    struct tm local;
    if (localtime_r(&now,&local)) strftime(stamp,sizeof(stamp),"%Y-%m-%d_%H-%M-%S",&local);
    const int n=snprintf(crash_memory_dir,sizeof(crash_memory_dir),"%s/crashes",user_dir);
    if (n<0 || (size_t)n>=sizeof(crash_memory_dir)) return;
    snprintf(crash_memory_path,sizeof(crash_memory_path),"%s/%s_bb-probe.mem",crash_memory_dir,stamp);
}
static void crash_memory_write_now(int sig, const siginfo_t *info, const greg_t *r) {
    if (!crash_memory_path[0]) return;
    const CrashMemoryRequest request={
        .registers={(uint64_t)r[REG_RAX],(uint64_t)r[REG_RBX],(uint64_t)r[REG_RCX],(uint64_t)r[REG_RDX],
                    (uint64_t)r[REG_RSI],(uint64_t)r[REG_RDI],(uint64_t)r[REG_RBP],(uint64_t)r[REG_RSP],
                    (uint64_t)r[REG_R8],(uint64_t)r[REG_R9],(uint64_t)r[REG_R10],(uint64_t)r[REG_R11],
                    (uint64_t)r[REG_R12],(uint64_t)r[REG_R13],(uint64_t)r[REG_R14],(uint64_t)r[REG_R15]},
        .rip=(uint64_t)r[REG_RIP], .fault_address=(uint64_t)(uintptr_t)info->si_addr,
        .code=(uint32_t)sig, .thread=(uint32_t)syscall(SYS_gettid)};
    mkdir(crash_memory_dir,0755);
    if (runtime_crash_memory_write(crash_memory_path,&request)<0) return;
    static const char prefix[]="Crash memory: ";
    ssize_t written_=write(2,prefix,sizeof(prefix)-1);
    written_=write(2,crash_memory_path,strlen(crash_memory_path));
    written_=write(2,"\n",1); (void)written_;
}
static void dump_frames(ucontext_t *uc);
static void fault(int sig, siginfo_t *info, void *context) {
    if (sig == SIGSEGV && image) {
        greg_t *g = ((ucontext_t *)context)->uc_mcontext.gregs;
        const uintptr_t resume = null_object_resume((uintptr_t)g[REG_RIP] - (uintptr_t)image,
                                                    (uint64_t)g[REG_RAX], (uint64_t)g[REG_RCX], (uint64_t)g[REG_RSI],
                                                    (uint64_t)g[REG_R12], (uint64_t)g[REG_R14]);
        if (resume) {
            g[REG_RIP] = (greg_t)(uintptr_t)(image + resume);
            return;
        }
    }
    /* GPU page tracking (write-protected guest pages) is resolved first. */
    if (sig == SIGSEGV && gpu_enabled && helper_read_fault(info, context)) return;
    if (gpu_enabled && sig == SIGSEGV) { /* T38: see the Windows handler */
        const uintptr_t at=(uintptr_t)info->si_addr, other=runtime_memory_alias_of(at);
        if (other) {
            const int here=bbgpu_handle_fault(context,(void *)at);
            bbgpu_handle_fault(context,(void *)other);
            if (runtime_memory_alias_release(at) || here) return;
        }
    }
    if (gpu_enabled && sig == SIGSEGV && bbgpu_handle_fault(context, info->si_addr)) return;
    /* sotc: an SSE4a site the load-time patchers could not rewrite is interpreted. */
    if (sig == SIGILL && image && sotc_handle_illegal(context)) return;
    /* A speculative guest memory read (runtime_memory.c) failed: resume its recovery point. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* The process is terminating: dladdr/snprintf are acceptable here. */
    ucontext_t *uc = context;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    char line[512];
    Dl_info where;
    if (rip - (uintptr_t)image < 0x10000000)
        snprintf(line, sizeof(line), "Guest fault (signal %d) at guest offset 0x%lx, address %p\n",
                 sig, (unsigned long)(rip - (uintptr_t)image), info->si_addr);
    else if (dladdr((void *)rip, &where) && where.dli_fname)
        snprintf(line, sizeof(line), "Host fault (signal %d) in %s+0x%lx (%s), address %p\n", sig, where.dli_fname,
                 (unsigned long)(rip - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?", info->si_addr);
    else
        snprintf(line, sizeof(line), "Fault (signal %d) at RIP %p, address %p\n", sig, (void *)rip, info->si_addr);
    { ssize_t written_=write(2, line, strlen(line)); (void)written_; }
    const greg_t *r = uc->uc_mcontext.gregs;
    snprintf(line, sizeof(line),
             "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n"
             "  r8=%016llx r9=%016llx r10=%016llx r11=%016llx\n  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
             (unsigned long long)r[REG_RAX], (unsigned long long)r[REG_RBX], (unsigned long long)r[REG_RCX],
             (unsigned long long)r[REG_RDX], (unsigned long long)r[REG_RSI], (unsigned long long)r[REG_RDI],
             (unsigned long long)r[REG_RBP], (unsigned long long)r[REG_RSP], (unsigned long long)r[REG_R8],
             (unsigned long long)r[REG_R9], (unsigned long long)r[REG_R10], (unsigned long long)r[REG_R11],
             (unsigned long long)r[REG_R12], (unsigned long long)r[REG_R13], (unsigned long long)r[REG_R14],
             (unsigned long long)r[REG_R15]);
    { ssize_t written_=write(2, line, strlen(line)); (void)written_; }
    if (gpu_enabled) bbgpu_dump_guest_writes(context);
    /* Guest rbp chain (the game keeps frame pointers); the host backtrace below stops at guest frames. */
    dump_frames(uc);
    /* Host call chain (frames with unwind info; guest frames end it). */
    void *frames[32];
    int depth = backtrace(frames, 32);
    for (int i = 2; i < depth; ++i) {
        if (dladdr(frames[i], &where) && where.dli_fname)
            snprintf(line, sizeof(line), "  #%d %s+0x%lx (%s)\n", i, where.dli_fname,
                     (unsigned long)((uintptr_t)frames[i] - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?");
        else
            snprintf(line, sizeof(line), "  #%d %p\n", i, frames[i]);
        ssize_t written_=write(2, line, strlen(line)); (void)written_;
    }
    crash_memory_write_now(sig, info, r);
    _exit(128 + sig);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) { (void)sig; (void)info; dump_frames(context); }
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    const char head[]="STOP: watchdog timeout; thread stacks:\n";
    { ssize_t written_=write(2,head,sizeof(head)-1); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    usleep(100000);
    _exit(128 + sig);
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
/* BBPATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"BBPATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !mapped(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !mapped(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
            slots[nslots++]=target;
        }
        memcpy(image+offset,data,length);
        for (size_t s=0;s<nslots;++s) {
            uint64_t value;
            memcpy(&value,image+slots[s],8);
            value=(uint64_t)(uintptr_t)image+(value-base);
            memcpy(image+slots[s],&value,8);
        }
        rebased+=nslots;
        bytes+=length;
    }
    if (fgetc(f)!=EOF) fail("trailing data in patch file");
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes applied, %" PRIu64 " pointers rebased\n",count,bytes,rebased);
}
/* sotc: an environment variable for the GPU library, read after this point. */
static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1); else unsetenv(name);
#endif
}
/* sotc: SOTC_OUTPUT_RES=window (the launcher's "Window" output): the game renders at the size of
 * its window, read now that the window is open. scripts/sotc_modes.py --render window left the
 * render size writes in render-sites.bin next to the patch file; they are filled in here as
 * sotc_modes.py does for a fixed size (runtime_render_window.c), and the presenter, the sampler
 * and the PS4 Pro switch see the window's sizes through SOTC_OUTPUT_RES, SOTC_RENDER_RES and
 * SOTC_NEO. Above the table's pixel count the command line with the texture pool reserve at 0
 * (cmdline-large.bin) replaces cmdline. */
static void apply_render_window(const char *patch_file, Segment *segments, uint64_t ns, const Reloc *relocs,
                                uint64_t nr, const char **cmdline) {
    const char *output=getenv("SOTC_OUTPUT_RES");
    if (!output || strcmp(output,"window")) return;
    int32_t w=0, h=0;
    if (!bbgpu_window_size(&w,&h)) fail("SOTC_OUTPUT_RES=window: no game window");
    char size[32];
    snprintf(size,sizeof(size),"%dx%d",(int)w,(int)h);
    set_env("SOTC_OUTPUT_RES",size);
    set_env("SOTC_RENDER_RES",NULL);
    static char table_path[4096], large_path[4096];
    const char *slash=patch_file ? strrchr(patch_file,'/') : NULL;
#ifdef _WIN32
    const char *backslash=patch_file ? strrchr(patch_file,'\\') : NULL;
    if (backslash && (!slash || backslash>slash)) slash=backslash;
#endif
    const int dir=slash ? (int)(slash-patch_file+1) : 0;
    snprintf(table_path,sizeof(table_path),"%.*srender-sites.bin",dir,patch_file ? patch_file : "");
    snprintf(large_path,sizeof(large_path),"%.*scmdline-large.bin",dir,patch_file ? patch_file : "");
    static RenderWindowTable table;
    char error[512];
    FILE *probe=fopen(table_path,"rb");
    if (!probe) {
        printf("SOTC window %s: no render size table (not EU 1.01 / US 1.00): the game keeps its own size\n",size);
        return;
    }
    fclose(probe);
    if (render_window_load(table_path,&table,error,sizeof(error))) fail(error);
    const char *neo=getenv("SOTC_NEO");
    if (neo && neo[0]=='1') {
        if (!render_window_is_wide(&table,w,h)) {
            printf("SOTC window %s: PS4 Pro mode keeps its own render sizes\n",size);
            return;
        }
        set_env("SOTC_NEO","0"); /* the launcher's rule: a wider screen wins over PS4 Pro mode (#142) */
        printf("SOTC window %s is wider than 16:9: PS4 Pro mode off (it renders 16:9 only)\n",size);
    }
    const char *scale_text=getenv("SOTC_RENDER_SCALE");
    const double scale=scale_text && *scale_text ? atof(scale_text) : 1.0;
    int rw=0, rh=0;
    if (!render_window_size(&table,w,h,scale,&rw,&rh)) {
        printf("SOTC window %s: the game's own render size\n",size);
        return;
    }
    char render[32];
    snprintf(render,sizeof(render),"%dx%d",rw,rh);
    set_env("SOTC_RENDER_RES",render);
    int aspect=0, vert_plus=0;
    render_window_switches(&table,rw,rh,&aspect,&vert_plus);
    static RenderWindowWrite writes[RENDER_WINDOW_MAX_SITES+1];
    const size_t n=render_window_writes(&table,rw,rh,aspect,vert_plus,writes,RENDER_WINDOW_MAX_SITES+1);
    uint64_t bytes=0;
    for (size_t i=0;i<n;++i) {
        if (!mapped(segments,ns,writes[i].offset,writes[i].size)) fail("render size write outside the image");
        for (uint64_t r=0;r<nr;++r)
            if (relocs[r].target<writes[i].offset+writes[i].size && writes[i].offset<relocs[r].target+8)
                fail("render size write overlaps a relocation");
        memcpy(image+writes[i].offset,writes[i].data,writes[i].size);
        bytes+=writes[i].size;
    }
    FILE *large=(uint64_t)rw*(uint64_t)rh>table.low_mem_pixels ? fopen(large_path,"rb") : NULL;
    if (large) { fclose(large); *cmdline=large_path; }
    printf("SOTC window %s: render size %s%s%s, %zu writes, %" PRIu64 " bytes\n",size,render,
           vert_plus ? ", Vert+" : aspect ? ", wide aspect" : "",large ? ", texture pool reserve 0" : "",n,bytes);
}
/* Restarts the game through run.sh (the settings menu: a new render resolution is a patch
 * applied at start). Descriptors are closed first so the old GPU device and its memory are
 * released before the new process opens its own. */
void runtime_restart(void) {
    fflush(NULL);
#ifdef _WIN32
    /* run.py sets BB_RESTART_COMMAND: the launch command line, started again (new patches). */
    const char *command=getenv("BB_RESTART_COMMAND");
    puts("Runtime: restarting through run.py");
    if (!command || !*command) { fputs("runtime_restart: BB_RESTART_COMMAND is not set\n",stderr); _exit(1); }
    char *line=_strdup(command);
    /* Same output handles: a launcher reading the game's log keeps reading the new launch. */
    STARTUPINFOA startup={.cb=sizeof(startup),.dwFlags=STARTF_USESTDHANDLES,
                          .hStdInput=GetStdHandle(STD_INPUT_HANDLE),.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE),
                          .hStdError=GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION process;
    if (!line || !CreateProcessA(NULL,line,NULL,NULL,TRUE,0,NULL,NULL,&startup,&process)) {
        fprintf(stderr,"runtime_restart: CreateProcess failed (%lu)\n",GetLastError()); _exit(1);
    }
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    /* The new launch waits for this process's GPU device to go away (run.py --after). */
    TerminateProcess(GetCurrentProcess(),0);
#else
    puts("Runtime: restarting through run.sh");
    syscall(SYS_close_range, 3u, ~0u, 0u);
    execlp("bash", "bash", "run.sh", (char *)NULL);
    perror("runtime_restart: exec");
    _exit(1);
#endif
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    reserve_eboot_range();
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
#ifdef _WIN32
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps), and the guest
     * TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_memory_reserve();
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *user_dir=NULL, *patch_file=NULL, *sotc_cpu=NULL, *sotc_cmdline=NULL;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--sotc-cpu") && i+1<argc) sotc_cpu=argv[++i];
        else if (!strcmp(argv[i], "--sotc-cmdline") && i+1<argc) sotc_cmdline=argv[++i];
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--content-profile file] [--app0 dir] [--user dir] [--patches file] [--timeout seconds] | --vulkan-only\n", argv[0]);
        return 1;
    }
    require_cpu_features();
#ifdef _WIN32
    choose_tsc();
#endif
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"BBCONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
#ifdef _WIN32
    minidump_prepare(user_dir ? user_dir : "user");
#endif
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
#ifdef _WIN32
        event_session_start(app0);
#endif
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
        char title_id[16]="";
        if (sfo_value(sfo,"TITLE_ID",title_id,sizeof(title_id),NULL)) runtime_content_title(title_id);
        /* sotc: trophies follow the saves' title (the EU and US releases keep their own). */
        runtime_trophy_configure(app0, id[0] ? id : title_id);
    }
    bbgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    AddVectoredExceptionHandler(1, vectored_fault);
    if (getenv("BB_FAULT_RING")) fault_ring_open(getenv("BB_FAULT_RING"));
    if (getenv("BB_STACKS_TRIGGER")) CreateThread(NULL,0,stacks_watcher,(void *)getenv("BB_STACKS_TRIGGER"),0,NULL);
    if (getenv("SOTC_PROFILE"))
        CreateThread(NULL,0,strcmp(getenv("SOTC_PROFILE"),"*") ? profiler : profiler_all,
                     (void *)getenv("SOTC_PROFILE"),0,NULL);
    if (getenv("SOTC_THREAD_TIMES")) CreateThread(NULL,0,thread_times,NULL,0,NULL);
    CloseHandle(CreateThread(NULL,0,thread_placement,NULL,0,NULL));
    SetUnhandledExceptionFilter(unhandled_fault);
    if (getenv("BB_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"BB_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    /* sotc: fiber stacks are packed back to back without guard pages; faults run on a
     * per-thread alternate stack (runtime_thread_signal_stack, also called by guest threads). */
    runtime_thread_signal_stack();
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO|SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    struct sigaction trap_action = {0}; trap_action.sa_sigaction = trap; trap_action.sa_flags = SA_SIGINFO|SA_ONSTACK;
    sigemptyset(&trap_action.sa_mask); sigaction(SIGTRAP, &trap_action, NULL);
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    alarm(timeout_seconds); /* 0 disables the watchdog */
    pthread_t placement;
    if (!pthread_create(&placement,NULL,thread_placement,NULL)) pthread_detach(placement);
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file; run prepare.py first");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "BBPROBE1", 8) && memcmp(magic, "BBPROBE2", 8) && memcmp(magic,"BBPROBE3",8) && memcmp(magic,"BBPROBE4",8) && memcmp(magic,"BBPROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "BBPROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"BBPROBE5",8);
    int linked=!memcmp(magic,"BBPROBE3",8) || !memcmp(magic,"BBPROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* BBPROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
        procparam=read64(f);
        for (int i=0;i<4;++i) main_tls[i]=read64(f);
        module_count=read64(f);
        if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
            x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
        }
        nb=read64(f);
    } else if (linked) {
        LinkedModule *x=&modules[0];
        module_count=1;
        x->base=read64(f); x->size=read64(f); x->init=read64(f);
        x->tls_address=read64(f); x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=2; nb=read64(f);
        procparam=read64(f);
        if (!memcmp(magic,"BBPROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
                (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                                   x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
                fail("invalid linked module metadata");
        }
        if (nb>import_count) fail("invalid binding count");
        for (uint64_t i=0;i<nb;++i) {
            uint64_t index=read64(f),address=read64(f),kind=read64(f);
            int inside=0;
            for (uint64_t m=0;m<module_count;++m)
                if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
            if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
            bindings[index]=address; binding_kinds[index]=kind;
        }
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    /* sotc: the CPU patch trampolines follow the image (rel32 jumps reach them). */
    image = allocate_image(round_page(size) + SOTC_TRAMPOLINE_SIZE);
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    runtime_crash_memory_image((uintptr_t)image);
    for (uint64_t i=0;i<ns;++i)
        if (!(segments[i].flags & 1))
            runtime_crash_memory_segment((uintptr_t)image+segments[i].address,
                                         (uintptr_t)image+segments[i].address+round_page(segments[i].size));
    runtime_crash_memory_prepare();
#ifndef _WIN32
    crash_memory_path_prepare(user_dir ? user_dir : "user");
#endif
    if (!cpu_only) {
        char title[128]="Bloodborne", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        /* sotc: the window opens at the output resolution (SOTC_OUTPUT_RES=WxH). */
        int window_w=1920, window_h=1080;
        const char *output_res=getenv("SOTC_OUTPUT_RES");
        if (output_res && sscanf(output_res,"%dx%d",&window_w,&window_h)!=2) { window_w=1920; window_h=1080; }
#ifdef _WIN32
        /* A window never larger than 90% of the screen: the frame keeps the output size and is
         * scaled into it (fullscreen uses the whole screen anyway). */
        const int screen_w=GetSystemMetrics(SM_CXSCREEN), screen_h=GetSystemMetrics(SM_CYSCREEN);
        if (screen_w>0 && screen_h>0 && (window_w>screen_w*9/10 || window_h>screen_h*9/10)) {
            const double scale_w=screen_w*0.9/window_w, scale_h=screen_h*0.9/window_h;
            const double scale=scale_w<scale_h ? scale_w : scale_h;
            window_w=(int)(window_w*scale); window_h=(int)(window_h*scale);
        }
#endif
        BbGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,window_w,window_h};
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        if (bbgpu_init(&gpu)) fail("GPU initialization failed");
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,bbgpu_symbol_count());
    }
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            uintptr_t resolved = prefer_native(names[relocs[i].value], native_libc && bindings[relocs[i].value])
                                 ? 0 : runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    /* sotc: BB_LIST_IMPORTS=1 prints how every import is served, then exits. */
    if (getenv("BB_LIST_IMPORTS")) {
        unsigned served[3]={0};
        for (uint64_t i=0;i<import_count;++i) {
            int data=0;
            for (uint64_t r=0;r<nr;++r) if (relocs[r].kind && relocs[r].value==i) { data=relocs[r].kind==2; break; }
            int how=!prefer_native(names[i],native_libc && bindings[i]) && runtime_resolve(names[i],data) ? 0 : native_libc && bindings[i] ? 1 : 2;
            ++served[how];
            printf("IMPORT %-7s %-28s %s\n",how==0 ? "runtime" : how==1 ? "native" : "MISSING",names[i],runtime_import_name(names[i]));
        }
        printf("IMPORTS: %u runtime, %u native, %u missing\n",served[0],served[1],served[2]);
        fflush(NULL);
        _exit(0);
    }
    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    if (!cpu_only) apply_render_window(patch_file, segments, ns, relocs, nr, &sotc_cmdline);
    {   /* sotc: fps60game applied (EU 1.01 / US 1.00, scripts/sotc_modes.py): F7 sets the engine's own frame
         * rate target, the TargetFramesPerSeconds cvar (object 0x2eed7a0, value pointer at +0x60). */
        static const unsigned char fps60game[]={0xc7,0x45,0x84,0x01,0x00,0x00,0x00};
        if (size>0x2eed800 && !memcmp(image+0x49a47f,fps60game,sizeof fps60game))
            bbgpu_set_fps_target_slot(image+0x2eed7a0+0x60);
    }
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    if (sotc_cpu) apply_sotc_cpu_patches(sotc_cpu, segments, ns, size);
    else if (cpu_needs_bmi_emulation) fail("this CPU needs the CPU patches (--sotc-cpu, run scripts/sotc_cpu.py)");
    if (sotc_cmdline) apply_sotc_cmdline(sotc_cmdline, size);
    if (sotc_cpu) /* only given for Shadow of the Colossus */
        runtime_probe_lock_install(image,size,image+round_page(size)+SOTC_TRAMPOLINE_SIZE-SOTC_CMDLINE_ROOM-SOTC_PROBE_LOCK_ROOM,
                                   SOTC_PROBE_LOCK_ROOM);
    if (sotc_cpu) {
        install_heap_hook();
#ifdef _WIN32  /* diagnostics (SOTC_POOL_LOCK_CHECK, SOTC_POOL_FREE_TRACE) on the Windows exception path */
        install_pool_hook();
        install_release_hook();
#endif
    }
    /* T38: the page pool release's VirtualQuery call (runtime_memory.c, SOTC_POOL_OWNER) */
    if (sotc_cpu && image[0x1ac7d]==0xE8) runtime_memory_set_release_site((uintptr_t)(image+0x1ac82));
    { void bb_set_guest_image(uintptr_t base); bb_set_guest_image((uintptr_t)image); }
    protect(traps, round_page((import_count + 1) * 32), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    protect(image + round_page(size), SOTC_TRAMPOLINE_SIZE, 5);
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_set_procparam(image+procparam);
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
#ifdef _WIN32
    if (gpu_enabled && !(getenv("SOTC_WATCHDOG") && getenv("SOTC_WATCHDOG")[0]=='0'))
        CloseHandle(CreateThread(NULL,0,hang_watchdog,NULL,0,NULL));
    if (getenv("SOTC_PEEK")) CloseHandle(CreateThread(NULL,0,peek_thread,(void *)getenv("SOTC_PEEK"),0,NULL));
    /* sotc: the read-ahead only on a hard disk (or an unknown one). On the user's NVMe (23 Nov) it
     * read 13.7 GB from 28 s to 45 s, right over the save's load, and the frames there were
     * 150-320 ms with up to 267 ms of game file reads each (lowest 30 FPS); without it the worst
     * was 62 ms (lowest 43). SOTC_PREFETCH=1 forces it on, =0 off. */
    const char *prefetch_env=getenv("SOTC_PREFETCH");
    const int prefetch_on=prefetch_env ? prefetch_env[0]!='0' : game_disk_hdd!=0;
    if (!prefetch_on && !prefetch_env)
        fprintf(stderr,"SOTC prefetch: off (the game's folder is on an SSD; SOTC_PREFETCH=1 turns it on)\n");
    if (app0 && prefetch_on) {
        snprintf(prefetch_dir,sizeof(prefetch_dir),"%s",app0);
        CloseHandle(CreateThread(NULL,0,prefetch_thread,NULL,0,NULL));
    }
    if (getenv("SOTC_HEAP_WATCH") && getenv("SOTC_HEAP_WATCH")[0]=='1') {
        heap_watch_image=image;
        CloseHandle(CreateThread(NULL,0,heap_watch,NULL,0,NULL));
    }
#endif
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
