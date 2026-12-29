/* sotc: the light probe map is read with the game's own lock held.
 *
 * CStaticLightDynamicProbeCache::UpdateProbes (eboot+0x136b30, a render job) looks every probe of
 * the frame up in the cache's std::map (cache+0x110) in the loop 0x1372a0-0x137382. It has already
 * released the cache's mutex (cache+0xd8) there; every other user of the map holds it: AllocateProbe,
 * FreeProbe, UpdateProbe... The render thread starts the job (0xcf83a) and waits for the frame's jobs
 * at its end (0xcfd5a). In between, at 0xcfd12, ParticleRenderer::ProcessStats frees the probes of
 * finished particles (0x109a09, 0x101d46: FreeProbe), so the tree node the loop stands on can go.
 * Seen as a read of 0x19 at eboot+0x1372e6, 29 Dec 2026, at a camera cut of the ending.
 *
 * The loop now runs with that mutex held. It calls nothing, so it cannot wait for another lock, and
 * the mutex is recursive (created by eboot+0x3b310, type 2). It has one way in (0x137295; an empty
 * list jumps past it) and one way out (the jb at 0x137382 not taken).
 *
 * SOTC_PROBE_LOCK=0         the game's own code, without the lock
 * SOTC_PROBE_LOCK_STATS=1   every 5 s: how long the loop waited for the lock and held it
 * SOTC_PROBE_PAUSE_US=<us>  diagnostic, works with and without the lock: each run of the loop stops
 *                           that long (up to 100000) on one node, in the middle of a search, and
 *                           reports a map that changed meanwhile. It only adds time.
 *
 * The eboot of EU 1.01 and US 1.00: any other bytes at the three places and nothing is changed.
 * The byte arrays below are read by tests/test_probe_lock.py, which runs them. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include "runtime_probe_lock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

enum { ENTER_AT=0x137295, LOOP_AT=0x1372a0, WALK_AT=0x1372e0, WALK_BACK=0x1372e6, LEAVE_AT=0x137382, DONE_AT=0x137388,
       LOCK_FN=0x3b390, UNLOCK_FN=0x3b3c0 };

/* xor eax,eax; nop (the loop's top follows) */
static const unsigned char enter_original[]={0x31,0xc0,0x66,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00};
/* mov rdi,[rsi]; mov rcx,rsi */
static const unsigned char walk_original[]={0x48,0x8b,0x3e,0x48,0x89,0xf1};
/* jb 0x1372a0 */
static const unsigned char leave_original[]={0x0f,0x82,0x18,0xff,0xff,0xff};
/* the game's lock and unlock: jmp to the import stubs */
static const unsigned char lock_original[]={0xe9,0x4b,0x45,0xf5,0x00};
static const unsigned char unlock_original[]={0xe9,0x3b,0x45,0xf5,0x00};

/* The stubs: H = the 8 byte address of the helper, J = a rel32 to the image. The stack is aligned
 * at all three places (the function's own calls are made at the same depth). */
/* mov rdi,r13; mov rax,H; call rax; mov rdx,[rbp-0x68]; xor eax,eax; jmp LOOP_AT */
static const unsigned char enter_stub[]={0x4c,0x89,0xef, 0x48,0xb8,0,0,0,0,0,0,0,0, 0xff,0xd0,
                                         0x48,0x8b,0x55,0x98, 0x31,0xc0, 0xe9,0,0,0,0};
enum { ENTER_H=5, ENTER_J=22 };
/* jb LOOP_AT; mov rdi,r13; mov rax,H; call rax; jmp DONE_AT */
static const unsigned char leave_stub[]={0x0f,0x82,0,0,0,0, 0x4c,0x89,0xef, 0x48,0xb8,0,0,0,0,0,0,0,0, 0xff,0xd0,
                                         0xe9,0,0,0,0};
enum { LEAVE_JB=2, LEAVE_H=11, LEAVE_J=22 };
/* push rax; push rdx; push rsi; sub rsp,8; mov rdi,r13; mov rax,H; call rax; add rsp,8; pop rsi;
 * pop rdx; pop rax; mov rdi,[rsi]; mov rcx,rsi; jmp WALK_BACK   (helper(cache, node)) */
static const unsigned char walk_stub[]={0x50,0x52,0x56, 0x48,0x83,0xec,0x08, 0x4c,0x89,0xef, 0x48,0xb8,0,0,0,0,0,0,0,0,
                                        0xff,0xd0, 0x48,0x83,0xc4,0x08, 0x5e,0x5a,0x58, 0x48,0x8b,0x3e, 0x48,0x89,0xf1,
                                        0xe9,0,0,0,0};
enum { WALK_H=12, WALK_J=36 };

typedef int32_t (ABI *GuestLock)(void *mutex, const void *source);
static GuestLock guest_lock, guest_unlock;
static int use_lock, use_stats;
static uint64_t pause_ns;
/* One run of the loop never leaves its thread (it calls nothing that could switch fibers). */
static _Thread_local int locked;
static _Thread_local uint64_t held_since, visits, last_visits, target;
static uint64_t runs, waited_runs, wait_ns, worst_wait, held_ns, worst_held, last_report;
static uint64_t pauses, map_changes, node_changes;

static uint64_t now_ns(void) {
#ifdef _WIN32
    static uint64_t frequency;
    LARGE_INTEGER v;
    if (!frequency) { QueryPerformanceFrequency(&v); frequency=(uint64_t)v.QuadPart; }
    QueryPerformanceCounter(&v);
    const uint64_t t=(uint64_t)v.QuadPart;
    return t/frequency*1000000000u+t%frequency*1000000000u/frequency;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
#endif
}
static void add(uint64_t *total, uint64_t value) { __atomic_add_fetch(total,value,__ATOMIC_RELAXED); }
static void keep_worst(uint64_t *worst, uint64_t value) {
    uint64_t old=__atomic_load_n(worst,__ATOMIC_RELAXED);
    while (value>old && !__atomic_compare_exchange_n(worst,&old,value,1,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
}
static uint64_t take(uint64_t *total) { return __atomic_exchange_n(total,0,__ATOMIC_RELAXED); }

static ABI void probe_loop_enter(unsigned char *cache) {
    static int failures;
    if (use_lock) {
        const uint64_t t0=use_stats ? now_ns() : 0;
        const int32_t error=guest_lock(cache+0xd8,NULL);
        locked=!error;
        if (error && __atomic_add_fetch(&failures,1,__ATOMIC_RELAXED)<=8)
            fprintf(stderr,"SOTC probe lock: lock failed %#x, this read is not protected\n",(unsigned)error);
        if (use_stats) {
            held_since=now_ns();
            const uint64_t waited=held_since-t0;
            if (waited>=2000) add(&waited_runs,1); /* a free lock takes well under 2 us */
            add(&wait_ns,waited);
            keep_worst(&worst_wait,waited);
        }
    }
    if (use_stats) add(&runs,1);
    if (pause_ns) {
        /* Another node each run: the visit to stop at moves through the length of the last run. */
        static uint64_t turn;
        target=last_visits ? __atomic_add_fetch(&turn,1,__ATOMIC_RELAXED)*7919u%last_visits : 0;
        visits=0;
    }
}
static ABI void probe_loop_leave(unsigned char *cache) {
    if (pause_ns) last_visits=visits;
    if (locked) {
        if (use_stats) {
            const uint64_t held=now_ns()-held_since;
            add(&held_ns,held);
            keep_worst(&worst_held,held);
        }
        locked=0;
        guest_unlock(cache+0xd8,NULL);
    }
    if (!use_stats && !pause_ns) return;
    const uint64_t now=now_ns();
    uint64_t last=__atomic_load_n(&last_report,__ATOMIC_RELAXED);
    if (now-last<5000000000u || !__atomic_compare_exchange_n(&last_report,&last,now,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED) || !last) return;
    if (use_stats) {
        const uint64_t n=take(&runs), waits=take(&waited_runs), wait=take(&wait_ns), wait_max=take(&worst_wait);
        const uint64_t held=take(&held_ns), held_max=take(&worst_held);
        fprintf(stderr,"SOTC probe lock: %llu runs, %llu waited over 2 us; waiting %.1f us in total (worst %.1f), held %.1f us (worst %.1f)\n",
                (unsigned long long)n,(unsigned long long)waits,(double)wait/1e3,(double)wait_max/1e3,(double)held/1e3,(double)held_max/1e3);
    }
    if (pause_ns)
        fprintf(stderr,"SOTC probe pause: lock %s, %llu pauses so far, map changed in %llu, node being read changed in %llu\n",
                use_lock ? "on" : "off",(unsigned long long)__atomic_load_n(&pauses,__ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&map_changes,__ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&node_changes,__ATOMIC_RELAXED));
}
/* The search is about to read node's left child: with the pause, another thread has time to free it. */
static ABI void probe_loop_walk(const unsigned char *cache, const unsigned char *node) {
    static int reported;
    if (visits++!=target) return;
    unsigned char node_before[0x30];
    const unsigned char *head;
    uint64_t count, root, count_after, root_after;
    memcpy(node_before,node,sizeof(node_before));
    memcpy(&head,cache+0x110,8); /* the map: its head node and its size; head+8 is the root */
    memcpy(&count,cache+0x118,8);
    memcpy(&root,head+8,8);
    const uint64_t t0=now_ns();
    while (now_ns()-t0<pause_ns) for (int i=0;i<64;++i) _mm_pause();
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    memcpy(&count_after,cache+0x118,8);
    memcpy(&root_after,head+8,8);
    const int node_changed=memcmp(node_before,node,sizeof(node_before))!=0;
    const int map_changed=node_changed || count!=count_after || root!=root_after;
    add(&pauses,1);
    if (map_changed) add(&map_changes,1);
    if (node_changed) add(&node_changes,1);
    if (map_changed && __atomic_add_fetch(&reported,1,__ATOMIC_RELAXED)<=32) {
        fprintf(stderr,"SOTC probe pause: the map changed while it was being read: %llu -> %llu probes, node %p %s\n",
                (unsigned long long)count,(unsigned long long)count_after,(const void *)node,
                node_changed ? "changed" : "unchanged");
        fflush(stderr);
    }
}

static void put_jump(unsigned char *field, const unsigned char *target_address) {
    const int32_t rel=(int32_t)(target_address-(field+4));
    memcpy(field,&rel,4);
}
/* A jump over the original bytes; the rest of them is never run. */
static void redirect(unsigned char *at, size_t size, const unsigned char *to) {
    memset(at,0x90,size);
    at[0]=0xe9;
    put_jump(at+1,to);
}
void runtime_probe_lock_install(unsigned char *image, uint64_t size, unsigned char *room, size_t room_size) {
    const char *v=getenv("SOTC_PROBE_LOCK");
    use_lock=!(v && v[0]=='0');
    v=getenv("SOTC_PROBE_LOCK_STATS");
    use_stats=v && v[0]=='1';
    v=getenv("SOTC_PROBE_PAUSE_US");
    long pause=v ? strtol(v,NULL,10) : 0;
    if (pause<0) pause=0;
    if (pause>100000) pause=100000;
    pause_ns=(uint64_t)pause*1000u;

    static const struct { uint32_t at, size; const unsigned char *bytes; } sites[]={
        {ENTER_AT,sizeof(enter_original),enter_original}, {WALK_AT,sizeof(walk_original),walk_original},
        {LEAVE_AT,sizeof(leave_original),leave_original}, {LOCK_FN,sizeof(lock_original),lock_original},
        {UNLOCK_FN,sizeof(unlock_original),unlock_original}};
    for (size_t i=0;i<sizeof(sites)/sizeof(*sites);++i)
        if (size<(uint64_t)sites[i].at+sites[i].size || memcmp(image+sites[i].at,sites[i].bytes,sites[i].size)) {
            fprintf(stderr,"SOTC probe lock: NOT applied, other bytes at eboot+%#x\n",(unsigned)sites[i].at);
            return;
        }
    if (!use_lock && !pause_ns && !use_stats) {
        fprintf(stderr,"SOTC probe lock: off (SOTC_PROBE_LOCK=0)\n");
        return;
    }
    unsigned char *enter=room, *leave=room+64, *walk=room+128;
    if (room_size<192) { fprintf(stderr,"SOTC probe lock: NOT applied, no room for its code\n"); return; }
    guest_lock=(GuestLock)(uintptr_t)(image+LOCK_FN);
    guest_unlock=(GuestLock)(uintptr_t)(image+UNLOCK_FN);

    uintptr_t helper=(uintptr_t)probe_loop_enter;
    memcpy(enter,enter_stub,sizeof(enter_stub));
    memcpy(enter+ENTER_H,&helper,8);
    put_jump(enter+ENTER_J,image+LOOP_AT);
    helper=(uintptr_t)probe_loop_leave;
    memcpy(leave,leave_stub,sizeof(leave_stub));
    put_jump(leave+LEAVE_JB,image+LOOP_AT);
    memcpy(leave+LEAVE_H,&helper,8);
    put_jump(leave+LEAVE_J,image+DONE_AT);
    redirect(image+ENTER_AT,sizeof(enter_original),enter);
    redirect(image+LEAVE_AT,sizeof(leave_original),leave);
    if (pause_ns) {
        helper=(uintptr_t)probe_loop_walk;
        memcpy(walk,walk_stub,sizeof(walk_stub));
        memcpy(walk+WALK_H,&helper,8);
        put_jump(walk+WALK_J,image+WALK_BACK);
        redirect(image+WALK_AT,sizeof(walk_original),walk);
    }
    fprintf(stderr,"SOTC probe lock: %s%s",use_lock ? "on" : "off (SOTC_PROBE_LOCK=0)",use_stats ? ", stats on" : "");
    if (pause_ns) fprintf(stderr,", DIAGNOSTIC pause of %ld us in each run",pause);
    fprintf(stderr,"\n");
}
