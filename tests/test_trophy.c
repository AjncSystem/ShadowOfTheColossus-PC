/* Local trophies (src/runtime_trophy.c): AES-128 against FIPS-197, the TRP reader and ESFM
 * decryption on a TRP built here, its pictures, the user's CSV list, the record file and the
 * platinum. Built by build.sh --test. */
#include "../src/runtime_trophy.c"

#include <assert.h>
#include <unistd.h>

static char user_dir[512];
const char *runtime_file_user_dir(void) { return user_dir; }

static char last_toast[600], last_icon[800];
static int toasts, list_rows, list_icons;
/* The card as "<grade>|<name or #id>|<detail>|<unlocked>/<total>". */
void bbgpu_trophy_toast(const BbTrophyToast *t, int duration_ms) {
    (void)duration_ms;
    char name[64];
    if (t->name) snprintf(name, sizeof(name), "%s", t->name);
    else snprintf(name, sizeof(name), "#%d", (int)t->id);
    snprintf(last_toast, sizeof(last_toast), "%c|%s|%s|%d/%d", t->grade ? t->grade : '-', name,
             t->detail ? t->detail : "", (int)t->unlocked, (int)t->total);
    snprintf(last_icon, sizeof(last_icon), "%s", t->icon ? t->icon : "");
    ++toasts;
}
void bbgpu_trophy_list(const BbTrophyRow *rows, int count, const char *game) {
    (void)game;
    list_rows = count;
    list_icons = 0;
    for (int i = 0; i < count; ++i) list_icons += rows[i].icon != NULL;
}

/* Forgets everything loaded, as at a restart. */
static void reset_state(void) {
    memset(unlocked_at, 0, sizeof(unlocked_at));
    clear_defs();
    for (int i = 0; i < TROPHY_MAX; ++i) {
        free(icon_path[i]);
        icon_path[i] = NULL;
    }
    loaded = 0;
}

static void check_aes(void) {
    /* FIPS-197 appendix C.1 */
    uint8_t key[16], plain[16], out[16], back[16];
    for (int i = 0; i < 16; ++i) { key[i] = (uint8_t)i; plain[i] = (uint8_t)(i * 0x11); }
    static const uint8_t expected[16] = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,
                                         0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
    AesKey k;
    aes_expand(&k, key);
    aes_encrypt_block(&k, plain, out);
    assert(!memcmp(out, expected, 16));
    aes_decrypt_block(&k, out, back);
    assert(!memcmp(back, plain, 16));
}

static void check_keys(void) {
    uint8_t key[16];
    assert(parse_key("00112233445566778899AABBCCDDEEFF\n", key) && key[0] == 0x00 && key[15] == 0xff);
    assert(parse_key("key: 00112233-44556677-8899aabb-ccddeeff", key) && key[4] == 0x44);
    assert(!parse_key("0011223344556677", key));
    assert(!parse_key("00112233445566778899AABBCCDDEEFF00", key)); /* 34 digits: not a key */
}

static void put_be(unsigned char *p, uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i, v >>= 8) p[i] = (unsigned char)v;
}

static void write_file(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(data, 1, size, f) == size);
    fclose(f);
}

static void check_game_files(void) {
    char base[] = "/tmp/trophy-test-XXXXXX";
    assert(mkdtemp(base));
    char path[700];
    snprintf(user_dir, sizeof(user_dir), "%s/user", base);
    mkdir(user_dir, 0755);
    snprintf(path, sizeof(path), "%s/game", base); mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/game/sce_sys", base); mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/game/sce_sys/trophy", base); mkdir(path, 0755);

    static const char npbind[] = "\x00\x00junk NPWR12345_00\x00\x00 more";
    snprintf(path, sizeof(path), "%s/game/sce_sys/npbind.dat", base);
    write_file(path, npbind, sizeof(npbind));

    const char *xml =
        "<!--Sce-Np-Trophy-Signature: x-->\n<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<trophyconf version=\"1.1\" platform=\"ps4\">\n<title-name>Test &amp; Game</title-name>\n"
        "<trophy id=\"000\" hidden=\"no\" ttype=\"P\" pid=\"-1\"><name>All</name><detail>Everything</detail></trophy>\n"
        "<trophy id=\"001\" hidden=\"no\" ttype=\"B\" pid=\"000\"><name>Caf&#233; &lt;one&gt;</name><detail>First</detail></trophy>\n"
        "<trophy id=\"002\" hidden=\"yes\" ttype=\"G\" pid=\"000\"><name>Two</name><detail>Second</detail></trophy>\n"
        "</trophyconf>\n";
    uint8_t trophy[16], comm[16] = "NPWR12345_00", esfm_key[16], iv[16];
    for (int i = 0; i < 16; ++i) { trophy[i] = (uint8_t)(0xa0 + i); iv[i] = (uint8_t)(7 * i); }
    AesKey k;
    aes_expand(&k, trophy);
    aes_encrypt_block(&k, comm, esfm_key);
    aes_expand(&k, esfm_key);
    const size_t plain = strlen(xml), body = (plain + 15) & ~(size_t)15;
    unsigned char *entry = calloc(1, 16 + body);
    memcpy(entry, iv, 16);
    uint8_t chain[16], block[16];
    memcpy(chain, iv, 16);
    for (size_t i = 0; i < body; i += 16) { /* CBC encryption, zero padded */
        memset(block, 0, 16);
        memcpy(block, xml + i, plain - i < 16 ? plain - i : 16);
        for (int j = 0; j < 16; ++j) block[j] ^= chain[j];
        aes_encrypt_block(&k, block, entry + 16 + i);
        memcpy(chain, entry + 16 + i, 16);
    }
    static const unsigned char png[16] = "\x89PNG\r\n\x1a\n-fake-";
    const size_t data_at = 0x60 + 2 * 0x40, png_at = data_at + 16 + body;
    const size_t trp_size = png_at + sizeof(png);
    unsigned char *trp = calloc(1, trp_size);
    put_be(trp, 0xDCA24D00u, 4);
    put_be(trp + 0x10, 2, 4);
    put_be(trp + 0x14, 0x40, 4);
    memcpy(trp + 0x60, "TROP.ESFM", 9);
    put_be(trp + 0x60 + 32, data_at, 8);
    put_be(trp + 0x60 + 40, 16 + body, 8);
    memcpy(trp + 0xa0, "TROP001.PNG", 11);
    put_be(trp + 0xa0 + 32, png_at, 8);
    put_be(trp + 0xa0 + 40, sizeof(png), 8);
    memcpy(trp + data_at, entry, 16 + body);
    memcpy(trp + png_at, png, sizeof(png));
    snprintf(path, sizeof(path), "%s/game/sce_sys/trophy/trophy00.trp", base);
    write_file(path, trp, trp_size);

    setenv("SOTC_TROPHY_KEY", "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf", 1);
    unsetenv("SOTC_UI_LANG");
    snprintf(path, sizeof(path), "%s/game", base);
    runtime_trophy_configure(path, "CUSA00000");
    runtime_trophy_refresh();
    assert(def_count == 3);
    assert(!strcmp(game_title, "Test & Game"));
    assert(!strcmp(find_def(1)->name, "Caf\xc3\xa9 <one>"));
    assert(find_def(2)->hidden && find_def(2)->grade == 'G' && find_def(0)->grade == 'P');
    assert(list_rows == 3 && list_icons == 1);
    assert(icon_path[1] && strstr(icon_path[1], "/trophies/icons/CUSA00000/TROP001.PNG"));
    {
        size_t n = 0;
        unsigned char *copy = read_file(icon_path[1], &n);
        assert(copy && n == sizeof(png) && !memcmp(copy, png, n));
        free(copy);
    }

    assert(runtime_trophy_unlock(1) == -1);
    assert(toasts == 1 && !strcmp(last_toast, "B|Caf\xc3\xa9 <one>|First|1/3"));
    assert(strstr(last_icon, "TROP001.PNG"));
    assert(runtime_trophy_unlock(1) == -1 && toasts == 1);       /* again: no second toast */
    assert(runtime_trophy_unlock(2) == 0);                        /* the last one brings the platinum */
    assert(toasts == 3 && !strcmp(last_toast, "P|All|Everything|3/3"));

    /* The record survives a restart. */
    reset_state();
    runtime_trophy_refresh();
    assert(unlocked_at[0] && unlocked_at[1] && unlocked_at[2]);
    assert(runtime_trophy_unlock(2) == -1 && toasts == 3);

    /* A replacement in custom/ wins over the game's picture, which is still extracted beside it. */
    {
        static const unsigned char mine[] = "\x89PNG mine";
        snprintf(path, sizeof(path), "%s/trophies/icons/CUSA00000/custom/TROP001.PNG", user_dir);
        write_file(path, mine, sizeof(mine));
        reset_state();
        runtime_trophy_refresh();
        assert(icon_path[1] && strstr(icon_path[1], "/custom/TROP001.PNG"));
        size_t n = 0;
        char game_copy[800];
        snprintf(game_copy, sizeof(game_copy), "%s/trophies/icons/CUSA00000/TROP001.PNG", user_dir);
        unsigned char *copy = read_file(game_copy, &n);
        assert(copy && n == sizeof(png) && !memcmp(copy, png, n));
        free(copy);
        copy = read_file(path, &n);
        assert(copy && n == sizeof(mine));   /* untouched */
        free(copy);
        remove(path);
    }

    /* A wrong key: recorded by number. */
    setenv("SOTC_TROPHY_KEY", "00000000000000000000000000000000", 1);
    reset_state();
    snprintf(path, sizeof(path), "%s/trophies/CUSA00000.txt", user_dir);
    remove(path);
    runtime_trophy_refresh();
    assert(def_count == 0);
    assert(runtime_trophy_unlock(5) == -1 && !strcmp(last_toast, "-|#5||1/0"));
    assert(icon_path[1]); /* the pictures need no key */

    /* No key and no TRP: the user's list (BOM, CRLF, quotes, the game language's columns) and
     * the user's own pictures. */
    unsetenv("SOTC_TROPHY_KEY");
    snprintf(path, sizeof(path), "%s/trophies/icons/CUSA00000/TROP001.PNG", user_dir);
    remove(path);
    snprintf(path, sizeof(path), "%s/trophies/icons/CUSA00000/custom.png", user_dir);
    write_file(path, png, sizeof(png));
    snprintf(path, sizeof(path), "%s/trophies/icons/CUSA00000/TROP002.PNG", user_dir);
    write_file(path, png, sizeof(png));
    static const char csv[] =
        "\xef\xbb\xbfID,Icone,Tipo,Nome_PT,Descricao_PT,Nome_EN,Descricao_EN\r\n"
        "000,TROP000.PNG,Platina,\"Todos\",\"Tudo\",\"All\",\"Everything\"\r\n"
        "001,custom.png,Bronze,\"Primeiro, \"\"um\"\"\",\"Faça algo\",\"First\",\"Do it\"\r\n"
        "\r\n"
        "002,TROP002.PNG,Ouro,\"Segundo\",\"\",\"Second\",\"Again\"\r\n"
        "x,bad,Ouro,ignored,,ignored,\r\n";
    snprintf(path, sizeof(path), "%s/trophy_list.csv", user_dir);
    write_file(path, csv, sizeof(csv) - 1);
    snprintf(path, sizeof(path), "%s/game/sce_sys/trophy/trophy00.trp", base);
    remove(path);
    snprintf(path, sizeof(path), "%s/trophies/CUSA00000.txt", user_dir);
    remove(path);
    setenv("BB_LANGUAGE", "15", 1); /* Portuguese (Brazil) */
    reset_state();
    runtime_trophy_refresh();
    assert(def_count == 3);
    assert(!strcmp(find_def(1)->name, "Primeiro, \"um\"") && !strcmp(find_def(1)->detail, "Fa\xc3\xa7" "a algo"));
    assert(find_def(0)->grade == 'P' && find_def(1)->grade == 'B' && find_def(2)->grade == 'G');
    assert(find_def(2)->detail == NULL);
    assert(icon_path[1] && strstr(icon_path[1], "custom.png"));
    assert(icon_path[2] && strstr(icon_path[2], "TROP002.PNG") && !icon_path[0]);
    assert(runtime_trophy_unlock(1) == -1 && strstr(last_toast, "B|Primeiro"));
    assert(runtime_trophy_unlock(2) == 0 && !strcmp(last_toast, "P|Todos|Tudo|3/3"));   /* platinum from the list */

    setenv("BB_LANGUAGE", "1", 1); /* English: the _EN columns */
    reset_state();
    runtime_trophy_refresh();
    assert(def_count == 3 && !strcmp(find_def(1)->name, "First") && !strcmp(find_def(2)->detail, "Again"));

    /* No list in user/: the one shipped next to the executable. */
    snprintf(exe_dir_override, sizeof(exe_dir_override), "%s/bin", base);
    mkdir(exe_dir_override, 0755);
    char shipped[700];
    snprintf(shipped, sizeof(shipped), "%s/trophy_list.csv", exe_dir_override);
    snprintf(path, sizeof(path), "%s/trophy_list.csv", user_dir);
    assert(rename(path, shipped) == 0);
    reset_state();
    runtime_trophy_refresh();
    assert(def_count == 3 && !strcmp(find_def(1)->name, "First"));
    /* The player's own list wins over the shipped one. */
    static const char mine[] = "ID,Name\n1,Mine\n";
    write_file(path, mine, sizeof(mine) - 1);
    reset_state();
    runtime_trophy_refresh();
    assert(def_count == 1 && !strcmp(find_def(1)->name, "Mine"));
    exe_dir_override[0] = 0;

    /* No list and no key: the project's own guide (packaging/sotc/trophy_guide.csv), every
     * trophy with how to earn it, in the port's language (SOTC_UI_LANG: English here); its #
     * notes are skipped. */
    remove(path);
    remove(shipped);
    setenv("SOTC_TROPHY_GUIDE", "packaging/sotc/trophy_guide.csv", 1);
    setenv("BB_LANGUAGE", "15", 1); /* the game's language does not pick the guide's */
    reset_state();
    runtime_trophy_refresh();
    assert(def_count == 38 && list_rows == 38);
    assert(find_def(0)->grade == 'P' && find_def(3)->grade == 'G' && find_def(6)->grade == 'S' && find_def(22)->grade == 'B');
    assert(!strcmp(find_def(22)->name, "1st colossus") && !strcmp(find_def(22)->detail, "Beat the 1st colossus."));
    assert(find_def(8)->hidden && find_def(37)->hidden && !find_def(22)->hidden);
    /* The player's list still wins over the guide. */
    write_file(path, mine, sizeof(mine) - 1);
    reset_state();
    runtime_trophy_refresh();
    assert(def_count == 1 && !strcmp(find_def(1)->name, "Mine"));
    remove(path);
    setenv("SOTC_TROPHY_GUIDE", "no-guide.csv", 1);
    unsetenv("BB_LANGUAGE");
    free(entry);
    free(trp);
}

int main(void) {
    /* No guide until the guide's own checks: the earlier ones expect no texts without a key. */
    setenv("SOTC_TROPHY_GUIDE", "no-guide.csv", 1);
    check_aes();
    check_keys();
    check_game_files();
    puts("trophy test passed");
    return 0;
}
