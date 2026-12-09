/* System services for an offline, single-user console:
 *   - one local user (id 1) who is logged in but not signed in to PSN;
 *   - network cable unplugged: NetCtl disconnected, sockets unavailable;
 *   - common dialogs complete at once, except the save list and the save YES/NO messages,
 *     which the overlay shows;
 *   - the whole package is installed (PlayGo reports every chunk local).
 * Every entry here is an explicit contract; unknown functions still stop. */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/bbgpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#define USER_ID 1
#define ORBIS_OK 0
#define USER_INVALID_ARGUMENT ((int32_t)0x80960005)
#define USER_NO_EVENT ((int32_t)0x80960007)
#define SYSTEM_NO_EVENT ((int32_t)0x80A10004)
#define SYSTEM_PARAMETER ((int32_t)0x80A10003)
#define NET_CTL_NOT_CONNECTED ((int32_t)0x80412108)
#define NET_CTL_INVALID_ADDR ((int32_t)0x80412107)
#define NP_SIGNED_OUT ((int32_t)0x80550006)
#define NP_INVALID_ARGUMENT ((int32_t)0x80550003)
#define NET_ENETUNREACH ((int32_t)0x80410133)
#define NET_EINVAL ((int32_t)0x80410116)
#define HTTP_NETWORK ((int32_t)0x80431063)
#define DIALOG_NOT_INITIALIZED ((int32_t)0x80B80003)
#define PLAYGO_BAD_HANDLE ((int32_t)0x80B20009)
#define PLAYGO_BAD_POINTER ((int32_t)0x80B2000A)
#define PLAYGO_BAD_SIZE ((int32_t)0x80B2000B)
#define PLAYGO_BAD_CHUNK ((int32_t)0x80B2000C)
#define AUDIO_IN_NOT_OPENED ((int32_t)0x80260109)
#define TROPHY_INVALID ((int32_t)0x80551604)

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int next_id=1;
static int new_id(void) { pthread_mutex_lock(&lock); int id=next_id++; pthread_mutex_unlock(&lock); return id; }
static void note(const char *what) { printf("Runtime: %s\n",what); }

/* ---- UserService ---- */
static int login_event_pending=1;
static ABI int32_t user_initialize(const void *params) { (void)params; note("UserService initialized (user 1 logged in)"); return 0; }
static ABI int32_t user_terminate(void) { return 0; }
static ABI int32_t user_initial(int32_t *id) { if (!id) return USER_INVALID_ARGUMENT; *id=USER_ID; return 0; }
static ABI int32_t user_list(int32_t *ids) {
    if (!ids) return USER_INVALID_ARGUMENT;
    ids[0]=USER_ID; ids[1]=ids[2]=ids[3]=-1; return 0;
}
static ABI int32_t user_name(int32_t id,char *name,uint64_t size) {
    if (id!=USER_ID || !name) return USER_INVALID_ARGUMENT;
    const char *value=getenv("BB_USER_NAME") ? getenv("BB_USER_NAME") : "Hunter";
    if (strlen(value)+1>size) return (int32_t)0x8096000a; /* BUFFER_TOO_SHORT */
    strcpy(name,value); return 0;
}
static ABI int32_t user_event(int32_t *event) {
    if (!event) return USER_INVALID_ARGUMENT;
    pthread_mutex_lock(&lock);
    int pending=login_event_pending; login_event_pending=0;
    pthread_mutex_unlock(&lock);
    if (!pending) return USER_NO_EVENT;
    event[0]=0; event[1]=USER_ID; /* LOGIN */
    return 0;
}

/* ---- SystemService ---- */
static int language(void) { const char *v=getenv("BB_LANGUAGE"); return v ? atoi(v) : 1; }
static ABI int32_t system_param(int32_t id,int32_t *value) {
    if (!value) return SYSTEM_PARAMETER;
    switch (id) {
    case 1: *value=language(); break;           /* language (1 = English US, 8 = Russian) */
    case 2: *value=1; break;                    /* date format DD/MM/YYYY */
    case 3: *value=1; break;                    /* 24-hour clock */
#ifdef _WIN32
    case 4: *value=(int32_t)(compat_utc_offset(time(NULL))/60); break;
#else
    case 4: { time_t now=time(NULL); struct tm t; localtime_r(&now,&t); *value=(int32_t)(t.tm_gmtoff/60); break; }
#endif
    case 5: *value=0; break;                    /* summer time */
    case 7: *value=0; break;                    /* parental level off */
    case 1000: *value=1; break;                 /* enter button = cross */
    default: fprintf(stderr,"STOP: unsupported system parameter %d\n",id); exit(21);
    }
    return 0;
}
static ABI int32_t system_status(unsigned char *status) {
    if (!status) return SYSTEM_PARAMETER;
    memset(status,0,12); /* event_num=0, no overlay, foreground, normal CPU mode */
    return 0;
}
static ABI int32_t system_event(void *event) { (void)event; return SYSTEM_NO_EVENT; }
static ABI int32_t hide_splash(void) { note("SystemService: splash screen hidden"); return 0; }
static ABI int32_t launch_browser(void) { note("SystemService: web browser request ignored (offline)"); return 0; }

/* ---- NetCtl / Net / Http / Ssl: no network ---- */
static int32_t net_errno;
static ABI int32_t net_init(void) { return 0; }
static ABI int32_t net_term(void) { return 0; }
static ABI int32_t *net_errno_loc(void) { return &net_errno; }
static ABI int32_t net_pool_create(const char *name,int size,int flags) { (void)name; (void)size; (void)flags; return new_id(); }
static ABI int32_t net_pool_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_unreachable(void) { net_errno=51; return NET_ENETUNREACH; }
static ABI int32_t net_epoll_create(const char *name,int flags) { (void)name; (void)flags; return new_id(); }
static ABI int32_t net_epoll_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_resolver_create(const char *name,int pool,int flags) { (void)name; (void)pool; (void)flags; return new_id(); }
static ABI int32_t net_resolver_destroy(int id) { (void)id; return 0; }
static ABI uint16_t net_htons(uint16_t v) { return htons(v); }
static ABI uint16_t net_ntohs(uint16_t v) { return ntohs(v); }
static ABI uint32_t net_htonl(uint32_t v) { return htonl(v); }
static ABI uint32_t net_ntohl(uint32_t v) { return ntohl(v); }
static ABI int32_t net_pton(int af,const char *src,void *dst) {
    if (af!=2) { net_errno=47; return NET_EINVAL; }
    return inet_pton(AF_INET,src,dst);
}
static ABI const char *net_ntop(int af,const void *src,char *dst,uint32_t size) {
    if (af!=2) { net_errno=47; return NULL; }
    return inet_ntop(AF_INET,src,dst,size);
}
static ABI int32_t netctl_state(int32_t *state) { if (!state) return NET_CTL_INVALID_ADDR; *state=0; return 0; }
static ABI int32_t netctl_info(int code,void *info) { (void)code; (void)info; return NET_CTL_NOT_CONNECTED; }
static ABI int32_t netctl_register(void *cb,void *arg,int32_t *cid) { (void)cb; (void)arg; if (!cid) return NET_CTL_INVALID_ADDR; *cid=new_id(); return 0; }
static ABI int32_t netctl_check(void) { return 0; }
static ABI int32_t netctl_unregister(int cid) { (void)cid; return 0; }
static ABI int32_t netctl_nat(uint32_t *info) {
    if (!info) return NET_CTL_INVALID_ADDR;
    info[1]=0; info[2]=3; info[3]=0; /* stun failed, NAT type 3, no mapped address */
    return 0;
}
static ABI int32_t lib_init_id(void) { return new_id(); }
static ABI int32_t ok_void(void) { return 0; }
static ABI int32_t http_fail(void) { return HTTP_NETWORK; }
/* Objects are created so setup code proceeds; any transfer fails as unplugged. */
static ABI int32_t http_object(void) { return new_id(); }
static ABI int32_t http_epoll(int32_t ctx,void **handle) {
    (void)ctx;
    if (!handle) return (int32_t)0x80431077; /* HTTP INVALID_VALUE */
    *handle=(void *)(uintptr_t)(0x100+new_id()); return 0;
}
static ABI int32_t http_wait(void *handle,void *events,int32_t max,int64_t timeout) {
    (void)handle; (void)events; (void)max;
#ifdef _WIN32
    if (timeout>0) compat_sleep_ns((uint64_t)timeout*1000);
#else
    if (timeout>0) { struct timespec t={timeout/1000000,(timeout%1000000)*1000}; nanosleep(&t,NULL); }
#endif
    return 0; /* no events: nothing is in flight */
}

/* ---- NP (PSN): signed out ---- */
static ABI int32_t np_state(int32_t user,int32_t *state) {
    if (!state) return NP_INVALID_ARGUMENT;
    (void)user; *state=1; /* SIGNED_OUT */
    return 0;
}
static ABI int32_t np_signed_out(void) { return NP_SIGNED_OUT; }
static ABI int32_t np_register(void *cb,void *arg) { (void)cb; (void)arg; return new_id(); }
static ABI void np_register_void(void *cb,void *arg) { (void)cb; (void)arg; }
static ABI int32_t np_request(const void *param) { (void)param; return new_id(); }
static ABI int32_t np_request_ctx(int32_t ctx,const void *param) { (void)ctx; (void)param; return new_id(); }
static ABI int32_t np_poll(int32_t request,int32_t *result) { (void)request; if (result) *result=NP_SIGNED_OUT; return 0; }
static ABI int32_t np_compare(const void *a,const void *b) {
    if (!a || !b) return NP_INVALID_ARGUMENT;
    return memcmp(a,b,16) ? (int32_t)0x80550609 : 0; /* NP_UTIL NOT_MATCH */
}

/* ---- Voice chat: ports exist, carry no audio ---- */
static ABI int32_t voice_port(void *param,uint32_t *port) { (void)param; if (!port) return (int32_t)0x8029000b; *port=(uint32_t)new_id(); return 0; }
static ABI int32_t voice_read(uint32_t port,void *data,uint32_t *size) { (void)port; (void)data; if (size) *size=0; return 0; }
static ABI int32_t voice_write(uint32_t port,const void *data,uint32_t *size) { (void)port; (void)data; (void)size; return 0; }
static ABI int32_t voice_info(uint32_t port,uint32_t *info) {
    (void)port;
    if (!info) return (int32_t)0x8029000b;
    memset(info,0,40); /* type, state=unconnected, no bytes available */
    return 0;
}

/* ---- Common dialogs: nothing is displayed; an opened dialog finishes. ---- */
typedef struct { const char *name; int initialized, status; } Dialog;
static Dialog dialogs[]={{"CommonDialog",0,0},{"MsgDialog",0,0},{"SaveDataDialog",0,0},
                         {"NpProfileDialog",0,0},{"NpCommerceDialog",0,0},{"ImeDialog",0,0},
                         {"ErrorDialog",0,0}};
static int common_initialized __attribute__((unused));
static ABI int32_t common_init(void) { common_initialized=1; return 0; }
static int32_t dialog_init(int i) {
    if (dialogs[i].initialized) return (int32_t)0x80B80004;
    dialogs[i].initialized=1; dialogs[i].status=1; return 0;
}
static int32_t dialog_open(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s opened; completed immediately (no dialog UI yet)\n",dialogs[i].name);
    dialogs[i].status=3; return 0;
}
static int32_t dialog_status(int i) { return dialogs[i].status; }
static int32_t dialog_term(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    dialogs[i].initialized=0; dialogs[i].status=0; return 0;
}
#define DIALOG(tag,i) \
    static ABI int32_t tag##_init(void) { return dialog_init(i); } \
    static ABI int32_t tag##_open(const void *p) { (void)p; return dialog_open(i); } \
    static ABI int32_t tag##_status(void) { return dialog_status(i); } \
    static ABI int32_t tag##_term(void) { return dialog_term(i); }
DIALOG(profile,3) DIALOG(commerce,4)
/* SaveDataDialog. The list mode (pick the save to write, load or delete) is shown on screen by
 * the overlay (bbgpu_save_list_*) and stays running until a save is chosen or the list is left;
 * the other modes (messages, progress bars): see save_message below.
 * OrbisSaveDataDialogParam: base param (48 bytes), size, mode, dispType, then pointers to the
 * animation, items, user message, system message, error code and progress bar params, userData.
 * Items: user, titleId*, dirName*, dirNameNum, newItem*, focusPos, focusPosDirName*.
 * Result: mode, result (1 = cancelled), buttonId, dirName*, param*, userData. */
#define SAVE_LIST_MAX 128
static struct {
    int list, has_new, choice; /* choice: -1 open, -2 cancelled, else the item */
    int32_t mode, disp, user; void *user_data;
    int prompt, button, kind; unsigned seq; char dir[33]; /* a message; prompt: YES/NO on the overlay */
    uint32_t count; char names[SAVE_LIST_MAX][32];
    uint32_t shown; int map[SAVE_LIST_MAX]; /* listed saves: index into names (deleted ones hidden) */
} save_dialog;
int runtime_savedata_param(int32_t user, const char *dir, void *param);
void runtime_savedata_describe(int32_t user, const char *dir, char *out, size_t size, int64_t *mtime);
int runtime_savedata_remove(int32_t user, const char *dir);
int runtime_savedata_last_check(const char *dir, unsigned *seq);
int runtime_savedata_restored(const char *dir);
int runtime_savedata_quarantine(int32_t user, const char *dir, char *out, size_t size);
/* Shows save_dialog's items (the new save first when saving); `selected` < 0: by focusPos. */
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size);
static int save_list_show(int selected, uint32_t focus, const char *focus_dir) {
    static char lines[SAVE_LIST_MAX+1][400];
    static char icons[SAVE_LIST_MAX+1][720];
    const char *line_ptrs[SAVE_LIST_MAX+1];
    const char *icon_ptrs[SAVE_LIST_MAX+1];
    int n=0, latest=-1, oldest=-1, named=-1;
    int64_t latest_time=INT64_MIN, oldest_time=INT64_MAX;
    if (save_dialog.has_new) {
        snprintf(lines[n],sizeof(lines[n]),"%s","+  Nova grava\xc3\xa7\xc3\xa3o");
        icon_ptrs[n]=NULL;
        line_ptrs[n]=lines[n]; ++n;
    }
    save_dialog.shown=0;
    for (uint32_t i=0;i<save_dialog.count;++i) {
        /* The game keeps listing saves deleted from this list earlier: only existing ones. */
        static unsigned char param[1328];
        if (runtime_savedata_param(save_dialog.user,save_dialog.names[i],param)) continue;
        save_dialog.map[save_dialog.shown++]=(int)i;
        int64_t when=0;
        runtime_savedata_describe(save_dialog.user,save_dialog.names[i],lines[n],sizeof(lines[n]),&when);
        if (when>latest_time) { latest_time=when; latest=n; }
        if (when<oldest_time) { oldest_time=when; oldest=n; }
        if (focus_dir && !strncmp(focus_dir,save_dialog.names[i],32)) named=n;
        /* sotc: the save's picture next to its name, as in the PS4 list. */
        icon_ptrs[n]=runtime_savedata_icon(save_dialog.user,save_dialog.names[i],icons[n],sizeof(icons[n]))
                     ? NULL : icons[n];
        line_ptrs[n]=lines[n]; ++n;
    }
    const int first_data=save_dialog.has_new ? 1 : 0;
    if (selected<0) {
        switch (focus) {
        case 1: selected=n-1; break;                                  /* list tail */
        case 2: selected=first_data; break;                           /* first save */
        case 3: selected=n-1; break;                                  /* last save */
        case 4: selected=latest>=0 ? latest : first_data; break;      /* newest */
        case 5: selected=oldest>=0 ? oldest : first_data; break;      /* oldest */
        case 6: selected=named>=0 ? named : 0; break;                 /* by name */
        default: selected=0; break;                                   /* list head */
        }
    }
    const char *title=save_dialog.disp==1 ? "Gravar jogo  /  Save game"
                      : save_dialog.disp==2 ? "Carregar jogo  /  Load game" : "Apagar  /  Delete";
    bbgpu_save_list_icons(icon_ptrs,n);
    return n && bbgpu_save_list_open(title,line_ptrs,n,selected,first_data);
}
/* sotc: SaveDataDialog messages (every mode but the list). What Shadow of the Colossus opens
 * (EU 1.01 eboot, PS4SaveWorker state machines):
 *   PROGRESS_BAR (5)  load, save and restore progress                 -> completes at once
 *   USER_MSG (2) YES/NO "restore the backup?" (CheckBackupData found one)
 *                     YES -> RestoreBackupData; NO -> the next message
 *   USER_MSG (2) YES/NO "the data is corrupted" (no backup, or the restore was declined)
 *                     YES -> sceSaveDataDelete (save and backup); NO -> the load fails
 *   SYSTEM_MSG (3) OVERWRITE after an existing slot was picked: YES writes, NO goes back
 *   SYSTEM_MSG (3) NOSPACE_CONTINUABLE, ERROR_CODE (4): a save or load failed, answer ignored
 * The YES/NO messages are asked on the overlay with the game's own text. SOTC_SAVE_PROMPT=auto
 * (or no overlay) answers them alone: restore once per save and session (a broken backup would
 * loop), keep a corrupted save (SOTC_SAVE_CORRUPT=delete lets the game delete it). A save the
 * game calls corrupted is copied to <title>.quarantine first, whatever the answer. Everything
 * else completes with OK/YES and is logged with its type. */
enum { MSG_GENERIC, MSG_RESTORE, MSG_CORRUPTED };
static const char *const msg_kind_names[]={"yes/no","restore backup?","corrupted data"};
static unsigned save_answered_seq; /* CheckBackupData number of the last answered message */
static const char *save_sys_msg_name(uint32_t type) {
    switch (type) {
    case 1: return "NODATA"; case 2: return "CONFIRM"; case 3: return "OVERWRITE";
    case 4: return "NOSPACE"; case 5: return "PROGRESS"; case 6: return "FILE_CORRUPTED";
    case 7: return "FINISHED"; case 8: return "NOSPACE_CONTINUABLE";
    case 10: return "CORRUPTED_AND_DELETED"; case 11: return "CORRUPTED_AND_CREATED";
    case 13: return "CORRUPTED_AND_RESTORE"; case 14: return "TOTAL_SIZE_EXCEEDED";
    default: return "unknown";
    }
}
static const char *save_error_name(uint32_t code) {
    switch (code) {
    case 0x809F0003: return "BUSY"; case 0x809F0004: return "NOT_MOUNTED";
    case 0x809F0007: return "EXISTS"; case 0x809F0008: return "NOT_FOUND";
    case 0x809F000A: return "NO_SPACE_FS"; case 0x809F000B: return "INTERNAL";
    case 0x809F000C: return "MOUNT_FULL"; case 0x809F000D: return "BAD_MOUNTED";
    case 0x809F000E: return "FILE_NOT_FOUND"; case 0x809F000F: return "BROKEN";
    default: return "";
    }
}
/* The game's message text on one log line. */
static const char *one_line(const char *text, char *out, size_t size) {
    size_t n=0;
    for (;text && text[n] && n+1<size;++n) out[n]=text[n]=='\n' || text[n]=='\r' ? ' ' : text[n];
    out[n]=0;
    return out;
}
static void save_answer(int yes, const char *how) {
    save_dialog.button=yes ? 1 : 2; /* YES / NO */
    save_dialog.prompt=0; dialogs[2].status=3;
    if (save_dialog.kind!=MSG_GENERIC) save_answered_seq=save_dialog.seq;
    printf("Runtime: SaveDataDialog YES/NO (%s) '%s' -> %s (%s)\n",msg_kind_names[save_dialog.kind],
           save_dialog.dir,yes ? "YES" : "NO",how);
}
static void save_yes_no(const char *msg, const char *disp_name) {
    char text[240];
    unsigned seq=0;
    const int check=save_dialog.dir[0] ? runtime_savedata_last_check(save_dialog.dir,&seq) : -1;
    save_dialog.seq=seq;
    save_dialog.kind=check<0 ? MSG_GENERIC : check==1 && seq!=save_answered_seq ? MSG_RESTORE : MSG_CORRUPTED;
    printf("Runtime: SaveDataDialog USER_MSG YES/NO (%s, %s) '%s' \"%s\"\n",msg_kind_names[save_dialog.kind],
           disp_name,save_dialog.dir,one_line(msg,text,sizeof(text)));
    char kept[700]="";
    int copied=-1;
    if (save_dialog.kind==MSG_CORRUPTED) {
        copied=runtime_savedata_quarantine(save_dialog.user,save_dialog.dir,kept,sizeof(kept));
        if (copied) fprintf(stderr,"Runtime: could not copy the corrupted save '%s' aside\n",save_dialog.dir);
        else printf("Runtime: corrupted save '%s' copied to %s\n",save_dialog.dir,kept);
    }
    const char *corrupt=getenv("SOTC_SAVE_CORRUPT");
    const int yes=save_dialog.kind==MSG_RESTORE ? !runtime_savedata_restored(save_dialog.dir)
                 : save_dialog.kind==MSG_CORRUPTED ? !copied && corrupt && !strcmp(corrupt,"delete")
                 : 1;
    const char *ask=getenv("SOTC_SAVE_PROMPT");
    if (!ask || strcmp(ask,"auto")) {
        static char title[1400];
        const char *fallback=save_dialog.kind==MSG_RESTORE ? "Restaurar o backup deste save?"
                           : save_dialog.kind==MSG_CORRUPTED ? "Os dados deste save est\xc3\xa3o corrompidos. Apagar?"
                           : "Continuar?";
        int n=snprintf(title,sizeof(title),"%s",msg && *msg ? msg : fallback);
        if (n<0 || (size_t)n>=sizeof(title)) n=0;
        if (save_dialog.kind==MSG_CORRUPTED && !copied)
            snprintf(title+n,sizeof(title)-n,"\n\nUma c\xc3\xb3pia foi guardada em:\n%s",kept);
        else if (save_dialog.kind==MSG_CORRUPTED)
            snprintf(title+n,sizeof(title)-n,"%s","\n\nN\xc3\xa3o foi poss\xc3\xadvel guardar uma c\xc3\xb3pia: Sim apaga o save.");
        const char *const choices[2]={"Sim  /  Yes","N\xc3\xa3o  /  No"};
        if (bbgpu_save_list_open(title,choices,2,yes ? 0 : 1,-1)) {
            save_dialog.prompt=1; dialogs[2].status=2; /* running until answered (save_status) */
            return;
        }
    }
    save_answer(yes,"auto");
}
/* OrbisSaveDataDialogParam pointers: items +0x48 (user, titleId*, dirName* +0x10, dirNameNum
 * +0x18), userMsg +0x50 (buttonType, msgType, msg* +8), sysMsg +0x58 (type, value +8),
 * errorCode +0x60, progressBar +0x68 (barType, msg* +8, sysMsgType +0x10). */
static void save_message(const unsigned char *b, int32_t mode, int32_t disp) {
    const char *disp_name=disp==1 ? "save" : disp==2 ? "load" : disp==3 ? "delete" : "?";
    const unsigned char *items, *user_msg, *sys_msg, *err_msg, *progress;
    memcpy(&items,b+0x48,8); memcpy(&user_msg,b+0x50,8); memcpy(&sys_msg,b+0x58,8);
    memcpy(&err_msg,b+0x60,8); memcpy(&progress,b+0x68,8);
    save_dialog.dir[0]=0; save_dialog.kind=MSG_GENERIC;
    if (items) {
        const char *dirs; memcpy(&dirs,items+0x10,8);
        uint32_t count; memcpy(&count,items+0x18,4);
        memcpy(&save_dialog.user,items,4);
        if (dirs && count) snprintf(save_dialog.dir,sizeof(save_dialog.dir),"%.32s",dirs);
    }
    dialogs[2].status=3;
    char text[240];
    if (mode==2 && user_msg) {
        uint32_t buttons; memcpy(&buttons,user_msg,4);
        const char *msg; memcpy(&msg,user_msg+8,8);
        if (buttons==1 || buttons==3) { save_yes_no(msg,disp_name); return; } /* YES/NO, OK/CANCEL */
        printf("Runtime: SaveDataDialog USER_MSG %s (%s) '%s' \"%s\" -> OK\n",buttons==2 ? "no buttons" : "OK",
               disp_name,save_dialog.dir,one_line(msg,text,sizeof(text)));
        return;
    }
    if (mode==3 && sys_msg) {
        uint32_t type; memcpy(&type,sys_msg,4);
        uint64_t value; memcpy(&value,sys_msg+8,8);
        printf("Runtime: SaveDataDialog SYSTEM_MSG %s (%u, %s) '%s' value=%llu -> %s\n",save_sys_msg_name(type),
               (unsigned)type,disp_name,save_dialog.dir,(unsigned long long)value,type==2 || type==3 ? "YES" : "OK");
        if (type==4 || type==8 || type==14)
            fprintf(stderr,"Runtime: the game found no space for save data (%llu blocks of 32 KiB needed): nothing was saved\n",
                    (unsigned long long)value);
        else if (type!=2 && type!=3)
            fprintf(stderr,"Runtime: SaveDataDialog system message %u answered OK unseen (not one SotC uses)\n",(unsigned)type);
        return;
    }
    if (mode==4 && err_msg) {
        uint32_t code; memcpy(&code,err_msg,4);
        printf("Runtime: SaveDataDialog ERROR_CODE 0x%x %s (%s) '%s' -> OK\n",(unsigned)code,save_error_name(code),
               disp_name,save_dialog.dir);
        return;
    }
    if (mode==5) {
        uint32_t type=0; if (progress) memcpy(&type,progress+0x10,4);
        printf("Runtime: SaveDataDialog PROGRESS_BAR %s (%s) '%s' -> completed\n",
               type==2 ? "RESTORE" : type==1 ? "PROGRESS" : "custom text",disp_name,save_dialog.dir);
        return;
    }
    printf("Runtime: SaveDataDialog mode=%d (%s) '%s' -> completed\n",mode,disp_name,save_dialog.dir);
}
static ABI int32_t save_init(void) { return dialog_init(2); }
static ABI int32_t save_open(const void *p) {
    if (!dialogs[2].initialized) return DIALOG_NOT_INITIALIZED;
    if (!p) return (int32_t)0x80B80006;
    const unsigned char *b=p;
    int32_t mode, disp; memcpy(&mode,b+0x34,4); memcpy(&disp,b+0x38,4);
    const unsigned char *items; memcpy(&items,b+0x48,8);
    memcpy(&save_dialog.user_data,b+0x70,8);
    save_dialog.mode=mode; save_dialog.list=0; save_dialog.prompt=0; save_dialog.button=1;
    if (mode==1 && items) {
        int32_t user; memcpy(&user,items,4);
        const char *dirs; memcpy(&dirs,items+0x10,8);
        uint32_t count; memcpy(&count,items+0x18,4);
        const void *new_item; memcpy(&new_item,items+0x20,8);
        uint32_t focus; memcpy(&focus,items+0x28,4);
        const char *focus_dir; memcpy(&focus_dir,items+0x30,8);
        if (!dirs) count=0;
        if (count>SAVE_LIST_MAX) count=SAVE_LIST_MAX;
        save_dialog.has_new=disp==1 && new_item;
        save_dialog.count=count; save_dialog.disp=disp; save_dialog.user=user;
        for (uint32_t i=0;i<count;++i) { memcpy(save_dialog.names[i],dirs+i*32,32); save_dialog.names[i][31]=0; }
        const int n=(int)count+(save_dialog.has_new ? 1 : 0);
        if (save_list_show(-1,focus,focus_dir)) {
            save_dialog.list=1; save_dialog.choice=-1;
            dialogs[2].status=2; /* running */
            printf("Runtime: SaveDataDialog list (%s): %d item(s)\n",disp==1 ? "save" : disp==2 ? "load" : "delete",n);
            return 0;
        }
        /* sotc: nothing to show (or the overlay failed): cancelled. Completing with OK and no
         * item made the game mount a garbage name (NOT_FOUND). */
        save_dialog.list=1; save_dialog.choice=-2;
        dialogs[2].status=3;
        printf("Runtime: SaveDataDialog list (%s): nothing to show, cancelled\n",disp==1 ? "save" : disp==2 ? "load" : "delete");
        return 0;
    }
    save_message(b,mode,disp);
    return 0;
}
static ABI int32_t save_status(void) {
    if (save_dialog.prompt && dialogs[2].status==2) {
        const int r=bbgpu_save_list_poll(); /* 0 Sim, 1 Nao, -2 Esc (= No) */
        if (r!=-1) save_answer(r==0,"asked");
        return dialogs[2].status;
    }
    if (save_dialog.list && dialogs[2].status==2) {
        const int r=bbgpu_save_list_poll();
        if (r<=-100) { /* delete item -100-r, then show the list again */
            const int item=-100-r, shown=item-(save_dialog.has_new ? 1 : 0);
            if (shown>=0 && (uint32_t)shown<save_dialog.shown) {
                const int index=save_dialog.map[shown];
                runtime_savedata_remove(save_dialog.user,save_dialog.names[index]);
                memmove(save_dialog.names[index],save_dialog.names[index+1],
                        (save_dialog.count-index-1)*sizeof(save_dialog.names[0]));
                --save_dialog.count;
            }
            const int left=(int)save_dialog.shown-1+(save_dialog.has_new ? 1 : 0);
            if (save_list_show(item<left ? item : left-1,0,NULL)) return dialogs[2].status;
            save_dialog.choice=-2; dialogs[2].status=3; /* nothing left to show */
            return dialogs[2].status;
        }
        if (r!=-1) {
            save_dialog.choice=r; dialogs[2].status=3;
            printf("Runtime: SaveDataDialog list %s\n",r==-2 ? "cancelled" : "item chosen");
        }
    }
    return dialogs[2].status;
}
static ABI int32_t save_close(void) {
    if (save_dialog.prompt && dialogs[2].status==2) { bbgpu_save_list_close(); save_answer(0,"closed by the game"); }
    if (save_dialog.list && dialogs[2].status==2) { bbgpu_save_list_close(); save_dialog.choice=-2; dialogs[2].status=3; }
    return 0;
}
static ABI int32_t save_term(void) {
    if ((save_dialog.list || save_dialog.prompt) && dialogs[2].status==2) bbgpu_save_list_close();
    save_dialog.list=0; save_dialog.prompt=0;
    return dialog_term(2);
}
static ABI int32_t save_result(unsigned char *result) {
    if (!result) return (int32_t)0x80B80006;
    int32_t mode=save_dialog.mode, res=0, button=save_dialog.list ? 1 : save_dialog.button;
    char *dir; memcpy(&dir,result+0x10,8);
    void *param; memcpy(&param,result+0x18,8);
    if (save_dialog.list) {
        if (save_dialog.choice<0) { res=1; button=0; if (dir) memset(dir,0,32); } /* USER_CANCELED */
        else {
            const int shown=save_dialog.choice-(save_dialog.has_new ? 1 : 0);
            const int index=shown>=0 && (uint32_t)shown<save_dialog.shown ? save_dialog.map[shown] : -1;
            if (index<0) {                                         /* the new save */
                if (dir) memset(dir,0,32);
                if (param) memset(param,0,1328);
            } else {
                if (dir) memcpy(dir,save_dialog.names[index],32);
                if (param && runtime_savedata_param(save_dialog.user,save_dialog.names[index],param)) memset(param,0,1328);
            }
        }
    }
    memcpy(result,&mode,4); memcpy(result+4,&res,4); memcpy(result+8,&button,4);
    memcpy(result+0x20,&save_dialog.user_data,8);
    return 0;
}
static ABI int32_t profile_result(void *result) { if (result) memset(result,0,4); return 0; }
/* sotc: MsgDialog and ErrorDialog complete at once with OK and log what was asked. SotC opens
 * one MsgDialog: USER_MSG with an OK button, the controller-disconnected notice
 * (TCR_CONTROLLER_DISCONNECT), and waits for OK or for the pad to return; its ErrorDialog
 * wrapper is never called.
 * OrbisMsgDialogParam: base (48), size, mode (+0x38: 1 user, 2 progress, 3 system), user message*
 * (+0x40: buttonType, msg* +8), progress bar* (+0x48), system message* (+0x50: type).
 * Results start with mode, result, buttonId (1 = OK/YES). */
static int32_t msg_mode;
static ABI int32_t msg_init(void) { return dialog_init(1); }
static ABI int32_t msg_open(const void *p) {
    if (!dialogs[1].initialized) return DIALOG_NOT_INITIALIZED;
    if (!p) return (int32_t)0x80B80006;
    const unsigned char *b=p, *user_msg, *sys_msg;
    memcpy(&msg_mode,b+0x38,4); memcpy(&user_msg,b+0x40,8); memcpy(&sys_msg,b+0x50,8);
    if (msg_mode==1 && user_msg) {
        static const char *const buttons[]={"OK","YES/NO","no buttons","OK/CANCEL","?","WAIT","WAIT/CANCEL",
                                            "YES/NO (focus NO)","OK/CANCEL (focus CANCEL)","two buttons"};
        uint32_t type; memcpy(&type,user_msg,4);
        const char *msg; memcpy(&msg,user_msg+8,8);
        char text[240];
        printf("Runtime: MsgDialog USER_MSG %s \"%s\" -> OK\n",type<10 ? buttons[type] : "?",one_line(msg,text,sizeof(text)));
    } else if (msg_mode==3 && sys_msg) {
        uint32_t type; memcpy(&type,sys_msg,4);
        printf("Runtime: MsgDialog SYSTEM_MSG %u -> OK\n",(unsigned)type);
    } else printf("Runtime: MsgDialog mode %d -> completed\n",msg_mode);
    dialogs[1].status=3; return 0;
}
static ABI int32_t msg_status(void) { return dialog_status(1); }
static ABI int32_t msg_term(void) { return dialog_term(1); }
static ABI int32_t msg_result(int32_t *result) {
    if (!result) return (int32_t)0x80B80006;
    result[0]=msg_mode; result[1]=0; result[2]=1;
    return 0;
}
/* OrbisErrorDialogParam: size, errorCode, userId, reserved. */
static ABI int32_t error_init(void) { return dialog_init(6); }
static ABI int32_t error_open(const int32_t *p) {
    if (!dialogs[6].initialized) return DIALOG_NOT_INITIALIZED;
    if (!p) return (int32_t)0x80B80006;
    printf("Runtime: ErrorDialog error 0x%x (user %d) -> closed\n",(unsigned)p[1],p[2]);
    dialogs[6].status=3; return 0;
}
static ABI int32_t error_status(void) { return dialog_status(6); }
static ABI int32_t error_term(void) { return dialog_term(6); }
static ABI int32_t dialog_close(void) { return 0; }
static ABI int32_t save_ready(void) { return dialogs[2].initialized; }
static ABI int32_t save_progress(int32_t target, uint32_t rate) { (void)target; (void)rate; return 0; }
static ABI int32_t common_is_used(void) { return 0; }
/* ImeDialog: text typed on the keyboard into the game window (title bar shows it).
 * OrbisImeDialogParam: user, type, languages(8), enter label, method, filter,
 * option, max length, char16 buffer, position, alignment, placeholder, title. */
typedef struct {
    int32_t user; uint32_t type; uint64_t languages; uint32_t enter_label, input_method;
    void *filter; uint32_t option, max_length; uint16_t *buffer;
    float x, y; uint32_t halign, valign; const uint16_t *placeholder, *title; int8_t reserved[16];
} ImeParam;
static struct { int running, finished, end_status; uint16_t *buffer; uint32_t max_length; } ime;
static size_t utf16_to_utf8(const uint16_t *in, size_t limit, char *out, size_t size) {
    size_t n=0;
    for (size_t i=0; in && i<limit && in[i] && n+4<size; ++i) {
        uint32_t c=in[i];
        if (c>=0xD800 && c<0xDC00 && i+1<limit && in[i+1]>=0xDC00 && in[i+1]<0xE000) { c=0x10000+((c-0xD800)<<10)+(in[i+1]-0xDC00); ++i; }
        if (c<0x80) out[n++]=(char)c;
        else if (c<0x800) { out[n++]=(char)(0xC0|c>>6); out[n++]=(char)(0x80|(c&63)); }
        else if (c<0x10000) { out[n++]=(char)(0xE0|c>>12); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
        else { out[n++]=(char)(0xF0|c>>18); out[n++]=(char)(0x80|((c>>12)&63)); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
    }
    out[n]=0; return n;
}
static void utf8_to_utf16(const char *in, uint16_t *out, uint32_t max) {
    uint32_t n=0;
    for (const unsigned char *p=(const unsigned char *)in; *p && n<max;) {
        uint32_t c; int extra;
        if (*p<0x80) { c=*p; extra=0; } else if ((*p&0xE0)==0xC0) { c=*p&31; extra=1; }
        else if ((*p&0xF0)==0xE0) { c=*p&15; extra=2; } else { c=*p&7; extra=3; }
        ++p;
        for (int k=0;k<extra && (*p&0xC0)==0x80;++k) c=(c<<6)|(*p++&63);
        if (c>=0x10000) { if (n+2>max) break; c-=0x10000; out[n++]=(uint16_t)(0xD800+(c>>10)); out[n++]=(uint16_t)(0xDC00+(c&1023)); }
        else out[n++]=(uint16_t)c;
    }
    out[n<max ? n : max]=0;
}
static void ime_complete(int end_status, const char *text) {
    if (!end_status && ime.buffer && ime.max_length) utf8_to_utf16(text,ime.buffer,ime.max_length);
    ime.end_status=end_status; ime.finished=1; ime.running=0;
    printf("Runtime: ImeDialog %s%s%s\n",end_status ? "cancelled" : "text: ",end_status ? "" : text,"");
}
static ABI int32_t ime_init(const ImeParam *param, const void *extended) {
    (void)extended;
    if (!param || !param->buffer || !param->max_length) return (int32_t)0x80BC0004; /* IME INVALID_ADDRESS */
    if (ime.running) return (int32_t)0x80BC0003;                                  /* BUSY */
    memset(&ime,0,sizeof(ime));
    ime.buffer=param->buffer; ime.max_length=param->max_length; ime.running=1;
    char initial[512], prompt[256];
    utf16_to_utf8(param->buffer,param->max_length,initial,sizeof(initial));
    utf16_to_utf8(param->title,128,prompt,sizeof(prompt));
    const char *preset=getenv("BB_IME_TEXT");
    if (preset) { ime_complete(0,preset); return 0; }
    /* An empty field starts with the player name (launcher) or "Hunter": a controller alone
     * can accept it (the port has no on-screen keyboard). */
    const char *name=getenv("BB_USER_NAME");
    const char *start=initial[0] ? initial : name && *name ? name : "Hunter";
    if (!bbgpu_text_input_begin(start,prompt[0] ? prompt : "Text")) ime_complete(0,start);
    else printf("Runtime: ImeDialog opened: shown on screen; keyboard Enter or Cross accepts, Esc or Circle cancels\n");
    return 0;
}
static ABI int32_t ime_status(void) {
    if (ime.running) {
        char text[512];
        int state=bbgpu_text_input_poll(text,sizeof(text));
        if (state) ime_complete(state==1 ? 0 : 1,text);
    }
    return ime.running ? 1 : ime.finished ? 2 : 0; /* Running / Finished / None */
}
static ABI int32_t ime_result(uint32_t *result) {
    if (!ime.finished) return (int32_t)0x80BC0101; /* DIALOG NOT_FINISHED */
    if (result) *result=(uint32_t)ime.end_status;
    return 0;
}
static ABI int32_t ime_term(void) { memset(&ime,0,sizeof(ime)); return 0; }

/* ---- Trophies: kept locally (runtime_trophy.c), announced on screen ---- */
static ABI int32_t trophy_context(int32_t *ctx,int32_t user,uint32_t label,uint64_t options) {
    (void)user; (void)label; (void)options;
    if (!ctx) return TROPHY_INVALID;
    *ctx=new_id(); return 0;
}
static ABI int32_t trophy_handle(int32_t *handle) { if (!handle) return TROPHY_INVALID; *handle=new_id(); return 0; }
static ABI int32_t trophy_register(int32_t ctx,int32_t handle,uint64_t options) {
    (void)ctx; (void)handle; (void)options;
    runtime_trophy_refresh(); /* sotc: the record and the names, for the in-game menu */
    return 0;
}
static ABI int32_t trophy_unlock(int32_t ctx,int32_t handle,int32_t id,int32_t *platinum) {
    (void)ctx; (void)handle;
    printf("Runtime: trophy %d unlocked\n",id);
    const int plat=runtime_trophy_unlock(id);
    if (platinum) *platinum=plat; /* -1: SCE_NP_TROPHY_INVALID_TROPHY_ID */
    return 0;
}
static ABI int32_t trophy_game_info(int32_t ctx,int32_t handle,void *details,void *data) {
    (void)ctx; (void)handle;
    if (details) { uint64_t size; memcpy(&size,details,8); memset((char *)details+8,0,size>8 && size<4096 ? size-8 : 0); }
    if (data) { uint64_t size; memcpy(&size,data,8); memset((char *)data+8,0,size>8 && size<4096 ? size-8 : 0); }
    return 0;
}
static ABI int32_t trophy_info(int32_t ctx,int32_t handle,int32_t id,void *details,void *data) {
    (void)id; return trophy_game_info(ctx,handle,details,data);
}

/* ---- PlayGo: fully installed package ---- */
static int playgo_handle, playgo_chunks=-1;
static ABI int32_t playgo_init(const void *params) {
    (void)params;
    int fd=(int)runtime_file_open("/app0/sce_sys/playgo-chunk.dat",0,0);
    unsigned char header[12];
    playgo_chunks=1;
    if (fd>=0) {
        if (runtime_file_read(fd,header,sizeof(header))==sizeof(header)) playgo_chunks=header[10]|header[11]<<8;
        runtime_file_close(fd);
    }
    printf("Runtime: PlayGo initialized; %d chunks, all installed locally\n",playgo_chunks);
    return 0;
}
static ABI int32_t playgo_open(int32_t *handle,const void *param) {
    (void)param;
    if (!handle) return PLAYGO_BAD_POINTER;
    playgo_handle=1; *handle=1; return 0;
}
static ABI int32_t playgo_chunk_ids(int32_t handle,uint16_t *ids,uint32_t count,uint32_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!out) return PLAYGO_BAD_POINTER;
    if (ids && !count) return PLAYGO_BAD_SIZE;
    if (!ids) { *out=(uint32_t)playgo_chunks; return 0; }
    uint32_t n=count<(uint32_t)playgo_chunks ? count : (uint32_t)playgo_chunks;
    for (uint32_t i=0;i<n;++i) ids[i]=(uint16_t)i;
    *out=n; return 0;
}
static ABI int32_t playgo_locus(int32_t handle,const uint16_t *ids,uint32_t count,int8_t *loci) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !loci) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) {
        if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
        loci[i]=3; /* LocalFast */
    }
    return 0;
}
static ABI int32_t playgo_speed(int32_t handle,int32_t speed) { (void)speed; return handle==playgo_handle && handle ? 0 : PLAYGO_BAD_HANDLE; }

/* ---- DiscMap: the game is fully installed, no disc bitmap exists ---- */
#define DISC_MAP_NO_BITMAP ((int32_t)0x81100004)
static ABI int32_t discmap_on_hdd(const char *path,int64_t offset,int64_t size,int32_t *result) {
    (void)path; (void)offset; (void)size; (void)result; return DISC_MAP_NO_BITMAP;
}
static ABI int32_t discmap_8a82(const char *path,int64_t offset,int64_t size,int32_t *flags,int32_t *r1,int32_t *r2) {
    (void)path; (void)offset; (void)size; (void)flags; (void)r1; (void)r2; return DISC_MAP_NO_BITMAP;
}

/* ---- Devices that are absent: mouse, microphone, voice chat ---- */
/* A mouse port opens but never reports a connected device. */
static ABI int32_t mouse_open(int32_t user,int32_t type,int32_t index,const void *param) { (void)user; (void)type; (void)index; (void)param; return new_id(); }
static ABI int32_t mouse_read(int32_t handle,unsigned char *data,int32_t count) {
    (void)handle;
    if (!data || count<1) return (int32_t)0x80DF0001;
    memset(data,0,40); return 1; /* timestamp 0, connected=false */
}
static ABI int32_t mouse_close(int32_t handle) { (void)handle; return 0; }
static ABI int32_t audio_in_open(void) { return AUDIO_IN_NOT_OPENED; }


static const RuntimeExport exports[]={
    {"sceUserServiceInitialize",user_initialize}, {"sceUserServiceTerminate",user_terminate},
    {"sceUserServiceGetInitialUser",user_initial}, {"sceUserServiceGetLoginUserIdList",user_list},
    {"sceUserServiceGetUserName",user_name}, {"sceUserServiceGetEvent",user_event},
    {"sceSystemServiceParamGetInt",system_param}, {"sceSystemServiceGetStatus",system_status},
    {"sceSystemServiceReceiveEvent",system_event}, {"sceSystemServiceHideSplashScreen",hide_splash},
    {"sceSystemServiceLaunchWebBrowser",launch_browser},
    {"sceNetInit",net_init}, {"sceNetTerm",net_term}, {"sceNetErrnoLoc",net_errno_loc},
    {"sceNetPoolCreate",net_pool_create}, {"sceNetPoolDestroy",net_pool_destroy},
    {"sceNetEpollCreate",net_epoll_create}, {"sceNetEpollDestroy",net_epoll_destroy},
    {"sceNetResolverCreate",net_resolver_create}, {"sceNetResolverDestroy",net_resolver_destroy},
    {"sceNetHtons",net_htons}, {"sceNetNtohs",net_ntohs}, {"sceNetHtonl",net_htonl}, {"sceNetNtohl",net_ntohl},
    {"sceNetInetPton",net_pton}, {"sceNetInetNtop",net_ntop},
    {"sceNetSocket",net_unreachable}, {"sceNetConnect",net_unreachable}, {"sceNetBind",net_unreachable},
    {"sceNetListen",net_unreachable}, {"sceNetAccept",net_unreachable}, {"sceNetSend",net_unreachable},
    {"sceNetSendto",net_unreachable}, {"sceNetRecv",net_unreachable}, {"sceNetRecvfrom",net_unreachable},
    {"sceNetSetsockopt",net_unreachable}, {"sceNetGetsockopt",net_unreachable},
    {"sceNetGetsockname",net_unreachable}, {"sceNetShutdown",net_unreachable},
    {"sceNetSocketClose",net_unreachable}, {"sceNetSocketAbort",net_unreachable},
    {"sceNetEpollControl",net_unreachable}, {"sceNetEpollWait",net_unreachable}, {"sceNetEpollAbort",net_unreachable},
    {"sceNetResolverStartNtoa",net_unreachable}, {"sceNetResolverStartAton",net_unreachable},
    {"sceNetCtlGetState",netctl_state}, {"sceNetCtlGetInfo",netctl_info},
    {"sceNetCtlRegisterCallback",netctl_register}, {"sceNetCtlCheckCallback",netctl_check},
    {"sceNetCtlUnregisterCallback",netctl_unregister}, {"sceNetCtlGetNatInfo",netctl_nat},
    {"sceSslInit",lib_init_id}, {"sceSslTerm",ok_void},
    {"sceHttpInit",lib_init_id}, {"sceHttpTerm",ok_void},
    {"sceHttpCreateTemplate",http_object}, {"sceHttpDeleteTemplate",ok_void},
    {"sceHttpCreateConnectionWithURL",http_object}, {"sceHttpCreateRequestWithURL",http_object},
    {"sceHttpSendRequest",http_fail}, {"sceHttpCreateEpoll",http_epoll},
    {"sceHttpSetNonblock",ok_void}, {"sceHttpSetConnectTimeOut",ok_void},
    {"sceHttpsEnableOption",ok_void}, {"sceHttpsDisableOption",ok_void},
    {"sceHttpAddRequestHeader",ok_void}, {"sceHttpSetRequestContentLength",ok_void},
    {"sceHttpDeleteConnection",ok_void}, {"sceHttpDeleteRequest",ok_void},
    {"sceHttpAbortWaitRequest",ok_void}, {"sceHttpDestroyEpoll",ok_void},
    {"sceHttpSetEpoll",ok_void}, {"sceHttpUnsetEpoll",ok_void}, {"sceHttpWaitRequest",http_wait},
    {"sceHttpGetStatusCode",http_fail}, {"sceHttpGetResponseContentLength",http_fail},
    {"sceHttpReadData",http_fail},
    {"sceNpGetState",np_state}, {"sceNpGetOnlineId",np_signed_out}, {"sceNpGetNpId",np_signed_out},
    {"sceNpRegisterStateCallback",np_register}, {"sceNpUnregisterStateCallback",ok_void},
    {"sceNpRegisterGamePresenceCallback",np_register_void}, {"sceNpRegisterPlusEventCallback",np_register},
    {"sceNpUnregisterPlusEventCallback",ok_void}, {"sceNpCheckCallback",ok_void},
    {"sceNpSetNpTitleId",ok_void}, {"sceNpNotifyPlusFeature",ok_void}, {"sceNpSetContentRestriction",ok_void},
    {"sceNpCreateAsyncRequest",np_request}, {"sceNpDeleteRequest",ok_void}, {"sceNpAbortRequest",ok_void},
    {"sceNpPollAsync",np_poll}, {"sceNpCheckNpAvailability",np_signed_out},
    {"sceNpGetParentalControlInfo",np_signed_out}, {"sceNpCheckPlus",np_signed_out},
    {"sceNpGetGamePresenceStatus",np_signed_out},
    {"sceNpCmpNpId",np_compare}, {"sceNpCmpOnlineId",np_compare},
    {"sceNpAuthCreateAsyncRequest",np_request}, {"sceNpAuthDeleteRequest",ok_void},
    {"sceNpAuthPollAsync",np_poll}, {"sceNpAuthGetAuthorizationCode",np_signed_out},
    {"sceNpLookupCreateTitleCtx",np_request}, {"sceNpLookupDeleteTitleCtx",ok_void},
    {"sceNpLookupCreateAsyncRequest",np_request_ctx}, {"sceNpLookupDeleteRequest",ok_void},
    {"sceNpLookupAbortRequest",ok_void}, {"sceNpLookupPollAsync",np_poll}, {"sceNpLookupNpId",np_signed_out},
    {"sceNpScoreCreateNpTitleCtx",np_request_ctx}, {"sceNpScoreDeleteNpTitleCtx",ok_void},
    {"sceNpScoreCreateRequest",np_request}, {"sceNpScoreDeleteRequest",ok_void}, {"sceNpScoreAbortRequest",ok_void},
    {"sceNpWebApiInitialize",lib_init_id}, {"sceNpWebApiTerminate",ok_void},
    {"sceNpWebApiCreateContext",np_signed_out},
    {"sceNpWebApiCreateRequest",np_signed_out}, {"sceNpWebApiSendRequest",np_signed_out},
    {"sceNpWebApiDeleteRequest",ok_void}, {"sceNpWebApiAbortRequest",ok_void},
    {"sceNpWebApiDeleteContext",ok_void}, {"sceNpWebApiReadData",np_signed_out},
    {"sceNpWebApiGetHttpStatusCode",np_signed_out}, {"sceNpWebApiGetHttpResponseHeaderValue",np_signed_out},
    {"sceNpWebApiGetHttpResponseHeaderValueLength",np_signed_out},
    {"sceNpWebApiCreatePushEventFilter",np_signed_out}, {"sceNpWebApiDeletePushEventFilter",ok_void},
    {"sceNpWebApiRegisterPushEventCallback",np_signed_out}, {"sceNpWebApiUnregisterPushEventCallback",ok_void},
    {"sceNpWebApiUtilityParseNpId",np_signed_out},
    {"sceNpMatching2ContextStart",np_signed_out}, {"sceNpMatching2ContextStop",ok_void},
    {"sceNpMatching2DestroyContext",ok_void},
    {"sceNpMatching2RegisterContextCallback",ok_void}, {"sceNpMatching2RegisterLobbyEventCallback",ok_void},
    {"sceNpMatching2RegisterRoomEventCallback",ok_void}, {"sceNpMatching2RegisterSignalingCallback",ok_void},
    {"sceNpMatching2SetDefaultRequestOptParam",ok_void},
    {"sceNpMatching2CreateJoinRoom",np_signed_out}, {"sceNpMatching2JoinRoom",np_signed_out},
    {"sceNpMatching2LeaveRoom",np_signed_out}, {"sceNpMatching2SearchRoom",np_signed_out},
    {"sceNpMatching2GetServerId",np_signed_out}, {"sceNpMatching2GetWorldInfoList",np_signed_out},
    {"sceNpMatching2GetLobbyInfoList",np_signed_out}, {"sceNpMatching2JoinLobby",np_signed_out},
    {"sceNpMatching2LeaveLobby",np_signed_out}, {"sceNpMatching2GrantRoomOwner",np_signed_out},
    {"sceNpMatching2KickoutRoomMember",np_signed_out}, {"sceNpMatching2SetRoomDataExternal",np_signed_out},
    {"sceNpMatching2SetRoomDataInternal",np_signed_out}, {"sceNpMatching2SetRoomMemberDataInternal",np_signed_out},
    {"sceNpMatching2SignalingGetConnectionStatus",np_signed_out}, {"sceNpMatching2SignalingGetPingInfo",np_signed_out},
    {"sceNpSignalingDeleteContext",ok_void}, {"sceNpSignalingActivateConnection",np_signed_out},
    {"sceNpSignalingDeactivateConnection",ok_void}, {"sceNpSignalingGetConnectionStatus",np_signed_out},
    {"sceNpScoreCensorComment",np_signed_out}, {"sceNpScoreSanitizeComment",np_signed_out},
    {"sceNpScoreGetBoardInfo",np_signed_out}, {"sceNpScoreGetGameData",np_signed_out},
    {"sceNpScoreGetRankingByNpIdPcId",np_signed_out}, {"sceNpScoreGetRankingByRange",np_signed_out},
    {"sceNpScoreRecordGameData",np_signed_out}, {"sceNpScoreRecordScore",np_signed_out},
    {"sceNpScoreSetPlayerCharacterId",ok_void},
    {"sceVoiceCreatePort",voice_port}, {"sceVoiceDeletePort",ok_void},
    {"sceVoiceConnectIPortToOPort",ok_void}, {"sceVoiceDisconnectIPortFromOPort",ok_void},
    {"sceVoiceStart",ok_void}, {"sceVoiceStop",ok_void}, {"sceVoiceGetPortInfo",voice_info},
    {"sceVoiceReadFromOPort",voice_read}, {"sceVoiceWriteToIPort",voice_write},
    {"sceAudioInInput",audio_in_open}, {"sceAudioInClose",audio_in_open},
    {"sceNpMatching2Initialize",ok_void}, {"sceNpMatching2Terminate",ok_void},
    {"sceNpMatching2CreateContext",np_signed_out},
    {"sceNpSignalingInitialize",ok_void}, {"sceNpSignalingTerminate",ok_void},
    {"sceNpSignalingCreateContext",np_signed_out},
    {"sceCommonDialogInitialize",common_init},
    {"sceMsgDialogInitialize",msg_init}, {"sceMsgDialogOpen",msg_open},
    {"sceMsgDialogUpdateStatus",msg_status}, {"sceMsgDialogTerminate",msg_term},
    {"sceSaveDataDialogInitialize",save_init}, {"sceSaveDataDialogOpen",save_open},
    {"sceSaveDataDialogUpdateStatus",save_status}, {"sceSaveDataDialogTerminate",save_term},
    {"sceSaveDataDialogGetStatus",save_status}, {"sceSaveDataDialogClose",save_close},
    {"sceSaveDataDialogGetResult",save_result}, {"sceSaveDataDialogIsReadyToDisplay",save_ready},
    {"sceSaveDataDialogProgressBarSetValue",save_progress},
    {"sceMsgDialogClose",dialog_close}, {"sceMsgDialogGetResult",msg_result},
    {"sceErrorDialogInitialize",error_init}, {"sceErrorDialogOpen",error_open},
    {"sceErrorDialogUpdateStatus",error_status}, {"sceErrorDialogTerminate",error_term},
    {"sceErrorDialogClose",dialog_close}, {"sceCommonDialogIsUsed",common_is_used},
    {"sceNpProfileDialogInitialize",profile_init}, {"sceNpProfileDialogOpen",profile_open},
    {"sceNpProfileDialogUpdateStatus",profile_status}, {"sceNpProfileDialogTerminate",profile_term},
    {"sceNpProfileDialogGetResult",profile_result},
    {"sceNpCommerceDialogInitialize",commerce_init}, {"sceNpCommerceDialogOpen",commerce_open},
    {"sceNpCommerceDialogUpdateStatus",commerce_status}, {"sceNpCommerceDialogTerminate",commerce_term},
    {"sceImeDialogInit",ime_init}, {"sceImeDialogGetStatus",ime_status}, {"sceImeDialogGetResult",ime_result},
    {"sceImeDialogTerm",ime_term}, {"sceImeDialogAbort",ime_term},
    {"sceNpTrophyCreateContext",trophy_context}, {"sceNpTrophyCreateHandle",trophy_handle},
    {"sceNpTrophyRegisterContext",trophy_register}, {"sceNpTrophyUnlockTrophy",trophy_unlock},
    {"sceNpTrophyGetGameInfo",trophy_game_info}, {"sceNpTrophyGetTrophyInfo",trophy_info},
    {"scePlayGoInitialize",playgo_init}, {"scePlayGoOpen",playgo_open}, {"scePlayGoGetChunkId",playgo_chunk_ids},
    {"scePlayGoGetLocus",playgo_locus}, {"scePlayGoSetInstallSpeed",playgo_speed},
    {"sceMouseInit",ok_void}, {"sceMouseOpen",mouse_open}, {"sceMouseRead",mouse_read}, {"sceMouseClose",mouse_close},
    {"sceAudioInOpen",audio_in_open},
    {"sceDiscMapIsRequestOnHDD",discmap_on_hdd}, {"sceDiscMap_8A828CAEE7EDD5E9",discmap_8a82},
    {"sceVoiceInit",ok_void}, {"sceVoiceEnd",ok_void},
};
uintptr_t runtime_services_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
