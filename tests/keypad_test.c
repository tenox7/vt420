/* keypad_test.c — numeric keypad, end to end: SDL key events in, the bytes the
 * firmware sends to the host out, in application and in numeric mode. Includes
 * sdl.c to call its static key handlers, so no window opens. */
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "host/sdl.c"

#define DIAG_STEPS 0x800000u
#define CHUNK      20000u /* steps between looks at the output file */
#define MAX_CHUNKS 200u
#define SETTLE     8u     /* chunks; enough for surplus bytes to show up */

typedef struct key_case {
    SDL_Scancode code;
    SDL_Keycode  sym;
    Uint16       mod;
    const char  *text; /* SDL_TEXTINPUT that the host sends with the key */
    const char  *app, *num;
} key_case;

static const key_case CASES[] = {
    { SDL_SCANCODE_KP_0, SDLK_KP_0, 0, "0", "\033Op", "0" },
    { SDL_SCANCODE_KP_1, SDLK_KP_1, 0, "1", "\033Oq", "1" },
    { SDL_SCANCODE_KP_2, SDLK_KP_2, 0, "2", "\033Or", "2" },
    { SDL_SCANCODE_KP_3, SDLK_KP_3, 0, "3", "\033Os", "3" },
    { SDL_SCANCODE_KP_4, SDLK_KP_4, 0, "4", "\033Ot", "4" },
    { SDL_SCANCODE_KP_5, SDLK_KP_5, 0, "5", "\033Ou", "5" },
    { SDL_SCANCODE_KP_6, SDLK_KP_6, 0, "6", "\033Ov", "6" },
    { SDL_SCANCODE_KP_7, SDLK_KP_7, 0, "7", "\033Ow", "7" },
    { SDL_SCANCODE_KP_8, SDLK_KP_8, 0, "8", "\033Ox", "8" },
    { SDL_SCANCODE_KP_9, SDLK_KP_9, 0, "9", "\033Oy", "9" },
    { SDL_SCANCODE_KP_PERIOD, SDLK_KP_PERIOD, 0, ".", "\033On", "." },
    { SDL_SCANCODE_KP_MINUS, SDLK_KP_MINUS, 0, "-", "\033Om", "-" },
    { SDL_SCANCODE_KP_PLUS, SDLK_KP_PLUS, 0, "+", "\033Ol", "," },
    { SDL_SCANCODE_KP_ENTER, SDLK_KP_ENTER, 0, NULL, "\033OM", "\r" },
    { SDL_SCANCODE_NUMLOCKCLEAR, SDLK_NUMLOCKCLEAR, 0, NULL, "\033OP", "\033OP" },
    { SDL_SCANCODE_KP_DIVIDE, SDLK_KP_DIVIDE, 0, "/", "\033OQ", "\033OQ" },
    { SDL_SCANCODE_KP_MULTIPLY, SDLK_KP_MULTIPLY, 0, "*", "\033OR", "\033OR" },
    { SDL_SCANCODE_KP_MULTIPLY, SDLK_KP_MULTIPLY, KMOD_LSHIFT, "*", "\033OS", "\033OS" },
    { SDL_SCANCODE_KP_EQUALS, SDLK_KP_EQUALS, 0, "=", "\033OS", "\033OS" },
    /* the main keyboard still types text after a keypad key */
    { SDL_SCANCODE_7, SDLK_7, 0, "7", "7", "7" },
    { SDL_SCANCODE_RETURN, SDLK_RETURN, 0, NULL, "\r", "\r" },
};
#define NCASES (sizeof CASES / sizeof CASES[0])

static vt420_system sys;
static char out_path[64];
static int  failures;

static size_t out_size(void)
{
    struct stat st;
    return stat(out_path, &st) == 0 ? (size_t)st.st_size : 0;
}

static void run_chunks(i8051_cpu *cpu, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t j = 0; j < CHUNK; j++)
            vt420_system_step(&sys, cpu);
        usleep(1000); /* the child process needs real time */
    }
}

static void press(const key_case *k)
{
    lk201_sender sender = lk201_get_sender(&sys.keyboard);
    SDL_KeyboardEvent ke;
    SDL_TextInputEvent te;

    memset(&ke, 0, sizeof ke);
    ke.keysym.scancode = k->code;
    ke.keysym.sym = k->sym;
    ke.keysym.mod = k->mod;
    handle_keydown(&ke, sender);
    if (k->text) {
        memset(&te, 0, sizeof te);
        snprintf(te.text, sizeof te.text, "%s", k->text);
        handle_textinput(&te, sender);
    }
}

static void check_keys(i8051_cpu *cpu, bool app)
{
    size_t off = 0;

    for (size_t i = 0; i < NCASES; i++) {
        const char *want = app ? CASES[i].app : CASES[i].num;
        size_t n = strlen(want), len = 0;
        char got[32] = { 0 };

        press(&CASES[i]);
        for (uint32_t c = 0; out_size() < off + n && c < MAX_CHUNKS; c++)
            run_chunks(cpu, 1);
        run_chunks(cpu, SETTLE);

        FILE *f = fopen(out_path, "rb");
        if (f) {
            fseek(f, (long)off, SEEK_SET);
            len = fread(got, 1, sizeof got - 1, f);
            fclose(f);
        }
        off += len;
        if (len != n || memcmp(got, want, n) != 0) {
            fprintf(stderr, "FAIL: %s mode, scancode %d: got", app ? "app" : "num",
                    (int)CASES[i].code);
            for (size_t j = 0; j < len; j++)
                fprintf(stderr, " %02X", (unsigned char)got[j]);
            fprintf(stderr, "\n");
            failures++;
        }
    }
}

static int run_mode(const uint8_t *rom, size_t rom_len, bool app)
{
    char cfg[256], err[128] = "";
    session_config comm1;
    i8051_cpu cpu;

    snprintf(out_path, sizeof out_path, "/tmp/vt420-keypad-%d-%d", (int)getpid(), app);
    unlink(out_path);
    snprintf(cfg, sizeof cfg, "exec 'stty raw -echo; printf \"\\033%s\"; exec cat > %s'",
             app ? "=" : ">", out_path);
    if (session_config_parse(cfg, &comm1, err, sizeof err) != 0) {
        fprintf(stderr, "FAIL: session config: %s\n", err);
        return -1;
    }
    int rc = vt420_system_new(&sys, rom, (uint32_t)rom_len, NULL, &comm1, NULL);
    session_config_free(&comm1);
    if (rc != 0) {
        fprintf(stderr, "FAIL: vt420_system_new failed\n");
        return -1;
    }
    i8051_cpu_init(&cpu);
    for (uint32_t i = 0; i < DIAG_STEPS; i++)
        vt420_system_step(&sys, &cpu);
    for (uint32_t c = 0; access(out_path, F_OK) != 0 && c < MAX_CHUNKS; c++)
        run_chunks(&cpu, 1);
    run_chunks(&cpu, 50); /* let the firmware act on the keypad mode sequence */

    check_keys(&cpu, app);
    vt420_system_free(&sys);
    unlink(out_path);
    return 0;
}

int main(void)
{
    size_t rom_len = 0;
    uint8_t *rom = builtin_rom_load(builtin_rom_find("vt420"), &rom_len);

    ssu_global_init();
    if (!rom || run_mode(rom, rom_len, true) != 0 || run_mode(rom, rom_len, false) != 0)
        return 1;
    free(rom);
    if (failures)
        return 1;
    printf("PASS\n");
    return 0;
}
