#include <windows.h>
#include <string.h>

/* probe_spawn21: local player prediction
   - o_client_Step_0     : create local o_plr (obj 12) on frame 60.
   - o_plr_Step_0        : ensure `Player` map (copy id from global.Player).
   - plr_step_status_0   : drive the ghost's `key` array from the key codes
                           the client sends to the server.
   - client_send_key     : record key code states (0=up 1=down 2=left 3=right).
   - global.0x371        : create a ds_list (server normally makes it in
                           o_server_Create_0); `push()` in status_0 needs it.
   - plr_spr_define / plr_trace_creating / plr_step_tutorial / server_send_sound
     and all o_plr* Draw_0 / Step_2 : skip.
   - o_client plrx/plry  : overwritten with the ghost position (instant view). */

static HANDLE g_h = INVALID_HANDLE_VALUE;
static HINSTANCE g_hinst = 0;
static BYTE*  g_base = 0;
#define VA(x) ((BYTE*)g_base + ((x) - 0x400000))

typedef void (__cdecl *orig_t)(void* self, void* other);
typedef void (__cdecl *script_t)(void* self, void* other, void* result, int argc, void* args);
typedef void (__cdecl *disp_t)(void* a, void* b, void* result, int argc, int handle, void** args);
typedef struct { double d; unsigned int pad; unsigned int type; } GVal;

static void install_rest(void);
static BOOL hook_one(DWORD va, void* detour, orig_t* orig);
static volatile LONG g_hooks_done = 0;

static orig_t g_client_orig = 0, g_plr_orig = 0, g_server_orig = 0;
static script_t g_status0_orig = 0;
static script_t g_sendkey_orig = 0;
static orig_t g_skip_orig[32];
static volatile LONG g_client_calls = 0, g_plr_calls = 0, g_skip_calls = 0, g_status0_calls = 0;
static volatile LONG g_seen_server = 0;
static volatile LONG g_server_hook_ok = 0;
static volatile DWORD g_client_self = 0;
static volatile DWORD g_global_self = 0;
static volatile DWORD g_ghost_self = 0;
static volatile LONG  g_test_on = 0;
static volatile signed char g_keys[8];
/* server-position tracking / reconciliation */
static double g_last_wx = 0, g_last_wy = 0;
static double g_srv_x = 0, g_srv_y = 0;
static double g_raw_x = 0, g_raw_y = 0;
static double g_wrote_x = -1e9, g_wrote_y = -1e9;
static int    g_have_srv = 0;
static volatile LONG g_still_x = 0, g_still_y = 0;
static volatile LONG g_idle = 0, g_idle_fix = 0, g_snap = 0, g_soft = 0, g_revive = 0, g_clear = 0;
static int g_was_dead = 0;
/* frame-rate independent prediction: the authoritative player is simulated on
   the host at the host's step rate, while the ghost moves at the client's step
   rate. Learn the server's real speed per client frame and give it to the
   ghost through `spd`. */
static double g_prev_srv_x = 0, g_prev_srv_y = 0;
static double g_prev_ghost_x = 0, g_prev_ghost_y = 0;
static int    g_have_prev = 0;
static double g_ema_x = 0, g_ema_y = 0;
static int    g_ema_ok_x = 0, g_ema_ok_y = 0;
static double g_spd = 2.0;
static volatile LONG g_learned = 0;
static volatile DWORD g_tick0 = 0;
#define SPD_WIN 24

/* ---- optional config: predict.ini next to this DLL (see cfg_load) ---- */
#define CFG_DEF_LEAD_PX          12.0
#define CFG_DEF_MAX_FIX          0.5
#define CFG_DEF_SNAP_PX          96.0
#define CFG_DEF_STALL_FRAMES     6
#define CFG_DEF_IDLE_SNAP_FRAMES 15
#define CFG_DEF_IDLE_SPEED       2.0
#define CFG_LEAD_PX_MIN          0.0
#define CFG_LEAD_PX_MAX          64.0
#define CFG_MAX_FIX_MIN          0.05
#define CFG_MAX_FIX_MAX          4.0
#define CFG_SNAP_PX_MIN          16.0
#define CFG_SNAP_PX_MAX          1024.0
#define CFG_STALL_FRAMES_MIN     1
#define CFG_STALL_FRAMES_MAX     60
#define CFG_IDLE_SNAP_FRAMES_MIN 1
#define CFG_IDLE_SNAP_FRAMES_MAX 120
#define CFG_IDLE_SPEED_MIN       0.1
#define CFG_IDLE_SPEED_MAX       8.0
#define CFG_DEF_OVERLAY          0
#define CFG_DEF_OVERLAY_X        8
#define CFG_DEF_OVERLAY_Y        8
#define CFG_OVERLAY_X_MIN        0
#define CFG_OVERLAY_X_MAX        4096
#define CFG_OVERLAY_Y_MIN        0
#define CFG_OVERLAY_Y_MAX        4096
#define CFG_DEF_PREDICT          1
#define CFG_DEF_KEY_OVERLAY      0x77   /* VK_F8  */
#define CFG_DEF_KEY_PREDICT      0x78   /* VK_F9  */
#define CFG_DEF_KEY_RELOAD       0x79   /* VK_F10 */
#define CFG_DEF_KEY_MENU         0x76   /* VK_F7  */

static double g_cfg_lead_px = CFG_DEF_LEAD_PX;
static double g_cfg_max_fix = CFG_DEF_MAX_FIX;
static double g_cfg_snap_px = CFG_DEF_SNAP_PX;
static int    g_cfg_stall_frames = CFG_DEF_STALL_FRAMES;
static int    g_cfg_idle_snap_frames = CFG_DEF_IDLE_SNAP_FRAMES;
static double g_cfg_idle_speed = CFG_DEF_IDLE_SPEED;
static int    g_cfg_overlay = CFG_DEF_OVERLAY;     /* 0 = off (default) */
static int    g_cfg_overlay_x = CFG_DEF_OVERLAY_X;
static int    g_cfg_overlay_y = CFG_DEF_OVERLAY_Y;
static int    g_cfg_predict = CFG_DEF_PREDICT;
static int    g_cfg_key_overlay = CFG_DEF_KEY_OVERLAY;
static int    g_cfg_key_predict = CFG_DEF_KEY_PREDICT;
static int    g_cfg_key_reload = CFG_DEF_KEY_RELOAD;
static int    g_cfg_key_menu = CFG_DEF_KEY_MENU;
/* seqlock: the service thread writes the config on reload (odd = writing),
   client_step reads a snapshot (even = stable) without waiting on the thread */
static volatile LONG g_cfg_seq = 0;

static int g_dead_frames = 0;
static int g_prev_mask = 0;

/* ---- debug overlay: values written by client_step (game thread) -----------
   Only plain integer stores here (no locks, no GDI): the overlay thread reads
   them at ~10 Hz. Coordinates/err/status are fixed-point (x100 / x10) so every
   value is a single atomic 32-bit store on x86. */
static volatile LONG g_ov_mode = 0;        /* 0=unknown 1=client 2=host 3=no ghost */
static volatile LONG g_ov_srv_x100 = 0, g_ov_srv_y100 = 0;
static volatile LONG g_ov_ghost_x100 = 0, g_ov_ghost_y100 = 0;
static volatile LONG g_ov_plr_x100 = 0, g_ov_plr_y100 = 0;
static volatile LONG g_ov_err100 = 0;
static volatile LONG g_ov_still_x = 0, g_ov_still_y = 0;
static volatile LONG g_ov_status10 = 0;
static volatile LONG g_ov_snaps = 0, g_ov_revives = 0;
static volatile LONG g_ov_fps10 = 0, g_ov_frame_ms10 = 0;
static volatile LONG g_ov_srv_tick = 0;
static volatile LONG g_ov_keys = 0;
static volatile LONG g_ov_pred = 1;       /* 1 = prediction on (for the panel) */
/* hot keys / lazy overlay state (T-003) */
static volatile LONG g_pred_on = CFG_DEF_PREDICT;
static volatile LONG g_ov_show = 0;
static volatile LONG g_ov_thread_started = 0;

static LONG ov_fix100(double v)
{
    double s = v * 100.0;
    if (s >= 0.0) return (LONG)(s + 0.5);
    return (LONG)(s - 0.5);
}

/* FPS / frame time of client_step: average over ~0.5 s (QPC). */
static void ov_frame_tick(void)
{
    LARGE_INTEGER now, freq;
    static LARGE_INTEGER s_freq, s_last, s_win;
    static int s_frames = 0;
    QueryPerformanceCounter(&now);
    if (s_freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
        s_freq = freq;
        s_win = now;
    }
    if (s_last.QuadPart != 0 && now.QuadPart > s_last.QuadPart) s_frames++;
    s_last = now;
    LONGLONG dt = now.QuadPart - s_win.QuadPart;
    if (s_freq.QuadPart > 0 && dt * 2 >= s_freq.QuadPart) {
        if (s_frames > 0 && dt > 0) {
            double el = (double)dt / (double)s_freq.QuadPart;
            double fps = (double)s_frames / el;
            double ms = el * 1000.0 / (double)s_frames;
            g_ov_fps10 = (LONG)(fps * 10.0 + 0.5);
            g_ov_frame_ms10 = (LONG)(ms * 10.0 + 0.5);
        }
        s_win = now;
        s_frames = 0;
    }
}

static double g_win[SPD_WIN];
static int    g_win_n = 0, g_win_i = 0;
static double g_win_sum = 0;

static const DWORD g_skip_va[] = {
    0xd900c0, 0xde6bf0, 0xdeb680, 0xdec7c0, 0xdeb9a0,
    0xdf4320, 0xdecca0, 0xdf6120, 0xdf46a0, 0xdf94f0,
    0xe59f40, 0xe766a0, 0xe55ca0,
    /* server-only init scripts that need appearance arrays / network */
    0x83f880, /* plr_spr_define       */
    0x841040, /* plr_trace_creating   */
    0x83dbc0, /* plr_step_tutorial    */
    0x90d250, /* server_send_sound    */
};

#ifdef FST_LOG
static void rec(DWORD tag, DWORD val)
{
    DWORD buf[2]; buf[0] = tag; buf[1] = val;
    DWORD wr = 0;
    if (g_h != INVALID_HANDLE_VALUE) WriteFile(g_h, buf, 8, &wr, 0);
}
static void recf(DWORD tag, double v)
{
    DWORD out[3]; out[0] = tag; memcpy(&out[1], &v, 8);
    DWORD wr = 0;
    if (g_h != INVALID_HANDLE_VALUE) WriteFile(g_h, out, 12, &wr, 0);
}
#else
static void rec(DWORD tag, DWORD val)
{
    (void)tag; (void)val;
}
static void recf(DWORD tag, double v)
{
    (void)tag; (void)v;
}
#endif

/* ---- predict.ini (optional, next to this DLL) -------------------------------
   Plain text, one "key=value" per line; ';' or '#' starts a comment; '[' lines
   are skipped; a UTF-8 BOM is allowed. Unknown keys are ignored. A missing file,
   a non-numeric value or a value outside the safe range never breaks the game:
   the default (or the nearest bound) is used instead. Read once in
   install_thread before any hook is installed; a restart picks up edits. */

static int cfg_ci_eq(const char* a, const char* b)
{
    for (;;) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}

/* locale-independent number: [+-]digits[.digits][e[+-]digits], whole string */
static int cfg_parse_num(const char* s, double* out)
{
    while (*s == ' ' || *s == '\t') s++;
    int neg = 0;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; }
    int digits = 0;
    double v = 0.0;
    while (*s >= '0' && *s <= '9') { v = v * 10.0 + (double)(*s - '0'); s++; digits++; }
    if (*s == '.' || *s == ',') {
        double sc = 0.1;
        s++;
        while (*s >= '0' && *s <= '9') { v += (double)(*s - '0') * sc; sc *= 0.1; s++; digits++; }
    }
    if (!digits) return 0;
    if (*s == 'e' || *s == 'E') {
        const char* e = s + 1;
        int eneg = 0, edig = 0;
        double ev = 0.0;
        if (*e == '+' || *e == '-') { eneg = (*e == '-'); e++; }
        while (*e >= '0' && *e <= '9') {
            if (ev < 1000.0) ev = ev * 10.0 + (double)(*e - '0');
            e++; edig++;
        }
        if (edig) {
            double m = 1.0;
            for (int i = 0; i < (int)ev; i++) m *= 10.0;
            v = eneg ? v / m : v * m;
            s = e;
        }
    }
    while (*s == ' ' || *s == '\t') s++;
    if (*s != 0) return 0;
    *out = neg ? -v : v;
    return 1;
}

static double cfg_clamp(double v, double lo, double hi)
{
    if (!(v >= lo)) return lo;   /* also maps NaN to lo */
    if (v > hi) return hi;
    return v;
}

/* ---- hot keys (T-003) ------------------------------------------------------
   Value: a virtual-key name (VK_F8, F8, VK_A, A, VK_0, VK_NUMPAD5, VK_SPACE,
   ...), a decimal code or a 0x-hex code. 0 / off / none disables the key.
   W/A/S/D (movement) are rejected and fall back to the default of the key;
   unknown values also fall back to the default. */
typedef struct { const char* name; int code; } VkName;
static const VkName g_vk_names[] = {
    { "F1", 0x70 }, { "F2", 0x71 }, { "F3", 0x72 }, { "F4", 0x73 },
    { "F5", 0x74 }, { "F6", 0x75 }, { "F7", 0x76 }, { "F8", 0x77 },
    { "F9", 0x78 }, { "F10", 0x79 }, { "F11", 0x7A }, { "F12", 0x7B },
    { "F13", 0x7C }, { "F14", 0x7D }, { "F15", 0x7E }, { "F16", 0x7F },
    { "F17", 0x80 }, { "F18", 0x81 }, { "F19", 0x82 }, { "F20", 0x83 },
    { "F21", 0x84 }, { "F22", 0x85 }, { "F23", 0x86 }, { "F24", 0x87 },
    { "0", 0x30 }, { "1", 0x31 }, { "2", 0x32 }, { "3", 0x33 },
    { "4", 0x34 }, { "5", 0x35 }, { "6", 0x36 }, { "7", 0x37 },
    { "8", 0x38 }, { "9", 0x39 },
    { "A", 0x41 }, { "B", 0x42 }, { "C", 0x43 }, { "D", 0x44 },
    { "E", 0x45 }, { "F", 0x46 }, { "G", 0x47 }, { "H", 0x48 },
    { "I", 0x49 }, { "J", 0x4A }, { "K", 0x4B }, { "L", 0x4C },
    { "M", 0x4D }, { "N", 0x4E }, { "O", 0x4F }, { "P", 0x50 },
    { "Q", 0x51 }, { "R", 0x52 }, { "S", 0x53 }, { "T", 0x54 },
    { "U", 0x55 }, { "V", 0x56 }, { "W", 0x57 }, { "X", 0x58 },
    { "Y", 0x59 }, { "Z", 0x5A },
    { "NUMPAD0", 0x60 }, { "NUMPAD1", 0x61 }, { "NUMPAD2", 0x62 },
    { "NUMPAD3", 0x63 }, { "NUMPAD4", 0x64 }, { "NUMPAD5", 0x65 },
    { "NUMPAD6", 0x66 }, { "NUMPAD7", 0x67 }, { "NUMPAD8", 0x68 },
    { "NUMPAD9", 0x69 },
    { "MULTIPLY", 0x6A }, { "ADD", 0x6B }, { "SEPARATOR", 0x6C },
    { "SUBTRACT", 0x6D }, { "DECIMAL", 0x6E }, { "DIVIDE", 0x6F },
    { "SPACE", 0x20 }, { "RETURN", 0x0D }, { "ENTER", 0x0D },
    { "TAB", 0x09 }, { "ESCAPE", 0x1B }, { "ESC", 0x1B },
    { "INSERT", 0x2D }, { "INS", 0x2D }, { "DELETE", 0x2E }, { "DEL", 0x2E },
    { "HOME", 0x24 }, { "END", 0x23 }, { "PRIOR", 0x21 }, { "PGUP", 0x21 },
    { "NEXT", 0x22 }, { "PGDN", 0x22 }, { "UP", 0x26 }, { "DOWN", 0x28 },
    { "LEFT", 0x25 }, { "RIGHT", 0x27 }, { "PAUSE", 0x13 },
    { "CAPITAL", 0x14 }, { "CAPSLOCK", 0x14 }, { "NUMLOCK", 0x90 },
    { "SCROLL", 0x91 }, { "SNAPSHOT", 0x2C }, { "PRINTSCREEN", 0x2C },
    { 0, 0 }
};

static int cfg_lookup_vk(const char* s)
{
    if (s[0] == 'V' && s[1] == 'K' && s[2] == '_') s += 3;   /* VK_ prefix */
    if (!s[0]) return -1;
    for (int i = 0; g_vk_names[i].name; ++i)
        if (cfg_ci_eq(s, g_vk_names[i].name)) return g_vk_names[i].code;
    return -1;
}

/* slot: 1 = key_overlay, 2 = key_predict, 3 = key_reload, 4 = key_menu (log) */
static int cfg_parse_key(const char* val, int def, int slot)
{
    char b[32];
    while (*val == ' ' || *val == '\t') val++;
    int n = 0;
    while (val[n] && val[n] != ' ' && val[n] != '\t' && n < (int)sizeof(b) - 1) {
        b[n] = val[n];
        n++;
    }
    b[n] = 0;
    if (!n) return def;
    if (cfg_ci_eq(b, "off") || cfg_ci_eq(b, "none")) return 0;
    int code = -1;
    if (b[0] == '0' && (b[1] == 'x' || b[1] == 'X')) {
        unsigned hv = 0;
        int ok = 1, i;
        for (i = 2; b[i]; ++i) {
            char c = b[i];
            unsigned d;
            if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
            else { ok = 0; break; }
            hv = hv * 16u + d;
            if (hv > 0xFFFFu) { ok = 0; break; }
        }
        if (i == 2) ok = 0;
        if (!ok) { rec(0xAAAA001E, (DWORD)slot); return def; }
        code = (int)hv;
    } else {
        double dv;
        if (cfg_parse_num(b, &dv)) {
            if (dv < 0.0 || dv > 65535.0 || dv != (double)(int)dv) {
                rec(0xAAAA001E, (DWORD)slot);
                return def;
            }
            code = (int)dv;
        } else {
            code = cfg_lookup_vk(b);
            if (code < 0) { rec(0xAAAA001E, (DWORD)slot); return def; }
        }
    }
    if (code == 0) return 0;                       /* disabled */
    if (code < 1 || code > 254) { rec(0xAAAA001E, (DWORD)slot); return def; }
    if (code == 'W' || code == 'A' || code == 'S' || code == 'D') {
        rec(0xAAAA001D, (DWORD)slot);              /* movement key: rejected */
        return def;
    }
    return code;
}

static void cfg_reset(void)
{
    g_cfg_lead_px = CFG_DEF_LEAD_PX;
    g_cfg_max_fix = CFG_DEF_MAX_FIX;
    g_cfg_snap_px = CFG_DEF_SNAP_PX;
    g_cfg_stall_frames = CFG_DEF_STALL_FRAMES;
    g_cfg_idle_snap_frames = CFG_DEF_IDLE_SNAP_FRAMES;
    g_cfg_idle_speed = CFG_DEF_IDLE_SPEED;
    g_cfg_overlay = CFG_DEF_OVERLAY;
    g_cfg_overlay_x = CFG_DEF_OVERLAY_X;
    g_cfg_overlay_y = CFG_DEF_OVERLAY_Y;
    g_cfg_predict = CFG_DEF_PREDICT;
    g_cfg_key_overlay = CFG_DEF_KEY_OVERLAY;
    g_cfg_key_predict = CFG_DEF_KEY_PREDICT;
    g_cfg_key_reload = CFG_DEF_KEY_RELOAD;
    g_cfg_key_menu = CFG_DEF_KEY_MENU;
}

typedef struct {
    double lead_px, max_fix, snap_px, idle_speed;
    int stall_frames, idle_snap_frames;
} CfgSnap;

static void cfg_snapshot(CfgSnap* o)
{
    for (;;) {
        LONG s1 = g_cfg_seq;
        if (s1 & 1) { Sleep(0); continue; }
        o->lead_px = g_cfg_lead_px;
        o->max_fix = g_cfg_max_fix;
        o->snap_px = g_cfg_snap_px;
        o->stall_frames = g_cfg_stall_frames;
        o->idle_snap_frames = g_cfg_idle_snap_frames;
        o->idle_speed = g_cfg_idle_speed;
        if (g_cfg_seq == s1) return;
    }
}

static void cfg_apply(const char* key, const char* val)
{
    double v;
    if (cfg_ci_eq(key, "lead_px")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_LEAD_PX;
        g_cfg_lead_px = cfg_clamp(v, CFG_LEAD_PX_MIN, CFG_LEAD_PX_MAX);
    } else if (cfg_ci_eq(key, "max_fix")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_MAX_FIX;
        g_cfg_max_fix = cfg_clamp(v, CFG_MAX_FIX_MIN, CFG_MAX_FIX_MAX);
    } else if (cfg_ci_eq(key, "snap_px")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_SNAP_PX;
        g_cfg_snap_px = cfg_clamp(v, CFG_SNAP_PX_MIN, CFG_SNAP_PX_MAX);
    } else if (cfg_ci_eq(key, "stall_frames")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_STALL_FRAMES;
        g_cfg_stall_frames = (int)(cfg_clamp(v, CFG_STALL_FRAMES_MIN, CFG_STALL_FRAMES_MAX) + 0.5);
    } else if (cfg_ci_eq(key, "idle_snap_frames")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_IDLE_SNAP_FRAMES;
        g_cfg_idle_snap_frames = (int)(cfg_clamp(v, CFG_IDLE_SNAP_FRAMES_MIN, CFG_IDLE_SNAP_FRAMES_MAX) + 0.5);
    } else if (cfg_ci_eq(key, "idle_speed")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_IDLE_SPEED;
        g_cfg_idle_speed = cfg_clamp(v, CFG_IDLE_SPEED_MIN, CFG_IDLE_SPEED_MAX);
    } else if (cfg_ci_eq(key, "overlay")) {
        /* only exactly 1 enables the panel; a missing key or any other value
           (including non-numbers, 0, 2, -1) leaves it off */
        g_cfg_overlay = (cfg_parse_num(val, &v) && v == 1.0) ? 1 : 0;
    } else if (cfg_ci_eq(key, "overlay_x")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_OVERLAY_X;
        g_cfg_overlay_x = (int)(cfg_clamp(v, CFG_OVERLAY_X_MIN, CFG_OVERLAY_X_MAX) + 0.5);
    } else if (cfg_ci_eq(key, "overlay_y")) {
        if (!cfg_parse_num(val, &v)) v = CFG_DEF_OVERLAY_Y;
        g_cfg_overlay_y = (int)(cfg_clamp(v, CFG_OVERLAY_Y_MIN, CFG_OVERLAY_Y_MAX) + 0.5);
    } else if (cfg_ci_eq(key, "predict")) {
        /* 1 = prediction on (default), 0 = start with prediction off;
           a non-number keeps the default (on) */
        if (!cfg_parse_num(val, &v)) v = (double)CFG_DEF_PREDICT;
        g_cfg_predict = (v == 0.0) ? 0 : 1;
    } else if (cfg_ci_eq(key, "key_overlay")) {
        g_cfg_key_overlay = cfg_parse_key(val, CFG_DEF_KEY_OVERLAY, 1);
    } else if (cfg_ci_eq(key, "key_predict")) {
        g_cfg_key_predict = cfg_parse_key(val, CFG_DEF_KEY_PREDICT, 2);
    } else if (cfg_ci_eq(key, "key_reload")) {
        g_cfg_key_reload = cfg_parse_key(val, CFG_DEF_KEY_RELOAD, 3);
    } else if (cfg_ci_eq(key, "key_menu")) {
        g_cfg_key_menu = cfg_parse_key(val, CFG_DEF_KEY_MENU, 4);
    }
}

static void cfg_parse_text(char* buf)
{
    char* p = buf;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
        p += 3;
    while (*p) {
        char* line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        if (*p) {
            char eol = *p;
            *p++ = 0;
            if (eol == '\r' && *p == '\n') p++;
        }
        char* s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == 0 || *s == ';' || *s == '#' || *s == '[') continue;
        char* eq = s;
        while (*eq && *eq != '=') eq++;
        if (*eq != '=') continue;
        char* ke = eq;
        while (ke > s && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        if (ke == s) continue;
        *ke = 0;
        char* v = eq + 1;
        char* vend = v;
        while (*vend && *vend != ';' && *vend != '#') vend++;
        *vend = 0;
        while (vend > v && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;
        *vend = 0;
        cfg_apply(s, v);
    }
}

#ifdef FST_LOG
static void cfg_log(void)
{
    recf(0xAAAA0010, g_cfg_lead_px);
    recf(0xAAAA0011, g_cfg_max_fix);
    recf(0xAAAA0012, g_cfg_snap_px);
    recf(0xAAAA0013, (double)g_cfg_stall_frames);
    recf(0xAAAA0014, (double)g_cfg_idle_snap_frames);
    recf(0xAAAA0015, g_cfg_idle_speed);
    rec(0xAAAA0016, (DWORD)g_cfg_overlay);
    rec(0xAAAA0017, (DWORD)g_cfg_overlay_x);
    rec(0xAAAA0018, (DWORD)g_cfg_overlay_y);
    rec(0xAAAA0019, (DWORD)g_cfg_predict);
    rec(0xAAAA001A, (DWORD)g_cfg_key_overlay);
    rec(0xAAAA001B, (DWORD)g_cfg_key_predict);
    rec(0xAAAA001C, (DWORD)g_cfg_key_reload);
    rec(0xAAAA001F, (DWORD)g_cfg_key_menu);
}
#else
static void cfg_log(void)
{
}
#endif

/* read predict.ini next to this DLL into a heap buffer; caller frees it.
   Returns NULL when the file is missing/unreadable/empty. */
static char* cfg_read_buf(DWORD* out_rd)
{
    *out_rd = 0;
    wchar_t wpath[MAX_PATH];
    static const wchar_t ini_name[] = L"predict.ini";
    DWORD n = g_hinst ? GetModuleFileNameW(g_hinst, wpath, MAX_PATH) : 0;
    if (n == 0 || n >= MAX_PATH) return 0;
    /* same folder as this DLL, not the current directory and not C:\ftsn */
    DWORD dir = n;
    while (dir > 0 && wpath[dir - 1] != L'\\' && wpath[dir - 1] != L'/') dir--;
    const DWORD nl = (DWORD)(sizeof(ini_name) / sizeof(ini_name[0])); /* incl. NUL */
    if (dir + nl > MAX_PATH) return 0;
    memcpy(wpath + dir, ini_name, (SIZE_T)nl * sizeof(wchar_t));

    HANDLE f = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD sz = GetFileSize(f, NULL);
    if (sz == INVALID_FILE_SIZE || sz > 65536) sz = 65536;
    char* buf = (char*)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)sz + 1);
    DWORD rd = 0;
    BOOL ok = buf ? ReadFile(f, buf, sz, &rd, NULL) : FALSE;
    CloseHandle(f);
    if (!ok || !buf || rd == 0) {
        if (buf) HeapFree(GetProcessHeap(), 0, buf);
        return 0;
    }
    buf[rd] = 0;
    *out_rd = rd;
    return buf;
}

/* (re)load: defaults first, then the file (missing/broken -> defaults).
   File I/O happens outside the config seqlock; only the fast parse is locked,
   so the snapshot in client_step never waits on the file system. */
static void cfg_load(void)
{
    DWORD rd = 0;
    char* buf = cfg_read_buf(&rd);
    InterlockedIncrement(&g_cfg_seq);            /* odd: writing */
    cfg_reset();
    if (buf && rd > 0) cfg_parse_text(buf);
#ifndef FST_ADMIN
    g_cfg_key_menu = 0;   /* normal build: no admin menu, F7 and key_menu are ignored */
#endif
    InterlockedIncrement(&g_cfg_seq);            /* even: stable */
    if (buf) HeapFree(GetProcessHeap(), 0, buf);
    rec(0xAAAA000F, (rd > 0) ? 1 : 0);
    cfg_log();
}

static LONG CALLBACK veh(EXCEPTION_POINTERS* ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    DWORD addr = (DWORD)ep->ExceptionRecord->ExceptionAddress;
    rec(0xDEAD0000 | (code & 0xFFFF), addr);
    rec(0xC0000000 | (g_plr_calls & 0xFF), (DWORD)ep->ContextRecord->Eip);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void* __attribute__((noinline)) accessor_call(void* self, unsigned idx)
{
    void* ret;
    __asm__ __volatile__(
        "movl %%esp, %%esi\n\t"
        "movl (%%ecx), %%eax\n\t"
        "pushl %%edx\n\t"
        "call *4(%%eax)\n\t"
        "movl %%esi, %%esp\n\t"
        "movl %%eax, %0\n\t"
        : "=m"(ret)
        : "c"(self), "d"(idx)
        : "eax", "esi", "memory");
    return ret;
}

/* GML array element access, done directly (same layout FUN_004123e0 uses):
   slot -> [array object] -> {+0x10 rows, +4 row table}
   row table entry i -> {+0 count, +4 data}; element = data + col*16. */
static GVal* array_elem_c(void* slot, int row, int col)
{
    if (!slot) return 0;
    GVal* g = (GVal*)slot;
    if ((g->type & 0xffffffu) != 2) return 0;
    BYTE* arr = *(BYTE**)slot;
    if (!arr) return 0;
    unsigned rows = *(unsigned*)(arr + 0x10);
    if (row < 0 || (unsigned)row >= rows) return 0;
    BYTE* rowtab = *(BYTE**)(arr + 4);
    if (!rowtab) return 0;
    unsigned cnt = *(unsigned*)(rowtab + row * 8);
    BYTE* data = *(BYTE**)(rowtab + row * 8 + 4);
    if (!data || col < 0 || (unsigned)col >= cnt) return 0;
    return (GVal*)(data + col * 16);
}

static void set_key_arr(void* self, int i, double v)
{
    void* slot = accessor_call(self, 0x250);
    GVal* g = array_elem_c(slot, 0, i);
    if (!g) return;
    g->d = v;
    g->type = 0;
}

static double call_num1(int handle, double a0)
{
    GVal a, res;
    memset(&a, 0, sizeof(a)); a.d = a0; a.type = 0;
    memset(&res, 0, sizeof(res)); res.type = 5;
    void* args[1] = { &a };
    disp_t disp = (disp_t)VA(0x158d530);
    disp((void*)g_client_self, (void*)g_client_self, &res, 1, handle, args);
    return res.d;
}

static double disp_num0(int handle)
{
    GVal res;
    memset(&res, 0, sizeof(res)); res.type = 5;
    disp_t disp = (disp_t)VA(0x158d530);
    disp((void*)g_client_self, (void*)g_client_self, &res, 0, handle, 0);
    return res.d;
}

/* builtin getter: FUN_015a4a30(self, handle, 0x80000000, &out) */
static double read_builtin(void* self, unsigned h)
{
    GVal out;
    memset(&out, 0, sizeof(out)); out.type = 5;
    unsigned (__cdecl *fn)(void*, unsigned, unsigned, GVal*) =
        (unsigned (__cdecl *)(void*, unsigned, unsigned, GVal*))VA(0x15a4b00);
    fn(self, h, 0x80000000u, &out);
    return out.d;
}

/* proper instance position update: FUN_01572320(this, float x, float y) */
typedef void (__attribute__((thiscall)) *setpos_t)(void*, float, float);
static void set_pos(void* inst, double x, double y)
{
    ((setpos_t)VA(0x1572400))(inst, (float)x, (float)y);
}

/* the client has no o_server, so global.0x371 (a ds_list) is missing */
static void ensure_global_list(void)
{
    if (!g_global_self) return;
    void* slot = accessor_call((void*)g_global_self, 0x371);
    if (!slot) { rec(0x7300, 0xffffffffu); return; }
    GVal* g = (GVal*)slot;
    rec(0x7301, g->type);
    if ((g->type & 0xffffffu) != 0) {
        double id = disp_num0(1426);   /* ds_list_create */
        g->d = id;
        g->type = 0;
        recf(0x7302, id);
    } else {
        recf(0x7303, g->d);
    }
}

static double get_num(void* self, unsigned idx, int* type)
{
    void* p = accessor_call(self, idx);
    if (!p) { if (type) *type = -1; return -999.0; }
    GVal* g = (GVal*)p;
    if (type) *type = (int)g->type;
    return g->d;
}

static void set_num(void* self, unsigned idx, double v)
{
    void* p = accessor_call(self, idx);
    if (!p) return;
    GVal* g = (GVal*)p;
    g->d = v;
    g->type = 0;
}

static double create_depth(double x, double y, double depth, double obj)
{
    GVal ax, ay, az, ao, res;
    memset(&ax, 0, sizeof(ax)); ax.d = x; ax.type = 0;
    memset(&ay, 0, sizeof(ay)); ay.d = y; ay.type = 0;
    memset(&az, 0, sizeof(az)); az.d = depth; az.type = 0;
    memset(&ao, 0, sizeof(ao)); ao.d = obj; ao.type = 0;
    memset(&res, 0, sizeof(res)); res.type = 5;
    void* args[4] = { &ax, &ay, &az, &ao };
    disp_t disp = (disp_t)VA(0x158d530);
    disp((void*)g_client_self, (void*)g_client_self, &res, 4, 109, args);
    return res.d;
}

/* T-004 admin menu: window thread + request mailbox (see fst_admin.h).
   Only the admin build (-DFST_ADMIN) includes it. The normal co-op build has
   no menu, no cheats and no admin hooks at all. */
#ifdef FST_ADMIN
#include "fst_admin.h"
#else
static volatile LONG g_admin_srv_self = 0;
static void admin_process(void) {}
static void admin_ensure_attack_hook(void) {}
static void admin_ensure_host_plr_hook(void) {}
static void admin_request_toggle(void) {}
static int admin_fg_is_menu(HWND fg) { (void)fg; return 0; }
#ifdef FST_LOG
static GVal* admin_gvar(unsigned idx) { (void)idx; return 0; }
#endif
#endif

static void try_spawn(void)
{
    void* self = (void*)g_client_self;
    void* px = accessor_call(self, 0x34f);
    void* py = accessor_call(self, 0x350);
    if (!px || !py) { rec(0x6001, 0); return; }
    double x = *(double*)px, y = *(double*)py;
    recf(0x6002, x);
    recf(0x6003, y);
    double id = create_depth(x, y, 0.0, 12.0);
    recf(0x6005, id);
    recf(0x6006, call_num1(102, 12.0));
}

void __cdecl client_step(void* self, void* other)
{
    LONG n = InterlockedIncrement(&g_client_calls);
    g_client_self = (DWORD)self;
    ov_frame_tick();
    if (!g_server_hook_ok || g_seen_server) {
        /* This process runs o_server: it is the host. The host player is
           simulated locally by the server, so prediction must stay off. */
        g_ov_mode = 2;
        g_ov_keys = 0;
        g_client_orig(self, other);
        return;
    }
    /* Only a real client installs the prediction hooks. Wait a few frames so
       that on the host the o_server event is guaranteed to have fired. */
    if (!g_hooks_done && n >= 30) {
        InterlockedExchange(&g_hooks_done, 1);
        install_rest();
    }
    if (n == 1) {
        void* g = *(void**)VA(0x19f65f8);
        g_global_self = (DWORD)g;
        rec(0x9000, (DWORD)g);
        void* gp = accessor_call(g, 0x33d);
        rec(0x9001, (DWORD)gp);
        if (gp) { rec(0x9002, ((GVal*)gp)->type); recf(0x9003, ((GVal*)gp)->d); }
        void* sp = accessor_call(self, 0x33d);
        rec(0x9004, (DWORD)sp);
        if (sp) { rec(0x9005, ((GVal*)sp)->type); recf(0x9006, ((GVal*)sp)->d); }
    }
    if (n == 150) try_spawn();
    if (n >= 60 && n <= 150 && (n % 2) == 0) {
        int tt = 0;
        recf(0x7170, get_num(self, 0x34f, &tt));
        recf(0x7171, get_num(self, 0x350, &tt));
    }
    if ((n % 300) == 0) rec(0x2000, n);
#ifdef FST_LOG
    if ((n % 120) == 0) {
        GVal* gd = admin_gvar(0xf5);   /* Dark (client's own global) */
        if (gd) recf(0xAAAA0063, gd->d);
        GVal* gtm = admin_gvar(0x515); /* time */
        if (gtm) recf(0xAAAA0064, gtm->d);
    }
#endif
    g_client_orig(self, other);
    if (!g_pred_on) {
        /* prediction off (key_predict or predict=0): the game runs its normal
           path (server position + smoothing); nothing is written to
           o_plr/plrx/plry. Drop the accumulated state so the next enable
           starts from a fresh server sample (no jerk / teleport). */
        g_have_srv = 0;
        g_have_prev = 0;
        g_win_n = 0; g_win_i = 0; g_win_sum = 0;
        g_keys[0] = g_keys[1] = g_keys[2] = g_keys[3] = 0;
        g_wrote_x = -1e9; g_wrote_y = -1e9;
        g_idle = 0;
        g_still_x = 0; g_still_y = 0;
        g_prev_mask = 0;
        g_dead_frames = 0;
        g_was_dead = 0;
        {
            int t = 0;
            double rx = get_num(self, 0x34f, &t);
            double ry = get_num(self, 0x350, &t);
            g_ov_srv_x100 = ov_fix100(rx);
            g_ov_srv_y100 = ov_fix100(ry);
            g_ov_plr_x100 = ov_fix100(rx);
            g_ov_plr_y100 = ov_fix100(ry);
            g_ov_err100 = 0;
            g_ov_still_x = 0; g_ov_still_y = 0;
            g_ov_keys = 0;
            g_ov_pred = 0;
            g_ov_mode = 1;
        }
        return;
    }
    CfgSnap cf;
    cfg_snapshot(&cf);
    /* Make the local view follow the predicted ghost. While a movement key is
       held the camera rides the prediction; once the keys are released we stop
       hijacking plrx/plry and let the game's own follower settle on the
       authoritative position. A per-axis stall detector keeps the ghost from
       walking through walls (the client has no collision world for players). */
    if (g_ghost_self) {
        int t = 0;
        void* ghost = (void*)g_ghost_self;
        double gx = read_builtin(ghost, *(DWORD*)VA(0x1957584));
        double gy = read_builtin(ghost, *(DWORD*)VA(0x195758c));
        double rx = get_num(self, 0x34f, &t);
        double ry = get_num(self, 0x350, &t);
        int held = (g_keys[0] | g_keys[1] | g_keys[2] | g_keys[3]) ? 1 : 0;

        if (!g_have_srv) {
            g_have_srv = 1;
            g_srv_x = rx; g_srv_y = ry;
            g_raw_x = rx; g_raw_y = ry;
            g_ov_srv_tick = (LONG)GetTickCount();
            /* first frame after start / after enabling prediction: take the
               fresh server position (no snap counter, no jerk) */
            set_pos(ghost, rx, ry);
            gx = rx; gy = ry;
        }
        /* plrx/plry carries the prediction we wrote last frame (we always write
           it now), so a different value means a fresh server sample arrived. */
        if (rx != g_wrote_x || ry != g_wrote_y) {
            g_srv_x = rx; g_srv_y = ry;
            g_ov_srv_tick = (LONG)GetTickCount();
        }
        if (g_srv_x == g_raw_x) { if (g_still_x < 100000) g_still_x++; }
        else { g_still_x = 0; g_raw_x = g_srv_x; }
        if (g_srv_y == g_raw_y) { if (g_still_y < 100000) g_still_y++; }
        else { g_still_y = 0; g_raw_y = g_srv_y; }

        /* A puppet created while the client was dead keeps status 10 and never
           moves. As soon as the authoritative player starts moving again
           (a fresh server sample on either axis), revive it. Also drop the key
           state at the moment of death: the game can stop sending key-ups. */
        {
            int st = 0;
            double stv = get_num(ghost, 0x4a4, &st);
            if (stv >= 9.5) {
                if (g_dead_frames < 100000) g_dead_frames++;
                /* Drop a stale key only if the puppet has been dead for a while
                   (the status can flicker for a frame; clearing on every flicker
                   would kill the player's real key state). */
                if (g_dead_frames > 15 && !g_was_dead) {
                    g_keys[0] = g_keys[1] = g_keys[2] = g_keys[3] = 0;
                    g_was_dead = 1;
                    g_clear++;
                }
                if (g_still_x == 0 || g_still_y == 0) {
                    set_num(ghost, 0x4a4, 0.0);
                    g_revive++;
                }
            } else {
                g_dead_frames = 0;
                g_was_dead = 0;
            }
        }

        if (held) g_idle = 0; else if (g_idle < 100000) g_idle++;

        /* --- learn the authoritative player's speed in px per client frame ---
           The host simulates the same frame-based movement at its own frame
           rate, so a 120 Hz client ghost with spd=2 walks 2.5x faster than a
           50 Hz host player. Measure the server's real per-frame displacement
           (including frames where no packet arrived) and feed it to the ghost
           through `spd`. Window is reset when the key pattern changes so a new
           move starts immediately with the last known speed. */
        int keymask = (g_keys[0] ? 1 : 0) | (g_keys[1] ? 2 : 0) |
                      (g_keys[2] ? 4 : 0) | (g_keys[3] ? 8 : 0);
#ifdef FST_LOG
        if (n >= 120 && n <= 1500) {
            int dt = 0;
            rec(0x71D0, (DWORD)keymask);
            recf(0x71D1, get_num(ghost, 0x4a4, &dt));
            rec(0x71D2, (DWORD)g_was_dead);
            rec(0x71D3, (DWORD)g_revive);
            rec(0x71D4, (DWORD)g_clear);
            rec(0x71D5, (DWORD)g_still_x);
            rec(0x71D6, (DWORD)g_still_y);
        }
#endif
        if (keymask != g_prev_mask) {
            g_prev_mask = keymask;
            g_win_n = 0; g_win_i = 0; g_win_sum = 0;
        }
        if (held && g_have_prev) {
            int axx = (g_keys[2] | g_keys[3]) ? 1 : 0;
            int axy = (g_keys[0] | g_keys[1]) ? 1 : 0;
            double dsx = g_srv_x - g_prev_srv_x;
            double dsy = g_srv_y - g_prev_srv_y;
            double dgx = gx - g_prev_ghost_x;
            double dgy = gy - g_prev_ghost_y;
            double v = -1.0;
            if ((axx && (dgx > 0.05 || dgx < -0.05))) {
                double a = dsx < 0 ? -dsx : dsx; v = a;
            }
            if ((axy && (dgy > 0.05 || dgy < -0.05))) {
                double a = dsy < 0 ? -dsy : dsy; if (a > v) v = a;
            }
            if (v >= 0.0) {
                if (g_win_n >= SPD_WIN) g_win_sum -= g_win[g_win_i];
                else g_win_n++;
                g_win[g_win_i] = v;
                g_win_sum += v;
                g_win_i = (g_win_i + 1) % SPD_WIN;
                if (g_win_n >= 6) {
                    double avg = g_win_sum / (double)g_win_n;
                    if (avg > 0.12) {
                        g_spd = avg;
                        g_learned = (LONG)(avg * 1000.0);
                    }
                }
            }
        }

        double ex = g_srv_x - gx, ey = g_srv_y - gy;
        double ax = ex < 0 ? -ex : ex, ay = ey < 0 ? -ey : ey;
        double err = ax > ay ? ax : ay;
        double gx0 = gx, gy0 = gy;

        if (err > cf.snap_px) {
            /* teleport / respawn / heavy desync: jump and clear transient state */
            set_pos(ghost, g_srv_x, g_srv_y);
            set_num(ghost, 0x4a4, 0.0);
            gx = g_srv_x; gy = g_srv_y;
            g_idle = 0;
            g_still_x = 0; g_still_y = 0;
            g_snap++;
        } else if (held) {
            int dirx = (g_keys[3] ? 1 : 0) - (g_keys[2] ? 1 : 0);
            int diry = (g_keys[1] ? 1 : 0) - (g_keys[0] ? 1 : 0);
            /* the host stops moving a player that hit something: stop the
               prediction on that axis instead of running through the wall */
            if (dirx && g_still_x >= cf.stall_frames && ax > 3.0) { gx = g_last_wx; g_soft++; }
            if (diry && g_still_y >= cf.stall_frames && ay > 3.0) { gy = g_last_wy; g_soft++; }
            /* leash: never let the prediction run more than LEAD px away from
               the authoritative position along the movement axis. This makes
               the view move at the server's real speed even when the host runs
               at a different frame rate, while keeping the instant response. */
            if (dirx) {
                double lead = (gx - g_srv_x) * dirx;
                if (lead > cf.lead_px) {
                    double c = lead - cf.lead_px;
                    if (c > cf.max_fix) c = cf.max_fix;
                    gx -= (double)dirx * c;
                } else if (lead < -cf.lead_px) {
                    double c = -cf.lead_px - lead;
                    if (c > cf.max_fix) c = cf.max_fix;
                    gx += (double)dirx * c;
                }
            }
            if (diry) {
                double lead = (gy - g_srv_y) * diry;
                if (lead > cf.lead_px) {
                    double c = lead - cf.lead_px;
                    if (c > cf.max_fix) c = cf.max_fix;
                    gy -= (double)diry * c;
                } else if (lead < -cf.lead_px) {
                    double c = -cf.lead_px - lead;
                    if (c > cf.max_fix) c = cf.max_fix;
                    gy += (double)diry * c;
                }
            }
            g_idle = 0;
        } else {
            /* keys released: keep the view on the predicted stop point while
               the authoritative player walks the last few px towards it; only
               pull the prediction in once the server has really stopped. */
            if (g_still_x >= cf.idle_snap_frames && g_still_y >= cf.idle_snap_frames && err > 2.0) {
                double sx = ex, sy = ey;
                double ispd = cf.idle_speed;
                if (sx > ispd) sx = ispd; else if (sx < -ispd) sx = -ispd;
                if (sy > ispd) sy = ispd; else if (sy < -ispd) sy = -ispd;
                if (ax < 0.5) sx = 0.0;
                if (ay < 0.5) sy = 0.0;
                gx += sx; gy += sy;
                g_idle_fix++;
            }
            if (g_idle < 100000) g_idle++;
        }

        if (gx != gx0 || gy != gy0) set_pos(ghost, gx, gy);
        /* keep the camera / local player on the prediction at all times */
        set_num(self, 0x34f, gx);
        set_num(self, 0x350, gy);
        g_wrote_x = gx; g_wrote_y = gy;
        g_last_wx = gx; g_last_wy = gy;
        if ((n % 200) == 0) {
            rec(0x7201, GetTickCount());
            rec(0x7202, (DWORD)n);
            rec(0x7203, (DWORD)g_plr_calls);
        }
        if (held || g_idle < 30) {
            rec(0x71B0, (DWORD)n);
            rec(0x71B1, (DWORD)g_plr_calls);
            rec(0x71B2, (DWORD)held);
            rec(0x71B3, (DWORD)keymask);
            recf(0x71B4, g_srv_x); recf(0x71B5, g_srv_y);
            recf(0x71B6, gx);      recf(0x71B7, gy);
            recf(0x71B8, g_spd);
            rec(0x71B9, GetTickCount());
        }
        g_prev_srv_x = g_srv_x; g_prev_srv_y = g_srv_y;
        g_prev_ghost_x = gx; g_prev_ghost_y = gy;
        g_have_prev = 1;
        if ((n % 5) == 0) {
            int km = 0;
            void* ks = accessor_call(ghost, 0x250);
            for (int i = 0; i < 4; ++i) {
                GVal* e = array_elem_c(ks, 0, i);
                if (e && e->d > 0.5) km |= 1 << i;
            }
            rec(0x7180, (DWORD)km);
            rec(0x7181, (DWORD)((g_keys[0] ? 1 : 0) | (g_keys[1] ? 2 : 0) |
                                (g_keys[2] ? 4 : 0) | (g_keys[3] ? 8 : 0)));
            rec(0x7182, (DWORD)held);
            recf(0x7183, g_srv_x); recf(0x7184, g_srv_y);
            recf(0x7185, gx); recf(0x7186, gy);
            recf(0x7187, err);
        }
        if ((n % 30) == 0) {
            recf(0x7160, g_srv_x);
            recf(0x7161, g_srv_y);
            recf(0x7162, gx);
            recf(0x7163, gy);
            recf(0x7164, err);
            rec(0x7165, (DWORD)g_idle);
            rec(0x7166, (DWORD)g_idle_fix);
            recf(0x7167, get_num(ghost, 0x4a4, &t));
            rec(0x7168, (DWORD)g_snap);
            rec(0x7169, (DWORD)g_still_x);
            rec(0x716A, (DWORD)g_still_y);
            rec(0x716B, (DWORD)g_soft);
        rec(0x716C, (DWORD)g_revive);
        }
        /* overlay data: ready values only (no locks, no GDI on the game thread) */
        {
            int st_ov = 0;
            double stv_ov = get_num(ghost, 0x4a4, &st_ov);
            g_ov_keys = (LONG)keymask;
            g_ov_srv_x100 = ov_fix100(g_srv_x);
            g_ov_srv_y100 = ov_fix100(g_srv_y);
            g_ov_ghost_x100 = ov_fix100(gx);
            g_ov_ghost_y100 = ov_fix100(gy);
            g_ov_plr_x100 = ov_fix100(g_wrote_x);
            g_ov_plr_y100 = ov_fix100(g_wrote_y);
            g_ov_err100 = ov_fix100(err);
            g_ov_still_x = (LONG)g_still_x;
            g_ov_still_y = (LONG)g_still_y;
            g_ov_snaps = (LONG)g_snap;
            g_ov_revives = (LONG)g_revive;
            g_ov_status10 = (LONG)(stv_ov * 10.0 + (stv_ov < 0.0 ? -0.5 : 0.5));
            g_ov_pred = 1;
            g_ov_mode = 1;
        }
    } else {
        /* client, but the predicted ghost does not exist yet */
        g_ov_keys = (LONG)((g_keys[0] ? 1 : 0) | (g_keys[1] ? 2 : 0) |
                           (g_keys[2] ? 4 : 0) | (g_keys[3] ? 8 : 0));
        g_ov_mode = 3;
    }
}

static void ensure_player_map(void* self)
{
    void* slot = accessor_call(self, 0x33d);
    rec(0x7007, (DWORD)slot);
    if (!slot) return;
    GVal* gv = (GVal*)slot;
    rec(0x7008, gv->type);
    recf(0x7009, gv->d);
    if (gv->type != 0) {
        void* g = *(void**)VA(0x19f65f8);
        void* gslot = accessor_call(g, 0x33d);
        if (gslot && ((GVal*)gslot)->type == 0) {
            gv->d = ((GVal*)gslot)->d;
            gv->type = 0;
            rec(0x700A, 1);
            recf(0x700B, gv->d);
        } else {
            rec(0x700A, 0);
            if (gslot) { rec(0x700C, ((GVal*)gslot)->type); recf(0x700D, ((GVal*)gslot)->d); }
        }
    }
}

void __cdecl server_step(void* self, void* other)
{
    InterlockedExchange(&g_seen_server, 1);
    InterlockedExchange(&g_admin_srv_self, (DWORD)self);
    admin_ensure_host_plr_hook();
    admin_ensure_attack_hook();   /* T-005: damage multiplier hook (host, pass-through when off) */
    g_server_orig(self, other);
    admin_process();   /* T-004/T-005: spawn / teleport / cheats only from the host game thread */
}

void __cdecl plr_step(void* self, void* other)
{
    LONG n = InterlockedIncrement(&g_plr_calls);
    if (n == 1) {
        g_ghost_self = (DWORD)self;
        /* The puppet inherits a snapshot of the Player map. If it is created
           while the client is dead, it would stay dead forever, so start it
           alive and let its own status_0 logic decide afterwards. */
        set_num(self, 0x4a4, 0.0);
    }
    if (n == 1) {
        ensure_global_list();
    }
    if (n <= 10) {
        rec(0x7000, (DWORD)n);
        rec(0x7002, (DWORD)self);
        ensure_player_map(self);
    }
    if (n == 2) {
        rec(0x7010, *(DWORD*)VA(0x1957584));
        rec(0x7011, *(DWORD*)VA(0x195758c));
        recf(0x7013, read_builtin(self, *(DWORD*)VA(0x1957584)));
        recf(0x7015, read_builtin(self, *(DWORD*)VA(0x195758c)));
        int t = 0;
        double sp = get_num(self, 0x446, &t);
        rec(0x7016, t); recf(0x7017, sp);
        void* kslot = accessor_call(self, 0x250);
        rec(0x7018, kslot ? (DWORD)((GVal*)kslot)->type : 0xffffffffu);
    }
    if ((n % 30) == 0) {
        int t = 0;
        rec(0x7020, (DWORD)n);
        recf(0x7021, read_builtin(self, *(DWORD*)VA(0x1957584)));
        recf(0x7022, read_builtin(self, *(DWORD*)VA(0x195758c)));
        recf(0x7023, get_num(self, 0x4a4, &t));
        rec(0x7025, (DWORD)t);
        recf(0x7026, get_num(self, 0x446, &t));
    }
    g_plr_orig(self, other);
}

/* Called for every o_plr each frame, right before status_0 runs.
   status_0 has 5 args: (self, other, result, argc, args). */
void __cdecl status0_step(void* self, void* other, void* result, int argc, void* args)
{
    LONG n = InterlockedIncrement(&g_status0_calls);
    if ((DWORD)self == g_ghost_self) {
        static LONG s_frame = 0;
        LONG f = ++s_frame;
        /* drive the ghost from the keys the client sends to the server */
        for (int i = 0; i < 4; ++i)
            set_key_arr(self, i, (g_pred_on && g_keys[i]) ? 1.0 : 0.0);
        if ((f % 30) == 0) {
            rec(0x7140, (DWORD)f);
            recf(0x7141, read_builtin(self, *(DWORD*)VA(0x1957584)));
            recf(0x7142, read_builtin(self, *(DWORD*)VA(0x195758c)));
            rec(0x7143, (DWORD)(g_keys[0] & 0xff) | ((DWORD)(g_keys[1] & 0xff) << 8) |
                         ((DWORD)(g_keys[2] & 0xff) << 16) | ((DWORD)(g_keys[3] & 0xff) << 24));
        }
    }
    if (n <= 3) rec(0x7200, (DWORD)self);
    g_status0_orig(self, other, result, argc, args);
}

void __cdecl sendkey_hook(void* self, void* other, void* result, int argc, void* args)
{
    if (args && argc >= 2) {
        GVal** a = (GVal**)args;
        int code = (int)(a[0] ? a[0]->d : -1);
        int st   = (int)(a[1] ? a[1]->d : -1);
        if (code >= 0 && code < 8) g_keys[code] = (signed char)st;
    }
    if (g_sendkey_orig) g_sendkey_orig(self, other, result, argc, args);
}

void __cdecl skip_evt(void* self, void* other)
{
    LONG n = InterlockedIncrement(&g_skip_calls);
    if (n <= 4) { rec(0x8000, (DWORD)n); rec(0x8001, (DWORD)self); }
}

/* ---- debug overlay (T-002): own thread, own layered window, GDI text ------
   Enabled only by overlay=1 in predict.ini; with overlay=0 (default) no
   thread and no window are created. The game thread only writes the g_ov_*
   values above; everything Win32/GDI happens on this thread. */
#define OV_CLASS    L"FstPredOverlay"
#define OV_W        244
#define OV_H        176
#define OV_LINES    10
#define OV_PAD      8
#define OV_LINE_H   16
#define OV_RADIUS   7

static void ov_fmt100(wchar_t* buf, LONG v)
{
    int neg = v < 0 ? 1 : 0;
    DWORD a = (DWORD)(neg ? -v : v);
    wsprintfW(buf, L"%s%d.%02d", neg ? L"-" : L"", (int)(a / 100), (int)(a % 100));
}

static void ov_fmt10(wchar_t* buf, LONG v)
{
    int neg = v < 0 ? 1 : 0;
    DWORD a = (DWORD)(neg ? -v : v);
    wsprintfW(buf, L"%s%d.%d", neg ? L"-" : L"", (int)(a / 10), (int)(a % 10));
}

static int ov_inside(int x, int y, int w, int h, int r)
{
    if (x < 0 || y < 0 || x >= w || y >= h) return 0;
    int inx = (x < r || x >= w - r);
    int iny = (y < r || y >= h - r);
    if (!(inx && iny)) return 1;
    int cx = x < r ? r : w - r - 1;
    int cy = y < r ? r : h - r - 1;
    int dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

static void ov_render(HWND hwnd, int px, int py)
{
    wchar_t lines[OV_LINES][64];
    wchar_t b1[24], b2[24];
    LONG mode = g_ov_mode;

    wsprintfW(lines[0], L"%s", mode == 1 ? (g_ov_pred ? L"client" : L"client (pred off)") :
              mode == 2 ? L"host (no prediction)" : L"no ghost");
    ov_fmt100(b1, g_ov_srv_x100);   ov_fmt100(b2, g_ov_srv_y100);
    wsprintfW(lines[1], L"srv   %s, %s", b1, b2);
    ov_fmt100(b1, g_ov_ghost_x100); ov_fmt100(b2, g_ov_ghost_y100);
    wsprintfW(lines[2], L"ghost %s, %s", b1, b2);
    ov_fmt100(b1, g_ov_plr_x100);   ov_fmt100(b2, g_ov_plr_y100);
    wsprintfW(lines[3], L"plr   %s, %s", b1, b2);
    ov_fmt100(b1, g_ov_err100);
    wsprintfW(lines[4], L"err   %s", b1);
    wsprintfW(lines[5], L"still %d, %d", (int)g_ov_still_x, (int)g_ov_still_y);
    {
        LONG sd = g_ov_status10;
        int neg = sd < 0 ? 1 : 0;
        DWORD a = (DWORD)(neg ? -sd : sd);
        wsprintfW(lines[6], L"status %s%d.%d  revives %d  snaps %d",
                  neg ? L"-" : L"", (int)(a / 10), (int)(a % 10),
                  (int)g_ov_revives, (int)g_ov_snaps);
    }
    ov_fmt10(b1, g_ov_fps10); ov_fmt10(b2, g_ov_frame_ms10);
    wsprintfW(lines[7], L"fps %s  frame %s ms", b1, b2);
    {
        DWORD now = GetTickCount();
        DWORD tick = (DWORD)g_ov_srv_tick;
        DWORD age = (mode == 1 && tick != 0) ? (DWORD)(now - tick) : 0;
        wsprintfW(lines[8], L"age %u ms", (unsigned)age);
    }
    {
        LONG km = g_ov_keys;
        wchar_t kb[8];
        int kn = 0;
        if (km & 1) kb[kn++] = L'W';
        if (km & 2) kb[kn++] = L'S';
        if (km & 4) kb[kn++] = L'A';
        if (km & 8) kb[kn++] = L'D';
        kb[kn] = 0;
        wsprintfW(lines[9], L"keys 0x%X  %s", (unsigned)km, kn ? kb : L"-");
    }

    HDC screen = GetDC(NULL);
    if (!screen) return;
    HDC mdc = CreateCompatibleDC(screen);
    HDC fdc = CreateCompatibleDC(screen);
    if (!mdc || !fdc) {
        if (mdc) DeleteDC(mdc);
        if (fdc) DeleteDC(fdc);
        ReleaseDC(NULL, screen);
        return;
    }
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = OV_W;
    bmi.bmiHeader.biHeight = -OV_H;      /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* mbits = NULL;
    void* fbits = NULL;
    HBITMAP mbmp = CreateDIBSection(mdc, &bmi, DIB_RGB_COLORS, &mbits, NULL, 0);
    HBITMAP fbmp = CreateDIBSection(fdc, &bmi, DIB_RGB_COLORS, &fbits, NULL, 0);
    HFONT font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    if (mbmp && fbmp && mbits && fbits) {
        HGDIOBJ oldm = SelectObject(mdc, mbmp);
        HGDIOBJ oldf = SelectObject(fdc, fbmp);
        HGDIOBJ oldfont = font ? SelectObject(mdc, font) : NULL;
        memset(mbits, 0, (SIZE_T)OV_W * OV_H * 4);
        SetBkMode(mdc, TRANSPARENT);
        SetTextColor(mdc, RGB(255, 255, 255));
        for (int i = 0; i < OV_LINES; ++i) {
            RECT rc;
            rc.left = OV_PAD;
            rc.top = OV_PAD + i * OV_LINE_H;
            rc.right = OV_W - OV_PAD;
            rc.bottom = rc.top + OV_LINE_H;
            DrawTextW(mdc, lines[i], -1, &rc,
                      DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        }
        GdiFlush();

        /* Composite: dark semi-transparent rounded panel + opaque-ish AA text
           into premultiplied BGRA for UpdateLayeredWindow. */
        BYTE* mp = (BYTE*)mbits;
        DWORD* dp = (DWORD*)fbits;
        const double pa = 220.0 / 255.0;         /* panel alpha */
        const double pR = 28.0 * pa, pG = 30.0 * pa, pB = 36.0 * pa;
        const double tR = 236.0, tG = 240.0, tB = 248.0;
        for (int y = 0; y < OV_H; ++y) {
            for (int x = 0; x < OV_W; ++x) {
                int idx = y * OV_W + x;
                if (!ov_inside(x, y, OV_W, OV_H, OV_RADIUS)) {
                    dp[idx] = 0;
                    continue;
                }
                int cov = mp[idx * 4];
                if (mp[idx * 4 + 1] > cov) cov = mp[idx * 4 + 1];
                if (mp[idx * 4 + 2] > cov) cov = mp[idx * 4 + 2];
                double t = (double)cov / 255.0;
                double a = t + pa * (1.0 - t);
                double r = tR * t + pR * (1.0 - t);
                double g = tG * t + pG * (1.0 - t);
                double b = tB * t + pB * (1.0 - t);
                int ia = (int)(a * 255.0 + 0.5);
                int ir = (int)(r + 0.5);
                int ig = (int)(g + 0.5);
                int ib = (int)(b + 0.5);
                if (ia > 255) ia = 255;
                if (ir > 255) ir = 255;
                if (ig > 255) ig = 255;
                if (ib > 255) ib = 255;
                dp[idx] = ((DWORD)ia << 24) | ((DWORD)ir << 16) |
                          ((DWORD)ig << 8) | (DWORD)ib;
            }
        }
        BLENDFUNCTION bf;
        bf.BlendOp = AC_SRC_OVER;
        bf.BlendFlags = 0;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        POINT ptDst, ptSrc;
        ptDst.x = px; ptDst.y = py;
        ptSrc.x = 0; ptSrc.y = 0;
        SIZE sz;
        sz.cx = OV_W; sz.cy = OV_H;
        UpdateLayeredWindow(hwnd, screen, &ptDst, &sz, fdc, &ptSrc, 0, &bf, ULW_ALPHA);

        if (oldfont) SelectObject(mdc, oldfont);
        SelectObject(mdc, oldm);
        SelectObject(fdc, oldf);
    }
    if (font) DeleteObject(font);
    if (mbmp) DeleteObject(mbmp);
    if (fbmp) DeleteObject(fbmp);
    DeleteDC(mdc);
    DeleteDC(fdc);
    ReleaseDC(NULL, screen);
}

static LRESULT CALLBACK ov_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCHITTEST:    return HTTRANSPARENT;   /* click-through */
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;  /* never take focus */
    case WM_ERASEBKGND:   return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

typedef struct {
    DWORD pid;
    HWND  skip;
    HWND  best;
    LONG  best_area;
} ov_find_t;

static BOOL CALLBACK ov_find_cb(HWND h, LPARAM lp)
{
    ov_find_t* f = (ov_find_t*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || h == f->skip) return TRUE;
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    RECT rc;
    if (!GetWindowRect(h, &rc)) return TRUE;
    LONG w = rc.right - rc.left, hh = rc.bottom - rc.top;
    if (w < 200 || hh < 200) return TRUE;
    LONG area = w * hh;
    if (area > f->best_area) {
        f->best_area = area;
        f->best = h;
    }
    return TRUE;
}

/* the game window is the largest visible top-level window of this process */
static HWND ov_find_game(HWND skip)
{
    ov_find_t f;
    f.pid = GetCurrentProcessId();
    f.skip = skip;
    f.best = NULL;
    f.best_area = 0;
    EnumWindows(ov_find_cb, (LPARAM)&f);
    return f.best;
}

static DWORD WINAPI overlay_thread(LPVOID p)
{
    (void)p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    /* wait until client_step has reported the role (client / host / no ghost) */
    for (int i = 0; i < 100 && g_ov_mode == 0; ++i) Sleep(100);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ov_wndproc;
    wc.hInstance = g_hinst;
    wc.lpszClassName = OV_CLASS;
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        OV_CLASS, L"fst overlay", WS_POPUP,
        0, 0, OV_W, OV_H, NULL, NULL, g_hinst, NULL);
    if (!hwnd) return 0;

    int shown = 0, last_x = 0, last_y = 0;
    HWND game = NULL;
    MSG msg;
    for (;;) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g_ov_show) {
            /* hidden by key_overlay (or never shown): no drawing, no GDI */
            if (shown) { ShowWindow(hwnd, SW_HIDE); shown = 0; }
            Sleep(100);
            continue;
        }
        if (!game || !IsWindow(game) || !IsWindowVisible(game))
            game = ov_find_game(hwnd);
        if (game && IsIconic(game)) {
            if (shown) { ShowWindow(hwnd, SW_HIDE); shown = 0; }
            Sleep(100);
            continue;
        }
        if (game) {
            RECT rc;
            if (GetWindowRect(game, &rc)) {
                int px = rc.left + g_cfg_overlay_x;
                int py = rc.top + g_cfg_overlay_y;
                if (!shown) {
                    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                    SetWindowPos(hwnd, HWND_TOPMOST, px, py, OV_W, OV_H,
                                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                    shown = 1; last_x = px; last_y = py;
                } else if (px != last_x || py != last_y) {
                    SetWindowPos(hwnd, HWND_TOPMOST, px, py, OV_W, OV_H,
                                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                    last_x = px; last_y = py;
                }
                ov_render(hwnd, px, py);
            }
        } else if (shown) {
            ShowWindow(hwnd, SW_HIDE);
            shown = 0;
        }
        Sleep(100);
    }
done:
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    return 0;
}

static BOOL hook_one(DWORD va, void* detour, orig_t* orig)
{
    BYTE* target = VA(va);
    BYTE* tr = (BYTE*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tr) return FALSE;
    memcpy(tr, target, 6);
    tr[6] = 0xE9;
    *(DWORD*)(tr + 7) = (DWORD)((target + 6) - (tr + 11));
    *orig = (orig_t)tr;
    DWORD old = 0;
    if (!VirtualProtect(target, 6, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    target[0] = 0xE9;
    *(DWORD*)(target + 1) = (DWORD)((BYTE*)detour - (target + 5));
    target[5] = 0x90;
    VirtualProtect(target, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 6);
    FlushInstructionCache(GetCurrentProcess(), tr, 16);
    return TRUE;
}

/* ---- hot keys (T-003): own thread, GetAsyncKeyState, game window only -----
   Created only when at least one key is configured (or lazily started with
   the overlay). Acts only while this process owns the foreground window and
   on a fresh press (0 -> 1) with a 250 ms debounce; keys are never swallowed. */
static void start_overlay_thread(void)
{
    if (InterlockedCompareExchange(&g_ov_thread_started, 1, 0) == 0)
        CreateThread(NULL, 0, overlay_thread, NULL, 0, NULL);
}

static int key_is_down(int vk)
{
    if (!vk) return 0;
    return (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
}

static void act_overlay_toggle(void)
{
    LONG ns = g_ov_show ? 0 : 1;
    g_ov_show = ns;
    rec(0xAAAA0020, ns ? 1 : 2);      /* 1 = overlay on, 2 = overlay off */
    if (ns) start_overlay_thread();   /* lazy creation of window + thread */
}

static void act_predict_toggle(void)
{
    if (g_ov_mode == 2) {
        /* host: prediction must stay off, the key is ignored */
        rec(0xAAAA0020, 6);
        return;
    }
    LONG np = g_pred_on ? 0 : 1;
    g_pred_on = np;
    rec(0xAAAA0020, np ? 3 : 4);      /* 3 = pred on, 4 = pred off */
}

static void act_reload(void)
{
    cfg_load();                        /* reset to defaults + parse the file */
    rec(0xAAAA0020, 5);               /* 5 = reload */
}

static DWORD WINAPI key_thread(LPVOID p)
{
    (void)p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    DWORD mypid = GetCurrentProcessId();
    DWORD last_trig = 0;
    int prev_ov = 0, prev_pred = 0, prev_rel = 0, prev_mn = 0;
    for (;;) {
        int kov = g_cfg_key_overlay, kpr = g_cfg_key_predict, krel = g_cfg_key_reload;
        int kmn = g_cfg_key_menu;
        if (!kov && !kpr && !krel && !kmn) return 0;   /* all keys disabled: no polling */
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        if (pid != mypid) {
            /* another window is active: do not poll, forget held keys */
            prev_ov = prev_pred = prev_rel = prev_mn = 0;
            Sleep(50);
            continue;
        }
        DWORD now = GetTickCount();
        if (admin_fg_is_menu(fg)) {
            /* the admin menu is focused: T-003 hotkeys must not fire from typing;
               only key_menu (close the menu) is polled here */
            prev_ov = prev_pred = prev_rel = 0;
            int d_mn = kmn ? key_is_down(kmn) : 0;
            int t_mn = d_mn && !prev_mn;
            prev_mn = d_mn;
            if (t_mn && (DWORD)(now - last_trig) >= 250u) {
                last_trig = now;
                admin_request_toggle();
            }
            Sleep(50);
            continue;
        }
        int d_ov = kov ? key_is_down(kov) : 0;
        int d_pr = kpr ? key_is_down(kpr) : 0;
        int d_rl = krel ? key_is_down(krel) : 0;
        int d_mn = kmn ? key_is_down(kmn) : 0;
        int t_ov = d_ov && !prev_ov, t_pr = d_pr && !prev_pred;
        int t_rl = d_rl && !prev_rel, t_mn = d_mn && !prev_mn;
        prev_ov = d_ov; prev_pred = d_pr; prev_rel = d_rl; prev_mn = d_mn;
        if ((t_ov || t_pr || t_rl || t_mn) && (DWORD)(now - last_trig) >= 250u) {
            last_trig = now;
            if (t_rl) {
                act_reload();
                /* keys may have changed: re-read held state so a key that is
                   still down does not trigger again, and a newly disabled key
                   is dropped at once */
                prev_ov = g_cfg_key_overlay ? key_is_down(g_cfg_key_overlay) : 0;
                prev_pred = g_cfg_key_predict ? key_is_down(g_cfg_key_predict) : 0;
                prev_rel = g_cfg_key_reload ? key_is_down(g_cfg_key_reload) : 0;
                prev_mn = g_cfg_key_menu ? key_is_down(g_cfg_key_menu) : 0;
                Sleep(50);
                continue;
            }
            if (t_mn) admin_request_toggle();
            if (t_ov) act_overlay_toggle();
            if (t_pr) act_predict_toggle();
        }
        Sleep(50);
    }
}

static void install_rest(void)
{
    rec(0xAAAA0004, hook_one(0xd94f80, (void*)plr_step,   &g_plr_orig)    ? 1 : 0);
    rec(0xAAAA0006, hook_one(0x757b00, (void*)status0_step, (orig_t*)&g_status0_orig) ? 1 : 0);
    rec(0xAAAA0007, hook_one(0x899d30, (void*)sendkey_hook, (orig_t*)&g_sendkey_orig) ? 1 : 0);
    DWORD okmask = 0;
    for (int i = 0; i < (int)(sizeof(g_skip_va)/sizeof(g_skip_va[0])); ++i) {
        if (hook_one(g_skip_va[i], (void*)skip_evt, &g_skip_orig[i])) okmask |= (1u << i);
    }
    rec(0xAAAA0005, okmask);
}

static DWORD WINAPI install_thread(LPVOID p)
{
#ifdef FST_LOG
    {
        char path[MAX_PATH];
        wsprintfA(path, "C:\\ftsn\\hook\\pred_%lu.bin", GetCurrentProcessId());
        g_h = CreateFileA(path,
                          GENERIC_WRITE, FILE_SHARE_READ, NULL,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
#endif
    cfg_load();   /* predict.ini next to this DLL, before any hook is installed */
    AddVectoredExceptionHandler(1, veh);
    Sleep(500);
    g_base = (BYTE*)GetModuleHandleA(NULL);
    rec(0xAAAA0002, (DWORD)g_base);
    rec(0xAAAA0003, hook_one(0xca1ba0, (void*)client_step, &g_client_orig) ? 1 : 0);
    LONG sok = hook_one(0xd40d80, (void*)server_step, &g_server_orig) ? 1 : 0;
    InterlockedExchange(&g_server_hook_ok, sok);
    rec(0xAAAA0008, (DWORD)sok);
    g_pred_on = g_cfg_predict ? 1 : 0;
    if (g_cfg_overlay) {
        g_ov_show = 1;
        start_overlay_thread();
    }
    if (g_cfg_key_overlay || g_cfg_key_predict || g_cfg_key_reload || g_cfg_key_menu)
        CreateThread(NULL, 0, key_thread, NULL, 0, NULL);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = h;
        DisableThreadLibraryCalls(h);
        CreateThread(NULL, 0, install_thread, NULL, 0, NULL);
    }
    return TRUE;
}
