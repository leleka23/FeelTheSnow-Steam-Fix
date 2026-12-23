/* T-004: admin menu (host only) - spawn objects and teleport the host player.
   Included from fst_predict.c after create_depth()/set_pos() helpers.
   Window thread only fills g_adm; world changes run in server_step (game
   thread) via admin_process(). */
#ifndef FST_ADMIN_H
#define FST_ADMIN_H

#include "fst_objtab.h"

static volatile LONG g_admin_srv_self = 0;
static volatile LONG g_ch_god = 0;      /* T-005: HP lock (host) */
static volatile LONG g_host_plr = 0;
static orig_t g_plr_orig_host = 0;
static volatile LONG g_host_plr_hook = 0;
static volatile LONG g_host_plr_n = 0;
static volatile LONG g_host_x100 = 0, g_host_y100 = 0;
static volatile LONG g_host_dir_x = 1, g_host_dir_y = 0;
static double g_host_prev_x = 0, g_host_prev_y = 0;
static volatile LONG g_host_have_prev = 0;

static int admin_is_host(void)
{
    return (g_server_hook_ok && g_seen_server) ? 1 : 0;
}

/* ---- host o_plr tracking (installed from server_step on the host) -------- */
static void __cdecl plr_step_host(void* self, void* other)
{
    g_plr_orig_host(self, other);
    LONG seen = InterlockedCompareExchange(&g_host_plr_n, 0, 0);
    if (seen == 0) {
        InterlockedExchange(&g_host_plr, (DWORD)self);
        InterlockedIncrement(&g_host_plr_n);
        rec(0xAAAA0033, (DWORD)self);
    } else if ((DWORD)self != (DWORD)g_host_plr && seen == 1) {
        InterlockedIncrement(&g_host_plr_n);
        rec(0xAAAA0034, (DWORD)self);
    }
    if ((DWORD)self == (DWORD)g_host_plr) {
        double x = read_builtin(self, *(DWORD*)VA(0x1957584));
        double y = read_builtin(self, *(DWORD*)VA(0x195758c));
        double dx = x - g_host_prev_x, dy = y - g_host_prev_y;
        if (g_host_have_prev) {
            if (dx > 0.2 || dx < -0.2 || dy > 0.2 || dy < -0.2) {
                if (dx >= dy && dx >= -dy) { g_host_dir_x = (dx > 0) ? 1 : -1; g_host_dir_y = 0; }
                else if (-dx >= dy && -dx >= -dy) { g_host_dir_x = (dx > 0) ? 1 : -1; g_host_dir_y = 0; }
                else if (dy >= 0.2) { g_host_dir_y = 1; g_host_dir_x = 0; }
                else if (dy <= -0.2) { g_host_dir_y = -1; g_host_dir_x = 0; }
            }
        }
        g_host_prev_x = x; g_host_prev_y = y;
        InterlockedExchange(&g_host_have_prev, 1);
        InterlockedExchange(&g_host_x100, ov_fix100(x));
        InterlockedExchange(&g_host_y100, ov_fix100(y));
    }
}

static void admin_ensure_host_plr_hook(void)
{
    if (InterlockedCompareExchange(&g_host_plr_hook, 1, 0) == 0) {
        LONG ok = hook_one(0xd94f80, (void*)plr_step_host, &g_plr_orig_host) ? 1 : 0;
        rec(0xAAAA0035, (DWORD)ok);
        if (!ok) InterlockedExchange(&g_host_plr_hook, 0);
    }
}

/* ---- request mailbox: UI thread -> game thread --------------------------- */
typedef struct {
    volatile LONG state;      /* 0 idle, 1 new, 2 in game thread, 3 done */
    LONG type;                /* 1 spawn, 2 teleport */
    LONG obj;
    LONG count;
    LONG use_xy;
    double x, y;              /* request coords (use_xy) */
    LONG res_code;            /* 1 spawn ok, 2 spawn fail, 3 tp ok, 4 tp fail */
    LONG res_err;             /* negative error code on fail */
    LONG res_count;           /* created objects */
    LONG res_req;             /* requested count */
    LONG res_first_id;        /* instance id of the first created object */
    double res_x, res_y;      /* teleport target / spawn x,y */
} AdmReq;

static AdmReq g_adm;
static void admin_cheats_tick(void);

static const char* admin_obj_name(LONG obj)
{
    for (int i = 0; i < OBJ_NAME_COUNT; ++i)
        if ((LONG)g_obj_names[i].id == obj) return g_obj_names[i].name;
    return 0;
}

static void admin_process(void)
{
    admin_cheats_tick();
    if (InterlockedCompareExchange(&g_adm.state, 2, 1) != 1) return;
    LONG type = g_adm.type;
    LONG code = 0, err = 0, cnt = 0, first = 0;
    double rx = 0, ry = 0;
    if (type == 1) {
        void* ctx = (void*)g_client_self;
        if (!ctx) ctx = (void*)g_admin_srv_self;
        LONG obj = g_adm.obj, n = g_adm.count, use_xy = g_adm.use_xy;
        const char* nm = admin_obj_name(obj);
        if (!ctx) { err = -1; }
        else if (!nm) { err = -2; }
        else if (n < 1 || n > 20) { err = -3; }
        else {
            double bx = g_adm.x, by = g_adm.y;
            if (!use_xy) {
                void* hp = (void*)g_host_plr;
                if (!hp) { err = -4; }
                else {
                    double px = read_builtin(hp, *(DWORD*)VA(0x1957584));
                    double py = read_builtin(hp, *(DWORD*)VA(0x195758c));
                    LONG dx = g_host_dir_x, dy = g_host_dir_y;
                    if (dx == 0 && dy == 0) dx = 1;
                    bx = px + (double)dx * 48.0;
                    by = py + (double)dy * 48.0;
                }
            }
            if (!err) {
                LONG dx = g_host_dir_x, dy = g_host_dir_y;
                if (!use_xy && dx == 0) dy = (dy == 0) ? 0 : dy;
                for (LONG i = 0; i < n; ++i) {
                    double xi = bx, yi = by;
                    if (!use_xy) {
                        if (dx != 0) xi += (double)dx * 24.0 * (double)i;
                        else if (dy != 0) yi += (double)dy * 24.0 * (double)i;
                        else xi += 24.0 * (double)i;
                    }
                    double r = create_depth(xi, yi, 0.0, (double)obj);
                    if (r > 0.0) {
                        if (!cnt) { first = (LONG)r; rx = xi; ry = yi; }
                        cnt++;
                    }
                }
                if (!cnt) err = -5;
                else {
                    code = 1; g_adm.res_req = n;
                    recf(0xAAAA003A, rx);
                    recf(0xAAAA003B, ry);
                }
            }
        }
        if (err) code = 2;
    } else if (type == 2) {
        double x = g_adm.x, y = g_adm.y;
        void* hp = (void*)g_host_plr;
        if (!(x == x) || !(y == y) || x < -100000.0 || x > 100000.0 ||
            y < -100000.0 || y > 100000.0) { err = -6; }
        else if (!hp) { err = -4; }
        else {
            double bx = read_builtin(hp, *(DWORD*)VA(0x1957584));
            double by = read_builtin(hp, *(DWORD*)VA(0x195758c));
            recf(0xAAAA0036, bx);
            recf(0xAAAA0037, by);
            set_pos(hp, x, y);
            rx = x; ry = y; code = 3;
            double ax = read_builtin(hp, *(DWORD*)VA(0x1957584));
            double ay = read_builtin(hp, *(DWORD*)VA(0x195758c));
            recf(0xAAAA0038, ax);
            recf(0xAAAA0039, ay);
            InterlockedExchange(&g_host_x100, ov_fix100(x));
            InterlockedExchange(&g_host_y100, ov_fix100(y));
        }
        if (err) code = 4;
    }
    g_adm.res_code = code;
    g_adm.res_err = err;
    g_adm.res_count = cnt;
    g_adm.res_first_id = first;
    g_adm.res_x = rx;
    g_adm.res_y = ry;
    InterlockedExchange(&g_adm.state, 3);
    rec(0xAAAA0031, (DWORD)code);
    rec(0xAAAA0032, (DWORD)(cnt ? cnt : (first ? first : (DWORD)err)));
}

/* T-005: cheat flags (UI thread -> host game thread) ---------------------- */
static volatile LONG g_ch_antihunger = 0;
static volatile LONG g_ch_stamina = 0;
static volatile LONG g_ch_mana = 0;
static volatile LONG g_ch_cd = 0;
static volatile LONG g_ch_hit_x10 = 0;      /* 0 = off, else damage x (n/10) */
static volatile LONG g_ch_time_pending = 0;
static double g_ch_time_hour = 12.0;

/* T-005: ds_map "Player" helpers (same calls as probe_map.c / probe_map.log) */
typedef void (__cdecl *mkstr_t)(GVal* dst, const char* src);
typedef void (__cdecl *rel_t)(GVal* v);
static unsigned g_map_h_find = 0, g_map_h_replace = 0;
static volatile LONG g_map_ready = 0;

static int admin_find_fn(const char* name, unsigned* out_idx)
{
    unsigned char* tab = *(unsigned char**)VA(0x1c105e4);
    int cnt = *(int*)VA(0x1c105e8);
    if (!tab || cnt <= 0 || cnt > 20000) return 0;
    for (int i = 0; i < cnt; ++i) {
        unsigned char* e = tab + (SIZE_T)i * 0x4c;
        const char* s = (const char*)e;
        int k = 0;
        while (name[k] && s[k] == name[k]) k++;
        if (!name[k] && !s[k]) { *out_idx = (unsigned)i; return 1; }
    }
    return 0;
}

static int admin_map_init(void)
{
    if (InterlockedCompareExchange(&g_map_ready, 0, 0)) return 1;
    unsigned a = 0, b = 0;
    if (admin_find_fn("ds_map_find_value", &a) && admin_find_fn("ds_map_replace", &b)) {
        g_map_h_find = a;
        g_map_h_replace = b;
        InterlockedExchange(&g_map_ready, 1);
        rec(0xAAAA0044, a);
        rec(0xAAAA0044, b);
        return 1;
    }
    return 0;
}

static int admin_map_get(void* self, GVal* mapv, const char* key, double* out)
{
    GVal k, res;
    memset(&k, 0, sizeof(k));
    ((mkstr_t)VA(0x158dc60))(&k, key);
    memset(&res, 0, sizeof(res)); res.type = 5;
    GVal* args[2] = { mapv, &k };
    ((disp_t)VA(0x158d530))(self, self, &res, 2, (int)g_map_h_find, (void**)args);
    int ok = (res.type == 0);
    if (ok) *out = res.d;
    ((rel_t)VA(0x401070))(&res);
    ((rel_t)VA(0x401070))(&k);
    return ok;
}

static int admin_map_put(void* self, GVal* mapv, const char* key, double val)
{
    GVal k, v, res;
    memset(&k, 0, sizeof(k));
    ((mkstr_t)VA(0x158dc60))(&k, key);
    memset(&v, 0, sizeof(v)); v.d = val; v.type = 0;
    memset(&res, 0, sizeof(res)); res.type = 5;
    GVal* args[3] = { mapv, &k, &v };
    ((disp_t)VA(0x158d530))(self, self, &res, 3, (int)g_map_h_replace, (void**)args);
    int ok = (res.type == 0);
    ((rel_t)VA(0x401070))(&res);
    ((rel_t)VA(0x401070))(&k);
    return ok;
}

/* T-005: GML global variable (base + idx*16; slow path via accessor_call) */
static GVal* admin_gvar(unsigned idx)
{
    void* g = *(void**)VA(0x19f65f8);
    if (!g) return 0;
    BYTE* base = *(BYTE**)((BYTE*)g + 4);
    if (base) return (GVal*)(base + (SIZE_T)idx * 16);
    return (GVal*)accessor_call(g, idx);
}

static void admin_skill_key(char* buf, int i)
{
    const char* p = "SkillKD";
    int k = 0;
    while (p[k]) { buf[k] = p[k]; k++; }
    if (i >= 10) buf[k++] = (char)('0' + i / 10);
    buf[k++] = (char)('0' + i % 10);
    buf[k] = 0;
}

/* T-005 strong hit: hook attack_target (self, other, result, argc, args),
   args[2] is the damage GVal* (real). Multiplies damage of the host player. */
static script_t g_attack_target_orig = 0;
static volatile LONG g_t005_attack_hook = 0;
static volatile LONG g_t005_hits = 0;
static volatile LONG g_t005_calls = 0;
static script_t g_status4_orig = 0;
static volatile LONG g_status4_hook_ok = 0;
static volatile LONG g_status4_calls = 0;
static volatile LONG g_status4_host_calls = 0;
static volatile LONG g_t005_all_calls = 0;

static void __cdecl status4_hook(void* self, void* other, void* result, int argc, void* args)
{
    LONG n = InterlockedIncrement(&g_status4_calls);
    if ((DWORD)self == (DWORD)g_host_plr) {
        LONG h = InterlockedIncrement(&g_status4_host_calls);
        if (h <= 10) { rec(0xAAAA00E2, h); rec(0xAAAA00E3, (DWORD)other); }
    }
    if (n <= 12) { rec(0xAAAA00E0, (DWORD)self); rec(0xAAAA00E1, (DWORD)other); }
    g_status4_orig(self, other, result, argc, args);
}

static void __cdecl attack_target_hook(void* self, void* other, void* result, int argc, void* args)
{
    LONG m = InterlockedCompareExchange(&g_ch_hit_x10, 0, 0);
    LONG all = InterlockedIncrement(&g_t005_all_calls);
    if (argc >= 3 && args) {
        GVal** a = (GVal**)args;
        if (a && a[2] && all <= 12) {
            rec(0xAAAA00E5, (DWORD)argc);
            rec(0xAAAA00E6, (DWORD)self);
            rec(0xAAAA00E7, (DWORD)other);
            rec(0xAAAA00E8, (DWORD)a[0]);
            rec(0xAAAA00E9, a[0] ? a[0]->type : 0xdead);
            rec(0xAAAA00EA, (DWORD)a[1]);
            rec(0xAAAA00EB, a[1] ? a[1]->type : 0xdead);
            rec(0xAAAA00EC, a[2]->type);
            recf(0xAAAA00ED, a[2]->d);
        }
    }
    if (m > 0 && argc >= 3 && args) {
        GVal** a = (GVal**)args;
        if (a && a[2]) {
            LONG n = InterlockedIncrement(&g_t005_calls);
            if (n <= 10) {
                rec(0xAAAA004A, (DWORD)self);
                rec(0xAAAA004B, (DWORD)other);
                rec(0xAAAA004C, (DWORD)a[0]);
                rec(0xAAAA004D, a[2]->type);
                recf(0xAAAA004E, a[2]->d);
            }
            if ((a[2]->type & 0xffffffu) == 0 && a[2]->d > 0.0 &&
                (DWORD)self == (DWORD)g_host_plr) {
                double old = a[2]->d;
                double nv = old * ((double)m / 10.0);
                if (nv > old && nv < 1e12) {
                    a[2]->d = nv;
                    LONG h = InterlockedIncrement(&g_t005_hits);
                    if (h <= 10) { recf(0xAAAA0048, old); recf(0xAAAA0049, nv); }
                }
            }
        }
    }
    g_attack_target_orig(self, other, result, argc, args);
}

static void admin_ensure_attack_hook(void)
{
    if (InterlockedCompareExchange(&g_t005_attack_hook, 1, 0) == 0) {
        /* attack_target VA 0x6e1d40, first 6 bytes: push ebp; mov ebp,esp; push ebx; push edi; push esi */
        LONG ok = hook_one(0x6e1d40, (void*)attack_target_hook, (orig_t*)&g_attack_target_orig) ? 1 : 0;
        rec(0xAAAA0043, (DWORD)ok);
        if (!ok) InterlockedExchange(&g_t005_attack_hook, 0);
        LONG ok4 = hook_one(0x7f5950, (void*)status4_hook, (orig_t*)&g_status4_orig) ? 1 : 0;
        InterlockedExchange(&g_status4_hook_ok, ok4);
        rec(0xAAAA00E4, (DWORD)ok4);
        /* reset stats */
        InterlockedExchange(&g_status4_calls, 0);
        InterlockedExchange(&g_status4_host_calls, 0);
        InterlockedExchange(&g_t005_all_calls, 0);
    }
}

/* T-005: move host time of day (hour 0..24) by rewriting the Time global.
   Host: time = Time mod day_size; hour = time / hour_size; hour_size = day_size/24.
   The map "Player[Time]" is refreshed from the Time global by o_server_Step_0. */
/* o_server instance variable (day_size/hour_size/time live on o_server self,
   global.Time/Dark live on the global object at 0x19f65f8). */
static GVal* admin_ivar(unsigned idx)
{
    void* s = (void*)g_admin_srv_self;
    if (!s) return 0;
    return (GVal*)accessor_call(s, idx);
}

static int admin_apply_time(double hour)
{
    GVal* gt = admin_gvar(0x516);    /* global Time */
    GVal* gday = admin_ivar(0x109);  /* o_server.day_size */
    GVal* ghour = admin_ivar(0x21a); /* o_server.hour_size */
    GVal* gtime = admin_ivar(0x515); /* o_server.time */
    GVal* gstart = admin_ivar(0x493);/* o_server.start_time (= hour_size*6) */
    if (!gt || !gday || !ghour) { rec(0xAAAA0045, 0); return 0; }
    double day = gday->d, hs = ghour->d;
    recf(0xAAAA0078, day);
    recf(0xAAAA0079, hs);
    rec(0xAAAA007B, (DWORD)(gday->type & 0xffffff));
    rec(0xAAAA007C, (DWORD)(ghour->type & 0xffffff));
    if ((gday->type & 0xffffffu) != 0 || (ghour->type & 0xffffffu) != 0 ||
        !(day > 1.0) || day > 1e5 || !(hs > 0.0) || hs > 1e4) {
        rec(0xAAAA0045, 1); return 0;
    }
    if ((gt->type & 0xffffffu) != 0) { rec(0xAAAA0045, 2); return 0; }
    double st = 0.0;
    if (gstart && (gstart->type & 0xffffffu) == 0 && gstart->d >= 0.0 && gstart->d <= day)
        st = gstart->d;
    while (hour < 0.0) hour += 24.0;
    while (hour >= 24.0) hour -= 24.0;
    double now = gt->d;
    if (!(now >= 0.0) || now > 1e9) now = 0.0;
    double k = (double)(long long)(now / day);
    if (k * day > now) k -= 1.0;
    double base = k * day;
    /* game: time = (Time + start_time) mod day_size; hour = time / hour_size */
    double newt = base + hour * hs - st;
    if (newt < base) newt += day;
    if (newt < 0.0) newt += day;
    double old = now;
    recf(0xAAAA0046, old);
    recf(0xAAAA0047, newt);
    gt->d = newt;
    gt->type = 0;
    if (gtime && (gtime->type & 0xffffffu) == 0) {
        double nt = hour * hs;
        if (nt >= day) nt -= day;
        if (nt < 0.0) nt += day;
        gtime->d = nt;
    }
    return 1;
}

/* T-005: apply active cheats every host game tick (server_step -> here). */
static void admin_cheats_tick(void)
{
    void* hp = (void*)g_host_plr;
    if (!hp) return;
    if (InterlockedCompareExchange(&g_ch_god, 0, 0)) {
        void* slot = accessor_call(hp, 0x21c);
        if (slot) {
            GVal* g = (GVal*)slot;
            if (g->type == 0 && g->d < 100.0) {
                double cur = g->d;
                g->d = 100.0;
                recf(0xAAAA0041, cur);
            }
        }
    }
    LONG m = InterlockedCompareExchange(&g_ch_hit_x10, 0, 0);
    if (m > 0 || InterlockedCompareExchange(&g_t005_attack_hook, 0, 0)) admin_ensure_attack_hook();
    int pend_time = InterlockedExchange(&g_ch_time_pending, 0);
    double hour = g_ch_time_hour;
    static LONG s_tick = 0;
    s_tick++;
    int hunger = g_ch_antihunger || g_ch_god;
    int stam = g_ch_stamina;
    int mana = g_ch_mana;
    int cd = g_ch_cd;
    int need = pend_time || hunger || stam || mana || cd;
#ifdef FST_LOG
    if ((s_tick % 120) == 0) {
        GVal* gt = admin_gvar(0x516), *gdark = admin_gvar(0xf5);
        GVal* gtime = admin_ivar(0x515), *gday = admin_ivar(0x109), *ghour = admin_ivar(0x21a);
        GVal* gstart = admin_ivar(0x493);
        if (gt) recf(0xAAAA0060, gt->d);
        if (gtime && (gtime->type & 0xffffffu) == 0) recf(0xAAAA0061, gtime->d);
        if (gdark && (gdark->type & 0xffffffu) == 0) recf(0xAAAA0062, gdark->d);
        if (gday && (gday->type & 0xffffffu) == 0) recf(0xAAAA0070, gday->d);
        if (ghour && (ghour->type & 0xffffffu) == 0) recf(0xAAAA0071, ghour->d);
        if (gstart && (gstart->type & 0xffffffu) == 0) recf(0xAAAA0072, gstart->d);
        recf(0xAAAA00F0, read_builtin(hp, *(DWORD*)VA(0x1957584)));
        recf(0xAAAA00F1, read_builtin(hp, *(DWORD*)VA(0x195758c)));
        rec(0xAAAA00F4, (DWORD)InterlockedCompareExchange(&g_status4_calls, 0, 0));
        rec(0xAAAA00F5, (DWORD)InterlockedCompareExchange(&g_status4_host_calls, 0, 0));
        rec(0xAAAA00F6, (DWORD)InterlockedCompareExchange(&g_t005_all_calls, 0, 0));
        rec(0xAAAA00F7, (DWORD)InterlockedCompareExchange(&g_t005_hits, 0, 0));
        { int st = 0; double sd = get_num(hp, 0x4a4, &st); recf(0xAAAA00F8, sd); }
        if (s_tick == 120) {
            /* one-time probe: global object (A0..A9 types, C0..C9 values)
               vs o_server instance (B0..B9 types, D0..D9 values) */
            static const unsigned probes[10] = { 0x109, 0x21a, 0x493, 0x515, 0x516, 0xf5, 0xf7, 0xf8, 0xf9, 0xfa };
            for (int pi = 0; pi < 10; ++pi) {
                GVal* a = admin_gvar(probes[pi]);
                GVal* b = admin_ivar(probes[pi]);
                rec(0xAAAA00A0 + pi, a ? (a->type & 0xffffffu) : 0xffffffffu);
                rec(0xAAAA00B0 + pi, b ? (b->type & 0xffffffu) : 0xffffffffu);
                if (a && (a->type & 0xffffffu) == 0) recf(0xAAAA00C0 + pi, a->d);
                if (b && (b->type & 0xffffffu) == 0) recf(0xAAAA00D0 + pi, b->d);
            }
        }
        if (admin_map_init()) {
            void* sl = accessor_call(hp, 0x33d);
            if (sl && ((GVal*)sl)->type == 0) {
                GVal* mv = (GVal*)sl;
                double v = 0.0;
                if (admin_map_get(hp, mv, "Satiety", &v)) recf(0xAAAA0065, v);
                if (admin_map_get(hp, mv, "Stamina", &v)) recf(0xAAAA0066, v);
                if (admin_map_get(hp, mv, "MP", &v)) recf(0xAAAA0067, v);
                if (admin_map_get(hp, mv, "Time", &v)) recf(0xAAAA0068, v);
                if (admin_map_get(hp, mv, "MaxStamina", &v)) recf(0xAAAA0069, v);
                if (admin_map_get(hp, mv, "MaxMP", &v)) recf(0xAAAA006A, v);
                if (admin_map_get(hp, mv, "SkillKD0", &v)) recf(0xAAAA006B, v);
                if (admin_map_get(hp, mv, "HP", &v)) recf(0xAAAA00F2, v);
                if (admin_map_get(hp, mv, "MaxHP", &v)) recf(0xAAAA00F3, v);
            }
        }
    }
#endif
    if (pend_time) {
        int ok = admin_apply_time(hour);
        rec(0xAAAA0050, ok ? 1 : 0);
    }
    if (!need) return;
    static int s_in_map = 0;
    if (pend_time && !hunger && !stam && !mana && !cd && !s_in_map) return;
    if ((s_tick % 2) != 0 && !s_in_map) return;
    s_in_map = 0;
    if (!admin_map_init()) return;
    void* slot = accessor_call(hp, 0x33d);
    if (!slot) return;
    GVal* mapv = (GVal*)slot;
    if (mapv->type != 0) return;
    s_in_map = 1;
    if (hunger) {
        double v = 0.0;
        {
            static int s_hpdbg = 0;
            if (s_hpdbg < 3) {
                s_hpdbg++;
                double hpv = -1.0, mhp = -1.0, mhpv = -1.0;
                GVal* gslot = (GVal*)accessor_call(hp, 0x21c);
                if (gslot) hpv = gslot->d;
                recf(0xAAAA0090, hpv);
                if (admin_map_get(hp, mapv, "HP", &mhp)) recf(0xAAAA0091, mhp);
                if (admin_map_get(hp, mapv, "MaxHP", &mhpv)) recf(0xAAAA0092, mhpv);
            }
        }
        if (admin_map_get(hp, mapv, "Satiety", &v)) {
            if (v < 100.0) {
                admin_map_put(hp, mapv, "Satiety", 100.0);
                static int s_sat = 0;
                if (++s_sat <= 3) recf(0xAAAA0042, v);
            }
        }
    }
    if (InterlockedCompareExchange(&g_ch_god, 0, 0)) {
        /* god: keep the persistent map HP at MaxHP (death check uses it) */
        double mx = 0.0, cur = 0.0;
        if (admin_map_get(hp, mapv, "MaxHP", &mx) && mx > 0.0 && mx < 1e6) {
            if (!admin_map_get(hp, mapv, "HP", &cur) || cur < mx) {
                admin_map_put(hp, mapv, "HP", mx);
                static int s_godmap = 0;
                if (++s_godmap <= 3) { recf(0xAAAA0093, cur); recf(0xAAAA0094, mx); }
            }
        }
    }
    if (stam) {
        double v = 0.0, mx = 0.0;
        if (admin_map_get(hp, mapv, "Stamina", &v) && admin_map_get(hp, mapv, "MaxStamina", &mx)) {
            if (mx > 0.0 && v < mx) {
                admin_map_put(hp, mapv, "Stamina", mx);
                static int s_st = 0;
                if (++s_st <= 3) { recf(0xAAAA0055, v); recf(0xAAAA0056, mx); }
            }
        }
    }
    if (mana) {
        double v = 0.0, mx = 0.0;
        if (admin_map_get(hp, mapv, "MP", &v) && admin_map_get(hp, mapv, "MaxMP", &mx)) {
            if (mx > 0.0 && v < mx) {
                admin_map_put(hp, mapv, "MP", mx);
                static int s_mp = 0;
                if (++s_mp <= 3) { recf(0xAAAA0057, v); recf(0xAAAA0058, mx); }
            }
        }
    }
    if (cd) {
        char key[12];
        int cleared = 0;
        for (int i = 0; i < 18; ++i) {
            admin_skill_key(key, i);
            double v = 0.0;
            if (admin_map_get(hp, mapv, key, &v) && v > 0.0) {
                admin_map_put(hp, mapv, key, 0.0);
                cleared++;
            }
        }
        if (cleared) {
            static int s_cd = 0;
            if (++s_cd <= 5) rec(0xAAAA0059, (DWORD)cleared);
        }
    }
}

/* ---- admin UI thread ----------------------------------------------------- */
#define ADM_CLASS   L"FstAdminMenu"
#define ADMH_CLASS  L"FstAdminHint"
#define ADM_W 560
#define ADM_H 520

#define ID_TAB_SPAWN 101
#define ID_TAB_TP    102
#define ID_TAB_CHEATS 114
#define ID_CH_GOD    120
#define ID_CHEAT_INFO 121
#define ID_CH_HUNGER 122
#define ID_CH_STAM   123
#define ID_CH_MANA   124
#define ID_CH_CD     125
#define ID_CH_HIT    126
#define ID_CH_MULT   127
#define ID_CH_HOUR   128
#define ID_CH_TIMEBTN 129
#define CH_CTLS_N    16
#define ID_FILTER    103
#define ID_LIST      104
#define ID_QTY       105
#define ID_SX        106
#define ID_SY        107
#define ID_TX        109
#define ID_TY        110
#define ID_TP_BTN    111
#define ID_STATUS    113

static volatile LONG g_adm_thread_started = 0;
static volatile LONG g_adm_toggle = 0;
static volatile HWND g_menu_hwnd = 0;
static volatile HWND g_hint_hwnd = 0;
static volatile LONG g_menu_visible = 0;
static HFONT g_ui_font = 0;
static HWND g_tab_btn[3] = { 0, 0, 0 };
static HWND g_spawn_ctls[11];
static HWND g_tp_ctls[6];
static HWND g_cheat_ctls[CH_CTLS_N];
static int g_menu_tab = 0;
static int g_disp_ids[OBJ_NAME_COUNT];
static int g_disp_n = 0;
static DWORD g_hint_until = 0;
static int g_hint_shown = 0;

static void admin_start_thread(void);

typedef struct { DWORD pid; HWND skip; HWND best; LONG area; } AdmFind;

static BOOL CALLBACK adm_enum_cb(HWND h, LPARAM lp)
{
    AdmFind* f = (AdmFind*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || h == f->skip) return TRUE;
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    RECT rc;
    if (!GetWindowRect(h, &rc)) return TRUE;
    LONG w = rc.right - rc.left, hh = rc.bottom - rc.top;
    if (w < 200 || hh < 200) return TRUE;
    LONG area = w * hh;
    if (area > f->area) { f->area = area; f->best = h; }
    return TRUE;
}

static HWND adm_game(HWND skip)
{
    AdmFind f;
    f.pid = GetCurrentProcessId(); f.skip = skip; f.best = NULL; f.area = 0;
    EnumWindows(adm_enum_cb, (LPARAM)&f);
    return f.best;
}

static void fmt2w(wchar_t* out, double v)
{
    LONG s = ov_fix100(v);
    int neg = s < 0; if (neg) s = -s;
    LONG ip = s / 100, fp = s % 100;
    if (fp == 0) wsprintfW(out, L"%s%ld", neg ? L"-" : L"", ip);
    else if (fp % 10 == 0) wsprintfW(out, L"%s%ld.%ld", neg ? L"-" : L"", ip, fp / 10);
    else wsprintfW(out, L"%s%ld.%02ld", neg ? L"-" : L"", ip, fp);
}

static void set_status(HWND menu, const wchar_t* s)
{
    HWND h = GetDlgItem(menu, ID_STATUS);
    if (h) SetWindowTextW(h, s);
}

static int parse_wdouble(const wchar_t* s, double* out)
{
    while (*s == ' ' || *s == '\t') s++;
    int neg = 0;
    if (*s == L'+' || *s == L'-') { neg = (*s == L'-'); s++; }
    int dig = 0; double v = 0.0;
    while (*s >= L'0' && *s <= L'9') { v = v * 10.0 + (double)(*s - L'0'); s++; dig++; }
    if (*s == L'.' || *s == L',') {
        double sc = 0.1; s++;
        while (*s >= L'0' && *s <= L'9') { v += (double)(*s - L'0') * sc; sc *= 0.1; s++; dig++; }
    }
    while (*s == ' ' || *s == '\t') s++;
    if (!dig || *s) return 0;
    *out = neg ? -v : v;
    return 1;
}

static HWND mk_ctl(HWND parent, const wchar_t* cls, const wchar_t* text,
                   DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                             x, y, w, h, parent, (HMENU)(INT_PTR)id, g_hinst, NULL);
    if (c && g_ui_font) SendMessageW(c, WM_SETFONT, (WPARAM)g_ui_font, TRUE);
    return c;
}

static void menu_update_tabs(HWND menu)
{
    if (g_tab_btn[0]) SetWindowTextW(g_tab_btn[0], g_menu_tab == 0 ? L"\x25CF Спавн" : L"Спавн");
    if (g_tab_btn[1]) SetWindowTextW(g_tab_btn[1], g_menu_tab == 1 ? L"\x25CF Телепорт" : L"Телепорт");
    if (g_tab_btn[2]) SetWindowTextW(g_tab_btn[2], g_menu_tab == 2 ? L"\x25CF Читы" : L"Читы");
    for (int i = 0; i < 11; ++i)
        if (g_spawn_ctls[i]) ShowWindow(g_spawn_ctls[i], g_menu_tab == 0 ? SW_SHOW : SW_HIDE);
    for (int i = 0; i < 6; ++i)
        if (g_tp_ctls[i]) ShowWindow(g_tp_ctls[i], g_menu_tab == 1 ? SW_SHOW : SW_HIDE);
    for (int i = 0; i < CH_CTLS_N; ++i)
        if (g_cheat_ctls[i]) ShowWindow(g_cheat_ctls[i], g_menu_tab == 2 ? SW_SHOW : SW_HIDE);
}

static void menu_fill_list(HWND menu)
{
    HWND lb = GetDlgItem(menu, ID_LIST);
    if (!lb) return;
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);
    wchar_t filt[64];
    GetWindowTextW(GetDlgItem(menu, ID_FILTER), filt, 63);
    int fn = 0;
    for (; filt[fn]; ++fn) if (filt[fn] >= L'A' && filt[fn] <= L'Z') filt[fn] += 32;
    g_disp_n = 0;
    for (int i = 0; i < OBJ_NAME_COUNT; ++i) {
        const char* nm = g_obj_names[i].name;
        unsigned id = g_obj_names[i].id;
        int match = 1;
        if (filt[0]) {
            match = 0;
            if (nm[0]) {
                wchar_t nw[80];
                int j = 0;
                for (; nm[j] && j < 79; ++j) {
                    wchar_t ch = (unsigned char)nm[j];
                    if (ch >= L'A' && ch <= L'Z') ch += 32;
                    nw[j] = ch;
                }
                nw[j] = 0;
                for (int a = 0; nw[a] && !match; ++a) {
                    int b = 0;
                    while (filt[b] && nw[a + b] == filt[b]) b++;
                    if (!filt[b]) match = 1;
                }
            }
            if (!match) {
                wchar_t idw[16];
                wsprintfW(idw, L"%u", id);
                for (int a = 0; idw[a] && !match; ++a) {
                    int b = 0;
                    while (filt[b] && idw[a + b] == filt[b]) b++;
                    if (!filt[b]) match = 1;
                }
            }
        }
        if (!match) continue;
        wchar_t line[112], nw[80];
        int j = 0;
        for (; nm[j] && j < 79; ++j) nw[j] = (wchar_t)(unsigned char)nm[j];
        nw[j] = 0;
        wsprintfW(line, L"#%u  %ls", id, nw);
        SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)line);
        g_disp_ids[g_disp_n++] = (int)id;
    }
    if (g_disp_n > 0) SendMessageW(lb, LB_SETCURSEL, 0, 0);
}

static void menu_prefill_tp(HWND menu)
{
    wchar_t a[32], b[32];
    fmt2w(a, (double)g_host_x100 / 100.0);
    fmt2w(b, (double)g_host_y100 / 100.0);
    SetWindowTextW(GetDlgItem(menu, ID_TX), (g_host_x100 == 0 && g_host_y100 == 0) ? L"" : a);
    SetWindowTextW(GetDlgItem(menu, ID_TY), (g_host_x100 == 0 && g_host_y100 == 0) ? L"" : b);
}

static void menu_spawn_action(HWND menu)
{
    if (g_adm.state != 0) { set_status(menu, L"Подождите: предыдущий запрос ещё выполняется."); return; }
    HWND lb = GetDlgItem(menu, ID_LIST);
    int sel = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= g_disp_n) { rec(0xAAAA0030, 6); set_status(menu, L"Ошибка: выберите объект в списке."); return; }
    LONG obj = g_disp_ids[sel];
    wchar_t s[64], sx[64], sy[64];
    GetWindowTextW(GetDlgItem(menu, ID_QTY), s, 63);
    double qv;
    if (!parse_wdouble(s, &qv) || qv < 1.0 || qv > 20.0 || qv != (double)(int)qv) {
        rec(0xAAAA0030, 6);
        set_status(menu, L"Ошибка: количество должно быть целым числом 1..20.");
        return;
    }
    GetWindowTextW(GetDlgItem(menu, ID_SX), sx, 63);
    GetWindowTextW(GetDlgItem(menu, ID_SY), sy, 63);
    const wchar_t* psx = sx; while (*psx == L' ' || *psx == L'\t') psx++;
    const wchar_t* psy = sy; while (*psy == L' ' || *psy == L'\t') psy++;
    int empty_x = (*psx == 0), empty_y = (*psy == 0);
    LONG use_xy = 0; double x = 0, y = 0;
    if (!empty_x || !empty_y) {
        if (empty_x || empty_y) {
            rec(0xAAAA0030, 6);
            set_status(menu, L"Ошибка: заполните оба поля X и Y (или оставьте оба пустыми).");
            return;
        }
        if (!parse_wdouble(psx, &x) || !parse_wdouble(psy, &y) ||
            x < -100000.0 || x > 100000.0 || y < -100000.0 || y > 100000.0) {
            rec(0xAAAA0030, 6);
            set_status(menu, L"Ошибка: X и Y должны быть числами в диапазоне -100000..100000.");
            return;
        }
        use_xy = 1;
    }
    g_adm.type = 1; g_adm.obj = obj; g_adm.count = (LONG)(int)(qv + 0.5);
    g_adm.use_xy = use_xy; g_adm.x = x; g_adm.y = y;
    g_adm.res_code = 0; g_adm.res_err = 0; g_adm.res_count = 0; g_adm.res_req = g_adm.count;
    InterlockedExchange(&g_adm.state, 1);
    rec(0xAAAA0030, 3);
    set_status(menu, L"Запрос отправлен в игровой поток хоста…");
}

static void menu_tp_action(HWND menu)
{
    if (g_adm.state != 0) { set_status(menu, L"Подождите: предыдущий запрос ещё выполняется."); return; }
    wchar_t sx[64], sy[64];
    GetWindowTextW(GetDlgItem(menu, ID_TX), sx, 63);
    GetWindowTextW(GetDlgItem(menu, ID_TY), sy, 63);
    double x, y;
    if (!parse_wdouble(sx, &x) || !parse_wdouble(sy, &y) ||
        x < -100000.0 || x > 100000.0 || y < -100000.0 || y > 100000.0) {
        rec(0xAAAA0030, 6);
        set_status(menu, L"Ошибка: X и Y должны быть числами в диапазоне -100000..100000.");
        return;
    }
    g_adm.type = 2; g_adm.x = x; g_adm.y = y;
    g_adm.res_code = 0; g_adm.res_err = 0;
    InterlockedExchange(&g_adm.state, 1);
    rec(0xAAAA0030, 4);
    set_status(menu, L"Запрос телепорта отправлен в игровой поток хоста…");
}

static LRESULT CALLBACK admin_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_APP + 1:
        if (g_menu_visible) ShowWindow(hwnd, SW_HIDE);
        g_menu_visible = 0;
        for (int i = 0; i < 8; ++i) g_keys[i & 7] = 0;
        {
            HWND g = adm_game(hwnd);
            if (g) SetForegroundWindow(g);
        }
        rec(0xAAAA0030, 2);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && g_menu_visible)
            PostMessageW(hwnd, WM_APP + 1, 0, 0);
        break;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == ID_TAB_SPAWN && code == BN_CLICKED) { g_menu_tab = 0; menu_update_tabs(hwnd); return 0; }
        if (id == ID_TAB_TP && code == BN_CLICKED) {
            g_menu_tab = 1; menu_update_tabs(hwnd); menu_prefill_tp(hwnd); return 0;
        }
        if (id == ID_TAB_CHEATS && code == BN_CLICKED) {
            g_menu_tab = 2; menu_update_tabs(hwnd);
            set_status(hwnd, L"Читы применяются игровым потоком хоста каждый кадр.");
            return 0;
        }
        if (id == ID_CH_GOD && code == BN_CLICKED) {
            LONG on = (LONG)SendMessageW(GetDlgItem(hwnd, ID_CH_GOD), BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            InterlockedExchange(&g_ch_god, on);
            rec(0xAAAA0040, (DWORD)on);
            set_status(hwnd, on ? L"Бессмертие: ВКЛ (HP хоста удерживается на 100)." : L"Бессмертие: ВЫКЛ.");
            return 0;
        }
        if (id == ID_CH_HUNGER && code == BN_CLICKED) {
            LONG on = (LONG)SendMessageW(GetDlgItem(hwnd, ID_CH_HUNGER), BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            InterlockedExchange(&g_ch_antihunger, on);
            rec(0xAAAA005A, (DWORD)on);
            set_status(hwnd, on ? L"Анти-голод: ВКЛ (Satiety удерживается на 100)." : L"Анти-голод: ВЫКЛ.");
            return 0;
        }
        if (id == ID_CH_STAM && code == BN_CLICKED) {
            LONG on = (LONG)SendMessageW(GetDlgItem(hwnd, ID_CH_STAM), BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            InterlockedExchange(&g_ch_stamina, on);
            rec(0xAAAA005B, (DWORD)on);
            set_status(hwnd, on ? L"Бесконечная выносливость: ВКЛ (Stamina = MaxStamina)." : L"Бесконечная выносливость: ВЫКЛ.");
            return 0;
        }
        if (id == ID_CH_MANA && code == BN_CLICKED) {
            LONG on = (LONG)SendMessageW(GetDlgItem(hwnd, ID_CH_MANA), BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            InterlockedExchange(&g_ch_mana, on);
            rec(0xAAAA005C, (DWORD)on);
            set_status(hwnd, on ? L"Бесконечная мана: ВКЛ (MP = MaxMP)." : L"Бесконечная мана: ВЫКЛ.");
            return 0;
        }
        if (id == ID_CH_CD && code == BN_CLICKED) {
            LONG on = (LONG)SendMessageW(GetDlgItem(hwnd, ID_CH_CD), BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            InterlockedExchange(&g_ch_cd, on);
            rec(0xAAAA005D, (DWORD)on);
            set_status(hwnd, on ? L"Без кд способностей: ВКЛ (SkillKD0..17 сбрасываются в 0)." : L"Без кд способностей: ВЫКЛ.");
            return 0;
        }
        if (id == ID_CH_HIT && code == BN_CLICKED) {
            LONG on = (LONG)SendMessageW(GetDlgItem(hwnd, ID_CH_HIT), BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
            if (on) {
                wchar_t buf[512]; double mv = 5.0;
                GetWindowTextW(GetDlgItem(hwnd, ID_CH_MULT), buf, 31);
                if (!parse_wdouble(buf, &mv)) mv = 5.0;
                if (mv < 1.5) mv = 1.5;
                if (mv > 20.0) mv = 20.0;
                long m10 = (long)(mv * 10.0 + 0.5);
                if ((m10 % 10) == 0) wsprintfW(buf, L"%ld", m10 / 10);
                else wsprintfW(buf, L"%ld.%ld", m10 / 10, m10 % 10);
                SetWindowTextW(GetDlgItem(hwnd, ID_CH_MULT), buf);
                InterlockedExchange(&g_ch_hit_x10, m10);
                rec(0xAAAA005E, (DWORD)m10);
                wsprintfW(buf, L"Сильный удар: ВКЛ, урон x%ld.%ld.", m10 / 10, m10 % 10);
                set_status(hwnd, buf);
            } else {
                InterlockedExchange(&g_ch_hit_x10, 0);
                rec(0xAAAA005E, 0);
                set_status(hwnd, L"Сильный удар: ВЫКЛ.");
            }
            return 0;
        }
        if (id == ID_CH_MULT && code == EN_CHANGE) {
            if (InterlockedCompareExchange(&g_ch_hit_x10, 0, 0) > 0) {
                wchar_t buf[512]; double mv = 0.0;
                GetWindowTextW(GetDlgItem(hwnd, ID_CH_MULT), buf, 31);
                if (parse_wdouble(buf, &mv) && mv >= 1.5 && mv <= 20.0) {
                    long m10 = (long)(mv * 10.0 + 0.5);
                    InterlockedExchange(&g_ch_hit_x10, m10);
                    rec(0xAAAA005E, (DWORD)m10);
                }
            }
            return 0;
        }
        if (id == ID_CH_TIMEBTN && code == BN_CLICKED) {
            wchar_t buf[512]; double hv = 0.0;
            GetWindowTextW(GetDlgItem(hwnd, ID_CH_HOUR), buf, 31);
            if (!parse_wdouble(buf, &hv) || hv < 0.0 || hv > 24.0) {
                set_status(hwnd, L"Ошибка: час должен быть числом 0..24 (например, 12 или 18.5).");
                return 0;
            }
            if (hv >= 24.0) hv -= 24.0;
            g_ch_time_hour = hv;
            InterlockedExchange(&g_ch_time_pending, 1);
            rec(0xAAAA005F, (DWORD)(hv * 10.0 + 0.5));
            {
                long h10 = (long)(hv * 10.0 + 0.5);
                wsprintfW(buf, L"Запрос времени суток: %ld:%02ld (хост применит в игровом потоке).", h10 / 10, (h10 % 10) * 6);
                set_status(hwnd, buf);
            }
            return 0;
        }
        if (id == ID_FILTER && code == EN_CHANGE) { menu_fill_list(hwnd); return 0; }
        if (id == ID_LIST && code == LBN_DBLCLK) { menu_spawn_action(hwnd); return 0; }
        if (id == ID_TAB_SPAWN || id == ID_TAB_TP) return 0;
        if (id == IDOK || id == ID_TP_BTN) {
            if (code == BN_CLICKED || code == 0) {
                /* id 1 is both the Spawn default button and the dialog OK */
                if (g_menu_tab == 1) {
                    if (id == ID_TP_BTN || id == IDOK) menu_tp_action(hwnd);
                } else if (g_menu_tab == 0) {
                    if (id == IDOK) menu_spawn_action(hwnd);
                }
            }
            return 0;
        }
        if (id == IDCANCEL) {
            if (code == BN_CLICKED || code == 0) PostMessageW(hwnd, WM_APP + 1, 0, 0);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        PostMessageW(hwnd, WM_APP + 1, 0, 0);
        return 0;
    case WM_DESTROY:
        g_menu_hwnd = 0;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK hint_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        HBRUSH b = CreateSolidBrush(RGB(24, 24, 30));
        FillRect(dc, &rc, b);
        DeleteObject(b);
        SetTextColor(dc, RGB(255, 235, 160));
        SetBkMode(dc, TRANSPARENT);
        HFONT f = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT of = (HFONT)SelectObject(dc, f);
        DrawTextW(dc, L"Меню админа доступно только хосту", -1, &rc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, of);
        DeleteObject(f);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND menu_create(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = admin_wndproc;
    wc.hInstance = g_hinst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = ADM_CLASS;
    RegisterClassExW(&wc);

    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT rc = { 0, 0, ADM_W, ADM_H };
    AdjustWindowRect(&rc, style, FALSE);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    HWND game = adm_game(NULL);
    int px = 160, py = 80;
    if (game) {
        RECT gr;
        if (GetWindowRect(game, &gr)) {
            px = gr.left + ((gr.right - gr.left) - ww) / 2;
            py = gr.top + ((gr.bottom - gr.top) - wh) / 2;
            if (py < 0) py = 0;
        }
    }
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, ADM_CLASS,
                                L"Меню админа — Feel The Snow", style,
                                px, py, ww, wh, NULL, NULL, g_hinst, NULL);
    if (!hwnd) return NULL;
    g_menu_hwnd = hwnd;
    if (!g_ui_font)
        g_ui_font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    g_tab_btn[0] = mk_ctl(hwnd, L"BUTTON", L"Спавн", WS_TABSTOP | BS_PUSHBUTTON, 10, 10, 118, 28, ID_TAB_SPAWN);
    g_tab_btn[1] = mk_ctl(hwnd, L"BUTTON", L"Телепорт", WS_TABSTOP | BS_PUSHBUTTON, 134, 10, 118, 28, ID_TAB_TP);
    g_tab_btn[2] = mk_ctl(hwnd, L"BUTTON", L"Читы", WS_TABSTOP | BS_PUSHBUTTON, 258, 10, 118, 28, ID_TAB_CHEATS);
    mk_ctl(hwnd, L"BUTTON", L"Закрыть", WS_TABSTOP | BS_PUSHBUTTON, 430, 10, 110, 28, IDCANCEL);

    /* spawn tab */
    g_spawn_ctls[0] = mk_ctl(hwnd, L"STATIC", L"Фильтр:", 0, 10, 50, 60, 22, 0);
    g_spawn_ctls[1] = mk_ctl(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 78, 46, 200, 24, ID_FILTER);
    g_spawn_ctls[2] = mk_ctl(hwnd, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 10, 80, 530, 250, ID_LIST);
    g_spawn_ctls[3] = mk_ctl(hwnd, L"STATIC", L"Количество (1..20):", 0, 10, 345, 160, 22, 0);
    g_spawn_ctls[4] = mk_ctl(hwnd, L"EDIT", L"1", WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, 175, 341, 60, 24, ID_QTY);
    g_spawn_ctls[5] = mk_ctl(hwnd, L"STATIC", L"X, Y (необязательно; пусто = перед игроком хоста):", 0, 10, 374, 500, 22, 0);
    g_spawn_ctls[8] = mk_ctl(hwnd, L"STATIC", L"X:", 0, 10, 404, 24, 22, 0);
    g_spawn_ctls[6] = mk_ctl(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 38, 400, 100, 24, ID_SX);
    g_spawn_ctls[9] = mk_ctl(hwnd, L"STATIC", L"Y:", 0, 154, 404, 24, 22, 0);
    g_spawn_ctls[7] = mk_ctl(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 182, 400, 100, 24, ID_SY);
    g_spawn_ctls[10] = mk_ctl(hwnd, L"BUTTON", L"Спавн", WS_TABSTOP | BS_DEFPUSHBUTTON, 10, 432, 140, 30, IDOK);

    /* cheats tab (T-005) */
    g_cheat_ctls[0] = mk_ctl(hwnd, L"BUTTON", L"Бессмертие (HP хоста не убывает; голод/холод не убивают)", WS_TABSTOP | BS_AUTOCHECKBOX, 14, 54, 520, 24, ID_CH_GOD);
    g_cheat_ctls[1] = mk_ctl(hwnd, L"BUTTON", L"Анти-голод (Satiety удерживается на 100)", WS_TABSTOP | BS_AUTOCHECKBOX, 14, 80, 520, 24, ID_CH_HUNGER);
    g_cheat_ctls[2] = mk_ctl(hwnd, L"BUTTON", L"Бесконечная выносливость (Stamina = MaxStamina)", WS_TABSTOP | BS_AUTOCHECKBOX, 14, 106, 520, 24, ID_CH_STAM);
    g_cheat_ctls[3] = mk_ctl(hwnd, L"BUTTON", L"Бесконечная мана (MP = MaxMP)", WS_TABSTOP | BS_AUTOCHECKBOX, 14, 132, 520, 24, ID_CH_MANA);
    g_cheat_ctls[4] = mk_ctl(hwnd, L"BUTTON", L"Без кд способностей (SkillKD0..17 = 0)", WS_TABSTOP | BS_AUTOCHECKBOX, 14, 158, 520, 24, ID_CH_CD);
    /* T-005: «Сильный удар» не доделан и отключён: пункт в меню не показан. */
    g_cheat_ctls[5] = 0;
    g_cheat_ctls[6] = 0;
    g_cheat_ctls[7] = 0;
    g_cheat_ctls[8] = mk_ctl(hwnd, L"STATIC", L"Время суток, час (0..24):", 0, 14, 196, 210, 22, 0);
    g_cheat_ctls[9] = mk_ctl(hwnd, L"EDIT", L"12", WS_TABSTOP | ES_AUTOHSCROLL, 240, 192, 70, 24, ID_CH_HOUR);
    g_cheat_ctls[10] = mk_ctl(hwnd, L"BUTTON", L"Применить", WS_TABSTOP | BS_PUSHBUTTON, 322, 190, 130, 28, ID_CH_TIMEBTN);
    g_cheat_ctls[11] = mk_ctl(hwnd, L"STATIC",
        L"Читы работают только на хосте и применяются его игровым потоком каждый кадр (Player — ds_map, время — глобал Time). Работают: бессмертие, анти-голод, бесконечная выносливость, бесконечная мана, без кд способностей, смена времени суток. Время суток: 0 — полночь, 6 — утро, 12 — день, 18 — вечер; клиенты видят смену штатной синхронизацией. Сильный удар (множитель урона) не доделан и в меню не показан.",
        SS_LEFT, 14, 236, 526, 170, ID_CHEAT_INFO);
    for (int i = 12; i < CH_CTLS_N; ++i) g_cheat_ctls[i] = 0;

    /* teleport tab */
    g_tp_ctls[0] = mk_ctl(hwnd, L"STATIC", L"Телепортируется только игрок хоста.", 0, 10, 54, 500, 22, 0);
    g_tp_ctls[1] = mk_ctl(hwnd, L"STATIC", L"X:", 0, 10, 92, 24, 22, 0);
    g_tp_ctls[2] = mk_ctl(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 40, 88, 120, 24, ID_TX);
    g_tp_ctls[3] = mk_ctl(hwnd, L"STATIC", L"Y:", 0, 180, 92, 24, 22, 0);
    g_tp_ctls[4] = mk_ctl(hwnd, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 210, 88, 120, 24, ID_TY);
    g_tp_ctls[5] = mk_ctl(hwnd, L"BUTTON", L"Телепорт", WS_TABSTOP | BS_PUSHBUTTON, 10, 130, 140, 30, ID_TP_BTN);

    mk_ctl(hwnd, L"STATIC", L"", SS_LEFT, 10, 468, 530, 44, ID_STATUS);

    menu_fill_list(hwnd);
    menu_update_tabs(hwnd);
    menu_prefill_tp(hwnd);
    set_status(hwnd, L"Роль: хост. Спавн и телепорт выполняются игровым потоком хоста.");
    rec(0xAAAA0030, 1);
    return hwnd;
}

static void menu_show(void)
{
    HWND hwnd = (HWND)g_menu_hwnd;
    if (!hwnd || !IsWindow(hwnd)) { hwnd = menu_create(); if (!hwnd) return; }
    HWND game = adm_game(hwnd);
    if (game) {
        RECT gr, rc;
        if (GetWindowRect(game, &gr) && GetWindowRect(hwnd, &rc)) {
            int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
            int px = gr.left + ((gr.right - gr.left) - ww) / 2;
            int py = gr.top + ((gr.bottom - gr.top) - wh) / 2;
            if (py < 0) py = 0;
            SetWindowPos(hwnd, HWND_TOPMOST, px, py, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
        } else SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    } else ShowWindow(hwnd, SW_SHOW);
    for (int i = 0; i < 8; ++i) g_keys[i & 7] = 0;
    g_menu_visible = 1;
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    HWND focus = GetDlgItem(hwnd, g_menu_tab == 0 ? ID_FILTER : (g_menu_tab == 1 ? ID_TX : ID_CH_GOD));
    if (focus) SetFocus(focus);
    menu_prefill_tp(hwnd);
    set_status(hwnd, L"Роль: хост. Спавн и телепорт выполняются игровым потоком хоста.");
    rec(0xAAAA0030, 9);   /* menu shown */
}

static HWND hint_create(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = hint_wndproc;
    wc.hInstance = g_hinst;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = ADMH_CLASS;
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                                ADMH_CLASS, L"fst admin hint", WS_POPUP,
                                0, 0, 330, 42, NULL, NULL, g_hinst, NULL);
    g_hint_hwnd = hwnd;
    return hwnd;
}

static void hint_show(void)
{
    HWND hwnd = (HWND)g_hint_hwnd;
    if (!hwnd || !IsWindow(hwnd)) hwnd = hint_create();
    if (!hwnd) { rec(0xAAAA0030, 8); return; }
    HWND game = adm_game(hwnd);
    int px = 200, py = 80;
    if (game) {
        RECT gr;
        if (GetWindowRect(game, &gr)) {
            px = gr.left + ((gr.right - gr.left) - 330) / 2;
            py = gr.top + 60;
        }
    }
    SetWindowPos(hwnd, HWND_TOPMOST, px, py, 330, 42, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_hint_until = GetTickCount() + 2500;
    g_hint_shown = 1;
    rec(0xAAAA0030, 5);
}

static DWORD WINAPI admin_ui_thread(LPVOID p)
{
    (void)p;
    MSG msg;
    for (;;) {
        if (InterlockedExchange(&g_adm_toggle, 0)) {
            if (admin_is_host()) {
                if (g_menu_visible) {
                    if (g_menu_hwnd) PostMessageW((HWND)g_menu_hwnd, WM_APP + 1, 0, 0);
                    else g_menu_visible = 0;
                } else menu_show();
            } else {
                hint_show();
            }
        }
        if (g_hint_shown && (LONG)(GetTickCount() - g_hint_until) >= 0) {
            if (g_hint_hwnd) ShowWindow((HWND)g_hint_hwnd, SW_HIDE);
            g_hint_shown = 0;
        }
        if (g_menu_visible && g_menu_hwnd && g_adm.state == 3) {
            HWND hwnd = (HWND)g_menu_hwnd;
            LONG code = g_adm.res_code, err = g_adm.res_err, cnt = g_adm.res_count;
            LONG req = g_adm.res_req, first = g_adm.res_first_id;
            double rx = g_adm.res_x, ry = g_adm.res_y;
            InterlockedExchange(&g_adm.state, 0);
            wchar_t buf[512], a[32], b[32];
            if (code == 1) {
                const char* nm = admin_obj_name(g_adm.obj);
                wchar_t nw[80]; int j = 0;
                if (!nm) nm = "?";
                for (; nm[j] && j < 79; ++j) nw[j] = (wchar_t)(unsigned char)nm[j];
                nw[j] = 0;
                fmt2w(a, rx); fmt2w(b, ry);
                if (cnt < req)
                    wsprintfW(buf, L"Создано %ld из %ld: %ls (id %ld) в (%ls, %ls); instance id %ld",
                              cnt, req, nw, g_adm.obj, a, b, first);
                else
                    wsprintfW(buf, L"Создано: %ld × %ls (id %ld) в (%ls, %ls); instance id %ld",
                              cnt, nw, g_adm.obj, a, b, first);
                set_status(hwnd, buf);
            } else if (code == 3) {
                fmt2w(a, rx); fmt2w(b, ry);
                wsprintfW(buf, L"Хост телепортирован: (%ls, %ls)", a, b);
                set_status(hwnd, buf);
            } else if (code == 2) {
                if (err == -4) set_status(hwnd, L"Ошибка: игрок хоста не найден.");
                else if (err == -5) set_status(hwnd, L"Ошибка: игра не создала объект (create_depth вернул 0).");
                else set_status(hwnd, L"Ошибка спавна.");
            } else {
                if (err == -4) set_status(hwnd, L"Ошибка: игрок хоста не найден.");
                else set_status(hwnd, L"Ошибка телепорта.");
            }
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 0;
            if (g_menu_hwnd && (msg.hwnd == (HWND)g_menu_hwnd || IsChild((HWND)g_menu_hwnd, msg.hwnd)) &&
                IsDialogMessageW((HWND)g_menu_hwnd, &msg))
                continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(15);
    }
}

static void admin_start_thread(void)
{
    if (InterlockedCompareExchange(&g_adm_thread_started, 1, 0) == 0) {
        CreateThread(NULL, 0, admin_ui_thread, NULL, 0, NULL);
        rec(0xAAAA0030, 7);
    }
}

static void admin_request_toggle(void)
{
    admin_start_thread();
    InterlockedExchange(&g_adm_toggle, 1);
}

static int admin_fg_is_menu(HWND fg)
{
    return (fg && g_menu_hwnd && fg == (HWND)g_menu_hwnd) ? 1 : 0;
}

#endif /* FST_ADMIN_H */
