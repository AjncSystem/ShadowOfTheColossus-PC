/* sotc: src/runtime_crash_memory.c without the game: one shared section mapped twice, as the
 * runtime maps the console's memory, the "guest" view unreadable as the GPU's page tracking
 * leaves it. */
#include "runtime_crash_memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

enum { BLOCK_SIZE=0x100000, HEADER=168, RECORD=16+1024 };
static unsigned char *guest, *backing;
/* Outside every range the module knows: must never reach the file. */
static _Alignas(4096) unsigned char host_secret[8192];
static _Alignas(4096) unsigned char image[8192]; /* first page data, second page "code" */

int runtime_memory_crash_region(uintptr_t address, const unsigned char **out) {
    if (address<(uintptr_t)guest || address>=(uintptr_t)guest+BLOCK_SIZE) return 0;
    *out=backing+(address-(uintptr_t)guest);
    return 1;
}
static void check(int ok, const char *what) {
    if (ok) return;
    fprintf(stderr,"crash memory test: %s\n",what);
    exit(1);
}
static void map_views(void) {
#ifdef _WIN32
    HANDLE section=CreateFileMappingA(INVALID_HANDLE_VALUE,NULL,PAGE_READWRITE,0,BLOCK_SIZE,NULL);
    check(section!=NULL,"section");
    guest=MapViewOfFile(section,FILE_MAP_ALL_ACCESS,0,0,BLOCK_SIZE);
    backing=MapViewOfFile(section,FILE_MAP_ALL_ACCESS,0,0,BLOCK_SIZE);
    check(guest && backing,"views");
    DWORD old;
    check(VirtualProtect(guest,BLOCK_SIZE,PAGE_NOACCESS,&old),"protect");
#else
    int fd=memfd_create("crash-memory-test",0);
    check(fd>=0 && !ftruncate(fd,BLOCK_SIZE),"section");
    guest=mmap(NULL,BLOCK_SIZE,PROT_NONE,MAP_SHARED,fd,0);
    backing=mmap(NULL,BLOCK_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    check(guest!=MAP_FAILED && backing!=MAP_FAILED,"views");
#endif
}
static unsigned char file_data[HEADER+1100*RECORD];
static size_t file_size;
static uint64_t record_address(size_t i) { uint64_t a; memcpy(&a,file_data+HEADER+i*RECORD,8); return a; }
static const unsigned char *find(uintptr_t address) {
    for (size_t i=0;i<(file_size-HEADER)/RECORD;++i)
        if (address>=record_address(i) && address-record_address(i)<1024)
            return file_data+HEADER+i*RECORD+16+(address-record_address(i));
    return NULL;
}

int main(int argc, char **argv) {
    const char *path=argc>1 ? argv[1] : "crash-memory-test.mem";
    map_views();
    for (int i=0;i<BLOCK_SIZE;i+=4) { uint32_t v=(uint32_t)i*2654435761u; memcpy(backing+i,&v,4); }
    memset(host_secret,0x5a,sizeof(host_secret));
    memset(image,0x11,4096); memset(image+4096,0x22,4096);
    runtime_crash_memory_image((uintptr_t)image);
    runtime_crash_memory_segment((uintptr_t)image,(uintptr_t)image+4096);
    runtime_crash_memory_prepare();

    /* Two frames on the "host" stack; the first one's locals hold a pointer into the game. */
    static _Alignas(16) uintptr_t stack[64];
    stack[20]=(uintptr_t)&stack[40]; stack[21]=0; stack[40]=0;
    stack[15]=(uintptr_t)guest+0x60010;
    CrashMemoryRequest request={.rip=1,.fault_address=(uintptr_t)guest+0x10008,.code=5,.thread=7};
    request.registers[1]=(uintptr_t)guest+0x30020;
    request.registers[2]=(uintptr_t)guest+0x30030; /* same blocks: written once */
    request.registers[3]=(uintptr_t)host_secret+2048;
    request.registers[4]=0x90;
    request.registers[5]=UINT64_MAX-8;
    request.registers[CRASH_RBP]=(uintptr_t)&stack[20];
    request.registers[8]=(uintptr_t)image+4000; /* the next blocks are code */
    request.registers[9]=(uintptr_t)guest+BLOCK_SIZE-8; /* the blocks after the end are not mapped */
    const int blocks=runtime_crash_memory_write(path,&request);
    check(blocks>0,"no blocks written");
    check(runtime_crash_memory_write(path,&request)==-1,"written twice");

    FILE *f=fopen(path,"rb");
    check(f!=NULL,"no file");
    file_size=fread(file_data,1,sizeof(file_data),f);
    fclose(f);
    if (argc<2) remove(path);
    check(file_size==(size_t)HEADER+(size_t)blocks*RECORD,"file size");
    check(!memcmp(file_data,"SOTCMEM1",8),"magic");
    const uint32_t offsets[]={0x10008,0x30020,0x30030,0x60010,BLOCK_SIZE-8};
    for (size_t i=0;i<sizeof(offsets)/sizeof(*offsets);++i) {
        const unsigned char *at=find((uintptr_t)guest+offsets[i]);
        check(at && !memcmp(at,backing+offsets[i],8),"a pointer's memory is missing or wrong");
    }
    check(find((uintptr_t)guest+0x30020-1024) && find((uintptr_t)guest+0x30020+2048),"less than 4 KiB around");
    check(find((uintptr_t)image+4000)!=NULL,"image data missing");
    check(!find((uintptr_t)image+4096),"code written");
    check(!find((uintptr_t)host_secret+2048) && !find((uintptr_t)stack),"loader memory written");
    for (size_t i=0;i<(size_t)blocks;++i)
        for (size_t j=0;j<i;++j) check(record_address(i)!=record_address(j),"a block twice");
    puts("crash memory: ok");
    return 0;
}
