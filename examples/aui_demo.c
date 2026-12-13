/*
 * aui_demo.c - interactive demo, headless snapshots, benchmark and self-test of Acuens UI.
 *
 *   aui_demo                    the window: overview and table / typography / image viewport /
 *                               icons and cursors,
 *                               drawn whole by the UI: border, title bar and its buttons too
 *   aui_demo --snapshot DIR     renders demo-light.png, demo-dark.png, demo-type.png (with
 *                               multi-line rich text and colour emoji),
 *                               demo-image.png, demo-menu.png (the table's context menu),
 *                               demo-tooltip.png (a title bar button's tooltip),
 *                               demo-icons.png and demo-icons-dark.png (the built-in icons
 *                               and the vector cursors, both themes)
 *                               (1280 x 800 logical at --scale, default 1.5)
 *   aui_demo --bench            timings: 100,000-row table frame, dirty refresh, glyphs,
 *                               SIMD against the scalar reference
 *   aui_demo --selftest         built-in checks, exit status 0 on success
 *
 * Options: --font FILE, --mono FILE (explicit fonts), --scale S, --frames N (close the
 * window after N frames), --tab 0|1|2|3, --dark, --version.
 */
#include "acuens_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NPROC 100000
#define SPARK 240

/* the first 1000 characters of GB 2312 level 1, for the glyph benchmark */
static const char HANZI1000[] =
    "啊阿埃挨哎唉哀皑癌蔼矮艾碍爱隘鞍氨安俺按暗岸胺案肮昂盎凹敖熬翱袄傲奥懊澳芭捌扒叭"
    "吧笆八疤巴拔跋靶把耙坝霸罢爸白柏百摆佰败拜稗斑班搬扳般颁板版扮拌伴瓣半办绊邦帮梆"
    "榜膀绑棒磅蚌镑傍谤苞胞包褒剥薄雹保堡饱宝抱报暴豹鲍爆杯碑悲卑北辈背贝钡倍狈备惫焙"
    "被奔苯本笨崩绷甭泵蹦迸逼鼻比鄙笔彼碧蓖蔽毕毙毖币庇痹闭敝弊必辟壁臂避陛鞭边编贬扁"
    "便变卞辨辩辫遍标彪膘表鳖憋别瘪彬斌濒滨宾摈兵冰柄丙秉饼炳病并玻菠播拨钵波博勃搏铂"
    "箔伯帛舶脖膊渤泊驳捕卜哺补埠不布步簿部怖擦猜裁材才财睬踩采彩菜蔡餐参蚕残惭惨灿苍"
    "舱仓沧藏操糙槽曹草厕策侧册测层蹭插叉茬茶查碴搽察岔差诧拆柴豺搀掺蝉馋谗缠铲产阐颤"
    "昌猖场尝常长偿肠厂敞畅唱倡超抄钞朝嘲潮巢吵炒车扯撤掣彻澈郴臣辰尘晨忱沉陈趁衬撑称"
    "城橙成呈乘程惩澄诚承逞骋秤吃痴持匙池迟弛驰耻齿侈尺赤翅斥炽充冲虫崇宠抽酬畴踌稠愁"
    "筹仇绸瞅丑臭初出橱厨躇锄雏滁除楚础储矗搐触处揣川穿椽传船喘串疮窗幢床闯创吹炊捶锤"
    "垂春椿醇唇淳纯蠢戳绰疵茨磁雌辞慈瓷词此刺赐次聪葱囱匆从丛凑粗醋簇促蹿篡窜摧崔催脆"
    "瘁粹淬翠村存寸磋撮搓措挫错搭达答瘩打大呆歹傣戴带殆代贷袋待逮怠耽担丹单郸掸胆旦氮"
    "但惮淡诞弹蛋当挡党荡档刀捣蹈倒岛祷导到稻悼道盗德得的蹬灯登等瞪凳邓堤低滴迪敌笛狄"
    "涤翟嫡抵底地蒂第帝弟递缔颠掂滇碘点典靛垫电佃甸店惦奠淀殿碉叼雕凋刁掉吊钓调跌爹碟"
    "蝶迭谍叠丁盯叮钉顶鼎锭定订丢东冬董懂动栋侗恫冻洞兜抖斗陡豆逗痘都督毒犊独读堵睹赌"
    "杜镀肚度渡妒端短锻段断缎堆兑队对墩吨蹲敦顿囤钝盾遁掇哆多夺垛躲朵跺舵剁惰堕蛾峨鹅"
    "俄额讹娥恶厄扼遏鄂饿恩而儿耳尔饵洱二贰发罚筏伐乏阀法珐藩帆番翻樊矾钒繁凡烦反返范"
    "贩犯饭泛坊芳方肪房防妨仿访纺放菲非啡飞肥匪诽吠肺废沸费芬酚吩氛分纷坟焚汾粉奋份忿"
    "愤粪丰封枫蜂峰锋风疯烽逢冯缝讽奉凤佛否夫敷肤孵扶拂辐幅氟符伏俘服浮涪福袱弗甫抚辅"
    "俯釜斧脯腑府腐赴副覆赋复傅付阜父腹负富讣附妇缚咐噶嘎该改概钙盖溉干甘杆柑竿肝赶感"
    "秆敢赣冈刚钢缸肛纲岗港杠篙皋高膏羔糕搞镐稿告哥歌搁戈鸽胳疙割革葛格蛤阁隔铬个各给"
    "根跟耕更庚羹埂耿梗工攻功恭龚供躬公宫弓巩汞拱贡共钩勾沟苟狗垢构购够辜菇咕箍估沽孤"
    "姑鼓古蛊骨谷股故顾固雇刮瓜剐寡挂褂乖拐怪棺关官冠观管馆罐惯灌贯光广逛瑰规圭硅归龟"
    "闺轨鬼诡癸桂柜跪贵刽辊滚棍锅郭国果裹过哈骸孩海氦亥害骇酣憨邯韩含涵寒函喊罕翰撼捍"
    "旱憾悍焊汗汉夯杭航壕嚎豪毫郝好耗号浩呵喝荷菏核禾和何合盒貉阂河涸赫褐鹤贺嘿黑痕很";

/* ------------------------------------------------------------------ small math */

static float d_sin(float x) { /* the library keeps libm out; so does the demo */
    const float pi = 3.14159265f;
    float k, x2;
    int neg = 0;
    k = (float)(long)(x / (2 * pi) + (x >= 0 ? 0.5f : -0.5f));
    x -= k * 2 * pi;
    if (x < 0) { x = -x; neg = 1; }
    if (x > pi / 2) x = pi - x;
    x2 = x * x;
    x = x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
    return neg ? -x : x;
}

static uint32_t rng_state = 0x2545F491u;
static uint32_t rnd(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return rng_state = x;
}
static float rnd01(void) { return (float)(rnd() >> 8) / 16777216.0f; }

/* ------------------------------------------------------------------ the process model */

static const char *NAMES[] = {
    "System", "svchost.exe", "浏览器渲染进程", "explorer.exe", "代码编辑器", "音乐播放器", "dwm.exe",
    "RuntimeBroker.exe", "输入法服务", "图像查看器", "终端", "后台同步服务", "acuens-otp", "acuens-beam",
    "SearchIndexer.exe", "csrss.exe", "系统更新", "打印后台处理程序", "python.exe", "编译器前端", "lsass.exe",
    "音频引擎", "网络诊断", "conhost.exe", "邮件客户端", "数据库服务", "fontdrvhost.exe", "截图工具",
    "备份守护进程", "winlogon.exe", "下载管理器", "视频解码器", "ctfmon.exe", "防火墙代理", "spoolsv.exe",
    "阅读器", "smss.exe", "日历提醒", "WmiPrvSE.exe", "压缩工具"};
#define NNAMES ((int)(sizeof NAMES / sizeof NAMES[0]))
static const char *USERS[] = {"SYSTEM", "LOCAL SERVICE", "acuens", "NETWORK SERVICE"};
static const char *DIRS[] = {"C:\\Windows\\System32\\", "C:\\Program Files\\Acuens\\", "C:\\Windows\\",
                             "C:\\Program Files\\Common Files\\"};

typedef struct proc {
    int32_t parent, first, next;
    uint32_t pid, mem_kb;
    uint16_t cpu, threads; /* cpu in tenths of a percent */
    uint8_t name, user, expanded, depth;
} proc;

typedef struct demo {
    proc *p;
    int32_t *order;       /* all processes, sorted */
    int32_t *vis;         /* the table's rows */
    int nvis, roots, sort_col, sort_desc, filtered;
    char search[128];
    aui_input_state input;
    aui_vtable_state table;
    aui_imageview_state view;
    aui_image img[12];
    int nimg;
    uint8_t *img_px;
    float cpu[SPARK], mem[SPARK];
    int head;
    double last_sample, t_sim;
    int paused, tab, dark, debug_dirty;
    double frame_times[128];
    int nft;
    double last_mem_t;
    size_t mem_rss;
    char status[160];
    char dropped[200];
    int snapshot;
    aui_rect table_rect;  /* where the table was drawn last (logical) */
    aui_rect dirty_rect;  /* the title bar's dirty-region button (logical) */
} demo;

static demo D;

static int cmp_proc(const void *a, const void *b) {
    const proc *x = &D.p[*(const int32_t *)a], *y = &D.p[*(const int32_t *)b];
    int r = 0;
    switch (D.sort_col) {
    case 0: r = strcmp(NAMES[x->name], NAMES[y->name]); break;
    case 1: r = (x->pid > y->pid) - (x->pid < y->pid); break;
    case 2: r = (int)x->cpu - (int)y->cpu; break;
    case 3: r = (x->mem_kb > y->mem_kb) - (x->mem_kb < y->mem_kb); break;
    case 4: r = (int)x->threads - (int)y->threads; break;
    case 5: r = (int)x->user - (int)y->user; break;
    default: break;
    }
    if (D.sort_desc) r = -r;
    if (!r) r = (x->pid > y->pid) - (x->pid < y->pid);
    return r;
}

static int contains_ci(const char *h, const char *n) {
    size_t i, j, hl = strlen(h), nl = strlen(n);
    if (!nl) return 1;
    for (i = 0; i + nl <= hl; i++) {
        for (j = 0; j < nl; j++) {
            int a = (unsigned char)h[i + j], b = (unsigned char)n[j];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
        }
        if (j == nl) return 1;
    }
    return 0;
}

/* the rows: a depth-first walk of the expanded tree, or the flat list of matches */
static void rebuild_rows(void) {
    int i, sp = 0;
    int32_t *stack;
    D.nvis = 0;
    D.filtered = D.search[0] != 0;
    if (D.filtered) {
        for (i = 0; i < NPROC; i++) {
            const proc *q = &D.p[D.order[i]];
            char pid[16];
            snprintf(pid, sizeof pid, "%u", (unsigned)q->pid);
            if (contains_ci(NAMES[q->name], D.search) || contains_ci(pid, D.search)) D.vis[D.nvis++] = D.order[i];
        }
        return;
    }
    stack = malloc(sizeof(int32_t) * NPROC);
    if (!stack) return;
    for (i = NPROC - 1; i >= 0; i--) /* roots, in sorted order, pushed in reverse */
        if (D.p[D.order[i]].parent < 0) stack[sp++] = D.order[i];
    while (sp > 0) {
        int32_t k = stack[--sp], c, n = 0, j;
        D.vis[D.nvis++] = k;
        if (!D.p[k].expanded) continue;
        for (c = D.p[k].first; c >= 0; c = D.p[c].next) n++;
        sp += n; /* children in order: the first ends on top */
        for (c = D.p[k].first, j = 1; c >= 0; c = D.p[c].next, j++) stack[sp - j] = c;
    }
    free(stack);
}

static void resort(void) {
    int i;
    for (i = 0; i < NPROC; i++) D.order[i] = i;
    if (D.sort_col >= 0) qsort(D.order, NPROC, sizeof(int32_t), cmp_proc);
    for (i = 0; i < NPROC; i++) D.p[i].first = -1;
    for (i = NPROC - 1; i >= 0; i--) { /* child lists in sorted order */
        int32_t k = D.order[i], par = D.p[k].parent;
        if (par >= 0) {
            D.p[k].next = D.p[par].first;
            D.p[par].first = k;
        }
    }
    rebuild_rows();
}

static int make_model(void) {
    int i;
    D.p = calloc(NPROC, sizeof(proc));
    D.order = malloc(sizeof(int32_t) * NPROC);
    D.vis = malloc(sizeof(int32_t) * NPROC);
    if (!D.p || !D.order || !D.vis) return -1;
    rng_state = 0x2545F491u;
    for (i = 0; i < NPROC; i++) {
        proc *q = &D.p[i];
        float u = rnd01();
        q->parent = (i < 24 || rnd() % 48 == 0) ? -1 : (int32_t)((float)i * u * u * u);
        if (q->parent >= 0 && D.p[q->parent].depth >= 9) q->parent = -1;
        q->depth = (uint8_t)(q->parent >= 0 ? D.p[q->parent].depth + 1 : 0);
        q->pid = (uint32_t)(4 + i * 4);
        u = rnd01();
        q->cpu = (uint16_t)(u * u * u * u * 900.0f);
        u = rnd01();
        q->mem_kb = (uint32_t)(320 + u * u * u * 1800000.0f);
        q->threads = (uint16_t)(1 + rnd() % 72);
        q->name = (uint8_t)(i == 0 ? 0 : 1 + rnd() % (NNAMES - 1));
        q->user = (uint8_t)(rnd() % 4);
        q->expanded = 1;
        if (q->parent < 0) D.roots++;
    }
    D.sort_col = -1;
    resort();
    return 0;
}

static int cell(void *user, int row, int col, char *buf, int cap) {
    const proc *q = &D.p[D.vis[row]];
    (void)user;
    switch (col) {
    case 0: snprintf(buf, (size_t)cap, "%s", NAMES[q->name]); return AUI_TONE_NEUTRAL;
    case 1: snprintf(buf, (size_t)cap, "%u", (unsigned)q->pid); return AUI_TONE_NEUTRAL;
    case 2:
        snprintf(buf, (size_t)cap, "%u.%u%%", q->cpu / 10u, q->cpu % 10u);
        return q->cpu >= 500 ? AUI_TONE_RED : q->cpu >= 150 ? AUI_TONE_ACCENT : AUI_TONE_NEUTRAL;
    case 3:
        if (q->mem_kb >= 1024u * 1024u) snprintf(buf, (size_t)cap, "%u.%02u GB", q->mem_kb >> 20, ((q->mem_kb & 0xFFFFF) * 100u) >> 20);
        else snprintf(buf, (size_t)cap, "%u.%u MB", q->mem_kb >> 10, ((q->mem_kb & 1023u) * 10u) >> 10);
        return q->mem_kb >= 1024u * 1024u ? AUI_TONE_ACCENT : AUI_TONE_NEUTRAL;
    case 4: snprintf(buf, (size_t)cap, "%u", q->threads); return AUI_TONE_NEUTRAL;
    case 5: snprintf(buf, (size_t)cap, "%s", USERS[q->user]); return AUI_TONE_NEUTRAL;
    default: snprintf(buf, (size_t)cap, "%s%s", DIRS[q->name % 4], NAMES[q->name]); return AUI_TONE_NEUTRAL;
    }
}

static void row_info(void *user, int row, aui_vtable_row *info) {
    const proc *q = &D.p[D.vis[row]];
    (void)user;
    info->depth = D.filtered ? 0 : q->depth;
    info->has_children = !D.filtered && q->first >= 0;
    info->expanded = q->expanded;
}

static const aui_vtable_col COLS[] = {
    {"名称", 250, 120, 0},
    {"PID", 84, 56, AUI_TEXT_RIGHT | AUI_TEXT_MONO | AUI_TEXT_TNUM},
    {"CPU", 76, 56, AUI_TEXT_RIGHT | AUI_TEXT_TNUM},
    {"内存", 98, 64, AUI_TEXT_RIGHT | AUI_TEXT_TNUM},
    {"线程", 64, 48, AUI_TEXT_RIGHT | AUI_TEXT_TNUM},
    {"用户", 140, 80, 0},
    {"映像路径", 300, 120, AUI_TEXT_MONO},
};

/* ------------------------------------------------------------------ test image */

static void hsv(float h, float s, float v, uint8_t *o) {
    float f, p, q, t;
    int i;
    h = h - (float)(int)h;
    i = (int)(h * 6);
    f = h * 6 - (float)i;
    p = v * (1 - s);
    q = v * (1 - s * f);
    t = v * (1 - s * (1 - f));
    switch (i % 6) {
    case 0: o[0] = (uint8_t)(v * 255); o[1] = (uint8_t)(t * 255); o[2] = (uint8_t)(p * 255); break;
    case 1: o[0] = (uint8_t)(q * 255); o[1] = (uint8_t)(v * 255); o[2] = (uint8_t)(p * 255); break;
    case 2: o[0] = (uint8_t)(p * 255); o[1] = (uint8_t)(v * 255); o[2] = (uint8_t)(t * 255); break;
    case 3: o[0] = (uint8_t)(p * 255); o[1] = (uint8_t)(q * 255); o[2] = (uint8_t)(v * 255); break;
    case 4: o[0] = (uint8_t)(t * 255); o[1] = (uint8_t)(p * 255); o[2] = (uint8_t)(v * 255); break;
    default: o[0] = (uint8_t)(v * 255); o[1] = (uint8_t)(p * 255); o[2] = (uint8_t)(q * 255); break;
    }
}

static void circle(aui_vec2 *v, int n, float cx, float cy, float r) {
    int i;
    for (i = 0; i < n; i++) {
        float a = 6.2831853f * (float)i / (float)n;
        v[i].x = cx + r * d_sin(a + 1.5707963f);
        v[i].y = cy + r * d_sin(a);
    }
}

/* gradients, a 1 px grid and anti-aliased shapes, drawn by this library's own rasterizer */
static void make_image(int w, int h) {
    aui_cmd_list cl;
    aui_target t;
    aui_irect all;
    aui_vec2 v[96];
    aui_cmd_rect r;
    int x, y, i;
    uint8_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint8_t *o = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
            if (y < h * 5 / 8) hsv((float)x / (float)w, 0.55f + 0.4f * (float)y / (float)h, 0.97f - 0.3f * (float)y / (float)h, o);
            else o[0] = o[1] = o[2] = (uint8_t)(x * 255 / (w - 1));
            o[3] = 255;
            if (x % 32 == 0 || y % 32 == 0) { /* the 1 px grid */
                o[0] = (uint8_t)(o[0] * 3 / 4);
                o[1] = (uint8_t)(o[1] * 3 / 4);
                o[2] = (uint8_t)(o[2] * 3 / 4);
            }
            if (x % 128 == 0 || y % 128 == 0) o[0] = o[1] = o[2] = 24;
        }
    aui_cmd_init(&cl);
    memset(&r, 0, sizeof r);
    r.x = 64.5f;
    r.y = 72.25f;
    r.w = 300;
    r.h = 180;
    r.r[0] = r.r[1] = r.r[2] = r.r[3] = 36;
    r.fill = 0xfaf8f4E0u;
    r.stroke = 0xa84c12FFu;
    r.stroke_w = 3;
    aui_cmd_add_rect(&cl, &r);
    circle(v, 96, 620, 180, 120);
    aui_cmd_add_path(&cl, v, 96, 0, 0x181715C0u, AUI_PATH_FILL | AUI_PATH_CLOSED);
    circle(v, 96, 620, 180, 80);
    aui_cmd_add_path(&cl, v, 96, 4, 0xf0eee8FFu, AUI_PATH_STROKE | AUI_PATH_CLOSED);
    for (i = 0; i < 10; i++) { /* a star */
        float a = 6.2831853f * (float)i / 10.0f - 1.5707963f, rr = i % 2 ? 46.0f : 110.0f;
        v[i].x = 860 + rr * d_sin(a + 1.5707963f);
        v[i].y = 200 + rr * d_sin(a);
    }
    aui_cmd_add_path(&cl, v, 10, 0, 0x3f6b3aE8u, AUI_PATH_FILL | AUI_PATH_CLOSED);
    for (i = 0; i < 24; i++) { /* a fan of thin lines: anti-aliasing at every angle */
        float a = 3.1415926f * (float)i / 46.0f;
        v[0].x = 80;
        v[0].y = (float)h - 40;
        v[1].x = 80 + 420 * d_sin(a + 1.5707963f);
        v[1].y = (float)h - 40 - 420 * d_sin(a);
        aui_cmd_add_path(&cl, v, 2, 1.0f + (float)(i % 3) * 0.5f, 0xa3321FFFu, AUI_PATH_STROKE);
    }
    t.pixels = px;
    t.w = w;
    t.h = h;
    t.stride = w * 4;
    t.format = AUI_PIX_RGBA8;
    all.x = all.y = 0;
    all.w = w;
    all.h = h;
    aui_raster(&t, &cl, NULL, all);
    aui_cmd_free(&cl);
    for (y = h * 5 / 8; y < h; y++) /* transparency fading in on the right */
        for (x = w * 3 / 4; x < w; x++) px[((size_t)y * (size_t)w + (size_t)x) * 4 + 3] = (uint8_t)(255 - (x - w * 3 / 4) * 255 / (w / 4));
    D.img_px = px;
    D.img[0].pixels = px;
    D.img[0].w = w;
    D.img[0].h = h;
    D.img[0].stride = w * 4;
    D.img[0].gen = 1;
    D.nimg = aui_image_mips(&D.img[0], D.img, 12);
}

/* ------------------------------------------------------------------ the frame */

static void sample(double now) {
    if (D.paused || D.snapshot) return;
    while (D.last_sample + 1.0 / 60.0 <= now) {
        float t = (float)D.t_sim;
        D.last_sample += 1.0 / 60.0;
        D.t_sim += 1.0 / 60.0;
        D.cpu[D.head] = 28 + 14 * d_sin(t * 1.3f) + 8 * d_sin(t * 3.7f + 1) + 5 * (rnd01() - 0.5f);
        D.mem[D.head] = 58 + 5 * d_sin(t * 0.37f) + 1.6f * d_sin(t * 2.1f + 0.4f) + 0.6f * (rnd01() - 0.5f);
        D.head = (D.head + 1) % SPARK;
    }
}

static void fmt_int(char *b, size_t n, long v) { /* 100000 -> 100,000 */
    char t[32];
    int l, i, o = 0;
    snprintf(t, sizeof t, "%ld", v);
    l = (int)strlen(t);
    for (i = 0; i < l && o + 2 < (int)n; i++) {
        if (i && (l - i) % 3 == 0) b[o++] = ',';
        b[o++] = t[i];
    }
    b[o] = 0;
}

/* the window's title bar, drawn by the UI: brand, tabs, readouts, the dirty-region and theme
 * buttons, then minimize, maximize and close; everything that is not a button moves the
 * window, and a double click on it maximizes */
static void topbar(aui_ctx *ctx, aui_rect bar) {
    static const char *tabs[] = {"总览与表格", "自研字体排版", "图像视口", "图标与指针"};
    const aui_theme *t = aui_theme_get(ctx);
    aui_rect r = bar, b;
    aui_stats st;
    char buf[160], mem[32];
    float w;
    double now = aui_time();
    int i, fps = 0;
    aui_draw_rect(ctx, bar, 0, t->canvas, 0, 0);
    aui_window_drag_rect(ctx, bar); /* first: the buttons below exclude themselves from it */
    aui_window_controls(ctx, &r);
    aui_draw_line(ctx, bar.x, bar.y + bar.h - 0.5f, bar.x + bar.w, bar.y + bar.h - 0.5f, 1, t->line);
    r.x += 16;
    r.w -= 16 + 8;
    r = aui_inset(r, 0, 10);
    b = aui_cut_left(&r, aui_text_width(ctx, "Acuens", -1, 17, 0) + 4);
    aui_text_box(ctx, b, "Acuens", 17, t->ink, 0);
    b = aui_cut_left(&r, aui_text_width(ctx, "/ ui", -1, 17, 0) + 22);
    aui_text_box(ctx, b, "/ ui", 17, t->accent, 0);
    w = aui_tabs_width(ctx, tabs, 4);
    b = aui_cut_left(&r, w);
    aui_tabs(ctx, b, tabs, 4, &D.tab);
    b = aui_cut_right(&r, 32);
    if (aui_icon_button(ctx, b, D.dark ? AUI_ICON_SUN : AUI_ICON_MOON, "theme", AUI_BTN_SUBTLE, 0, 0)) {
        D.dark = !D.dark;
        aui_theme_set_dark(ctx, D.dark);
    }
    aui_tooltip(ctx, b, D.dark ? "切换到暖纸浅色主题" : "切换到墨黑深色主题");
    aui_cut_right(&r, 6);
    b = aui_cut_right(&r, 32);
    D.dirty_rect = b;
    if (aui_icon_button(ctx, b, AUI_ICON_FRAME, "dirty", AUI_BTN_SUBTLE, 0, D.debug_dirty)) {
        D.debug_dirty = !D.debug_dirty;
        aui_set_debug_dirty(ctx, D.debug_dirty);
    }
    aui_tooltip(ctx, b, D.debug_dirty ? "隐藏脏矩形红框\tCtrl+D" : "显示脏矩形红框\tCtrl+D");
    aui_cut_right(&r, 12);
    /* readouts: frames in the last second, frame time, atlas, memory */
    for (i = 0; i < D.nft; i++) fps += now - D.frame_times[i] <= 1.0;
    if (now - D.last_mem_t > 0.5 || !D.mem_rss) {
        D.mem_rss = aui_mem_rss();
        D.last_mem_t = now;
    }
    aui_get_stats(ctx, &st);
    snprintf(mem, sizeof mem, "%.1f MB", (double)D.mem_rss / 1048576.0);
    if (D.snapshot) snprintf(buf, sizeof buf, "%s · 图集 %u KB", aui_simd_name(aui_simd_level()), (unsigned)(st.atlas_used / 1024));
    else
        snprintf(buf, sizeof buf, "%d FPS · %.2f ms · 图集 %u KB · 内存 %s", fps, st.build_ms + st.raster_ms,
                 (unsigned)(st.atlas_used / 1024), mem);
    aui_text_box(ctx, r, buf, 12, t->muted, AUI_TEXT_RIGHT | AUI_TEXT_TNUM | AUI_TEXT_ELLIPSIS);
}

static void card(aui_ctx *ctx, aui_rect r) {
    const aui_theme *t = aui_theme_get(ctx);
    aui_draw_rect(ctx, r, 8, t->canvas, t->line_soft, 1);
}

static void tab_overview(aui_ctx *ctx, aui_rect r) {
    const aui_theme *t = aui_theme_get(ctx);
    static const float tops[] = {-1, -1, 330};
    aui_rect row = aui_cut_top(&r, 128), cols[3], c, b;
    aui_vtable_desc desc;
    aui_vtable_result res;
    char buf[96], n1[32], n2[32];
    float x;
    int ev;
    aui_flex(row, AUI_ROW, tops, 3, 12, cols);
    card(ctx, cols[0]);
    snprintf(buf, sizeof buf, "%.1f%%", (double)D.cpu[(D.head + SPARK - 1) % SPARK]);
    aui_sparkline(ctx, aui_inset(cols[0], 16, 12), D.cpu, SPARK, D.head, 0, 60, t->accent, "CPU 占用（模拟）", buf);
    card(ctx, cols[1]);
    snprintf(buf, sizeof buf, "%.1f%%", (double)D.mem[(D.head + SPARK - 1) % SPARK]);
    aui_sparkline(ctx, aui_inset(cols[1], 16, 12), D.mem, SPARK, D.head, 40, 72, t->green, "内存占用（模拟）", buf);
    card(ctx, cols[2]);
    c = aui_inset(cols[2], 16, 14);
    b = aui_cut_top(&c, 28);
    aui_text_box(ctx, b, "状态", 12, t->muted, 0);
    b = aui_cut_right(&b, 84);
    if (aui_button(ctx, b, D.paused ? "继续##anim" : "暂停##anim", D.paused ? AUI_BTN_PRIMARY : AUI_BTN_SECONDARY, 0)) {
        D.paused = !D.paused;
        D.last_sample = aui_time();
    }
    aui_tooltip(ctx, b, "暂停或继续 60 fps 模拟采样");
    aui_cut_top(&c, 8);
    b = aui_cut_top(&c, 24);
    fmt_int(n1, sizeof n1, NPROC);
    snprintf(buf, sizeof buf, "%s 个进程", n1);
    x = aui_badge_width(ctx, buf, AUI_TEXT_TNUM);
    b.w = x;
    aui_badge(ctx, b, buf, AUI_TONE_NEUTRAL, AUI_TEXT_TNUM);
    b.x += x + 6;
    snprintf(buf, sizeof buf, "SIMD %s", aui_simd_name(aui_simd_level()));
    b.w = aui_badge_width(ctx, buf, 0);
    aui_badge(ctx, b, buf, AUI_TONE_ACCENT, 0);
    aui_cut_top(&c, 8);
    b = aui_cut_top(&c, 24);
    b.w = aui_badge_width(ctx, D.paused ? "已暂停" : "实时 60 fps", 0);
    aui_badge(ctx, b, D.paused ? "已暂停" : "实时 60 fps", D.paused ? AUI_TONE_NEUTRAL : AUI_TONE_GREEN, 0);
    b.x += b.w + 6;
    b.w = aui_badge_width(ctx, D.debug_dirty ? "脏矩形：显示" : "脏矩形：隐藏", 0);
    aui_badge(ctx, b, D.debug_dirty ? "脏矩形：显示" : "脏矩形：隐藏", D.debug_dirty ? AUI_TONE_RED : AUI_TONE_NEUTRAL, 0);
    aui_cut_top(&r, 12);
    /* search row */
    row = aui_cut_top(&r, 34);
    b = aui_cut_left(&row, 340);
    D.input.buf = D.search;
    D.input.cap = (int)sizeof D.search;
    D.input.flags = AUI_INPUT_SEARCH;
    if (aui_input(ctx, b, &D.input, "搜索进程名或 PID（支持中文输入法）") & AUI_INPUT_CHANGED) {
        rebuild_rows();
        D.table.scroll = D.table.scroll_target = 0;
        D.table.sel = -1;
    }
    aui_cut_left(&row, 10);
    fmt_int(n1, sizeof n1, D.nvis);
    fmt_int(n2, sizeof n2, NPROC);
    snprintf(buf, sizeof buf, D.filtered ? "匹配 %s / %s" : "%s 行", n1, n2);
    b = aui_cut_left(&row, aui_badge_width(ctx, buf, AUI_TEXT_TNUM));
    b = aui_inset(b, 0, 5);
    aui_badge(ctx, b, buf, D.filtered ? AUI_TONE_ACCENT : AUI_TONE_NEUTRAL, AUI_TEXT_TNUM);
    b = aui_cut_right(&row, 92);
    if (aui_button(ctx, b, "全部折叠", AUI_BTN_SECONDARY, D.filtered)) {
        int i;
        for (i = 0; i < NPROC; i++) D.p[i].expanded = 0;
        rebuild_rows();
        D.table.sel = -1;
    }
    aui_tooltip(ctx, b, D.filtered ? "搜索时显示平铺结果，清空搜索后可折叠" : "只显示每棵进程树的根");
    aui_cut_right(&row, 8);
    b = aui_cut_right(&row, 92);
    if (aui_button(ctx, b, "全部展开", AUI_BTN_SECONDARY, D.filtered)) {
        int i;
        for (i = 0; i < NPROC; i++) D.p[i].expanded = 1;
        rebuild_rows();
    }
    aui_tooltip(ctx, b, D.filtered ? "搜索时显示平铺结果，清空搜索后可展开" : "展开全部 10 万个进程");
    aui_cut_top(&r, 10);
    /* drop bar */
    b = aui_cut_bottom(&r, 34);
    aui_cut_bottom(&r, 10);
    aui_draw_rect(ctx, b, 8, t->tag, t->line_soft, 1);
    {
        aui_rect ic = aui_cut_left(&b, 36);
        aui_icon(ctx, D.dropped[0] ? AUI_ICON_FILE : AUI_ICON_FOLDER, aui_inset(ic, 10, 9), D.dropped[0] ? t->accent : t->muted, 0);
        aui_text_box(ctx, aui_inset(b, 0, 0), D.status[0] ? D.status : D.dropped[0] ? D.dropped : "把文件拖到窗口里：文件名会显示在这里（WM_DROPFILES / XDND / NSDraggingDestination）",
                     12, D.dropped[0] || D.status[0] ? t->ink2 : t->muted, AUI_TEXT_ELLIPSIS);
    }
    /* table */
    memset(&desc, 0, sizeof desc);
    desc.rows = D.nvis;
    desc.ncols = (int)(sizeof COLS / sizeof COLS[0]);
    desc.cols = COLS;
    desc.row_height = 28;
    desc.cell = cell;
    desc.row_info = row_info;
    D.table_rect = r;
    ev = aui_vtable(ctx, r, &D.table, &desc, &res);
    if (ev & AUI_VT_SORT) {
        D.sort_col = D.table.sort_col;
        D.sort_desc = D.table.sort_desc;
        resort();
    }
    if ((ev & AUI_VT_TOGGLE) && res.row >= 0 && res.row < D.nvis) {
        D.p[D.vis[res.row]].expanded ^= 1;
        rebuild_rows();
    }
    if ((ev & AUI_VT_CONTEXT) && res.row >= 0) {
        /* drawn by the UI: a danger item, shortcut hints, a separator, a disabled item */
        static const aui_menu_item items[] = {
            {1, "结束进程\tDel", AUI_MENU_DANGER}, {2, "打开文件位置", 0}, {0, NULL, AUI_MENU_SEPARATOR},
            {3, "复制 PID\tCtrl+C", 0}, {4, "属性", AUI_MENU_DISABLED}};
        aui_popup_menu(ctx, items, 5);
    }
    ev = aui_menu_result(ctx);
    /* the shortcuts the menu shows (a focused text field has taken its own keys already) */
    if (ev <= 0 && D.table.sel >= 0 && aui_key_pressed(ctx, AUI_KEY_DELETE, 0)) ev = 1;
    if (ev <= 0 && D.table.sel >= 0 && aui_key_pressed(ctx, AUI_KEY_C, AUI_MOD_CTRL)) ev = 3;
    if (ev > 0 && D.table.sel >= 0 && D.table.sel < D.nvis) {
        const proc *q = &D.p[D.vis[D.table.sel]];
        snprintf(D.status, sizeof D.status, "菜单：%s · %s（PID %u）", ev == 1 ? "结束进程" : ev == 2 ? "打开文件位置" : "复制 PID",
                 NAMES[q->name], (unsigned)q->pid);
        aui_request_frame(ctx, 0); /* the status bar above was drawn before this */
    }
}

/* a font path as shown on screen: the user's own directories folded into their variables,
 * so a screenshot does not carry the account name */
static const char *short_path(const char *p, char *buf, size_t n) {
    static const char *vars[] = {"LOCALAPPDATA", "HOME", "USERPROFILE"};
    size_t i, k;
    for (i = 0; i < 3; i++) {
        const char *v = getenv(vars[i]);
        size_t l = v ? strlen(v) : 0;
        int same = l > 3;
        for (k = 0; same && k < l; k++) {
            int a = (unsigned char)p[k], b = (unsigned char)v[k];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a == '\\') a = '/';
            if (b == '\\') b = '/';
            same = a == b;
        }
        if (same && (p[l] == '/' || p[l] == '\\')) {
            if (i == 1) snprintf(buf, n, "~%s", p + l);
            else snprintf(buf, n, "%%%s%%%s", vars[i], p + l);
            return buf;
        }
    }
    return p;
}

/* multi-line rich text (one layout for aui_text_measure and aui_text_wrap) and colour emoji */
static const char RICH[] =
    "**Acuens UI** 用纯 C99 自研多行排版：中英混排自动换行，English words such as `aui_text_wrap` or "
    "AVX2-accelerated never break mid-word；==避头尾规则==让「，。？！」不落行首，「（《」不留行尾。"
    "`等宽代码` 换用等宽字体并计入行宽，测量与绘制同源，逐像素一致。\n"
    "第二段：显式换行加段距 para_gap，\\*转义\\* 与未闭合的 **标记照原样显示。";

static void type_rich(aui_ctx *ctx, aui_rect r) {
    const aui_theme *t = aui_theme_get(ctx);
    aui_rich_style st;
    aui_text_metrics m;
    aui_rect c = aui_inset(r, 20, 16);
    char buf[200];
    float h;
    card(ctx, r);
    memset(&st, 0, sizeof st);
    st.strong = t->ink;
    st.para_gap = 6;
    aui_text_box(ctx, aui_cut_top(&c, 22), "多行富文本：aui_text_wrap（中英混排自动换行 · 避头尾 · 加粗 / 高亮 / 代码胶囊）", 12, t->muted,
                 AUI_TEXT_ELLIPSIS);
    aui_cut_top(&c, 6);
    m = aui_text_measure(ctx, RICH, 15, c.w, AUI_TEXT_RICH, &st);
    h = aui_text_wrap(ctx, c.x, c.y, c.w, RICH, 15, t->ink2, AUI_TEXT_RICH, &st);
    aui_cut_top(&c, h + 6);
    snprintf(buf, sizeof buf, "aui_text_measure：%d 行 · 宽 %.1f · 高 %.1f（aui_text_wrap 画完返回 %.1f）", m.lines, (double)m.w,
             (double)m.h, (double)h);
    aui_text_box(ctx, aui_cut_top(&c, 20), buf, 11, t->muted, AUI_TEXT_TNUM | AUI_TEXT_ELLIPSIS);
    aui_cut_top(&c, 10);
    aui_draw_line(ctx, c.x, c.y, c.x + c.w, c.y, 1, t->line_soft);
    aui_cut_top(&c, 12);
    aui_text_box(ctx, aui_cut_top(&c, 22), "纯矢量彩色 Emoji：COLR / CPAL 分层轮廓，复用 glyf 与 A8 图集，零位图", 12, t->muted, AUI_TEXT_ELLIPSIS);
    aui_text_box(ctx, aui_cut_top(&c, 40), "🚀 极速  🔥 零依赖  ⚡ AVX2  🔒 隐私  📦 单文件  ✅ 全绿", 22, t->ink, AUI_TEXT_ELLIPSIS);
    /* U+2600 with U+FE0F (emoji) and U+FE0E (text); a ZWJ sequence: no tofu for the joiner */
    aui_text_box(ctx, aui_cut_top(&c, 24),
                 "\xE2\x98\x80\xEF\xB8\x8F FE0F 彩色 · \xE2\x98\x80\xEF\xB8\x8E FE0E 单色 · "
                 "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB ZWJ 序列不画方框 · ✨ 任意字号仍是矢量",
                 14, t->ink2, AUI_TEXT_ELLIPSIS);
}

static void tab_type(aui_ctx *ctx, aui_rect r) {
    static const float sizes[] = {11, 13, 15, 18, 24, 32};
    static const float cols_w[] = {-3, -2};
    const aui_theme *t = aui_theme_get(ctx);
    aui_rect cols[2], c, b, rich;
    aui_stats st;
    char buf[200];
    int i;
    aui_flex(r, AUI_ROW, cols_w, 2, 12, cols);
    rich = cols[0];
    cols[0] = aui_cut_top(&rich, 376);
    aui_cut_top(&rich, 12);
    type_rich(ctx, rich);
    card(ctx, cols[0]);
    c = aui_inset(cols[0], 20, 16);
    aui_text_box(ctx, aui_cut_top(&c, 22), "字号阶梯：自研 TrueType 解析与解析面积覆盖率光栅（无 FreeType / DirectWrite）", 12, t->muted, AUI_TEXT_ELLIPSIS);
    aui_cut_top(&c, 6);
    for (i = 0; i < 6; i++) {
        float lh = aui_line_height(ctx, sizes[i], 0);
        aui_rect lab, line = aui_cut_top(&c, lh + 10);
        lab = aui_cut_left(&line, 52);
        snprintf(buf, sizeof buf, "%g px", (double)sizes[i]);
        aui_text_box(ctx, lab, buf, 11, t->muted, AUI_TEXT_TNUM);
        aui_text_box(ctx, line, "霞鹜文楷 Acuens UI：中英混排，标点「引号」、逗号，句号。问号？ 0123456789", sizes[i], t->ink,
                     AUI_TEXT_ELLIPSIS);
    }
    aui_cut_top(&c, 10);
    aui_draw_line(ctx, c.x, c.y, c.x + c.w, c.y, 1, t->line_soft);
    aui_cut_top(&c, 12);
    aui_text_box(ctx, aui_cut_top(&c, 22), "等宽字体只用于技术读数：", 12, t->muted, 0);
    aui_text_box(ctx, aui_cut_top(&c, 26), "PID 4096 · 0x7ffd3a2c · sha256 9f86d081884c7d65 · C:\\Program Files\\Acuens\\ui.dll", 14, t->ink2, AUI_TEXT_MONO | AUI_TEXT_ELLIPSIS);
    aui_text_box(ctx, aui_cut_top(&c, 26), "fn main() { let 结果 = 渲染(\"你好\", 0.5); }", 14, t->accent, AUI_TEXT_MONO | AUI_TEXT_ELLIPSIS);
    card(ctx, cols[1]);
    c = aui_inset(cols[1], 20, 16);
    aui_text_box(ctx, aui_cut_top(&c, 22), "等宽数字对齐（比例体 + tabular figures）", 12, t->muted, 0);
    {
        static const char *nums[] = {"1,111.11", "88,888.80", "107.25", "9,999,999.00", "41.70"};
        for (i = 0; i < 5; i++) {
            aui_rect line = aui_cut_top(&c, 26), l2;
            l2 = aui_cut_left(&line, line.w * 0.5f);
            aui_text_box(ctx, aui_inset(l2, 0, 0), nums[i], 15, t->muted, AUI_TEXT_RIGHT);
            aui_text_box(ctx, aui_inset(line, 0, 0), nums[i], 15, t->ink, AUI_TEXT_RIGHT | AUI_TEXT_TNUM);
        }
        b = aui_cut_top(&c, 20);
        aui_text_box(ctx, b, "左：比例数字          右：等宽数字（TNUM）", 11, t->muted, AUI_TEXT_RIGHT);
    }
    aui_cut_top(&c, 14);
    aui_text_box(ctx, aui_cut_top(&c, 22), "已加载的字体文件（0 字节内嵌）", 12, t->muted, 0);
    for (i = 0; i < 2 * AUI_FONT_STACK; i++) {
        const aui_font_info *fi = aui_font_get(ctx, i / AUI_FONT_STACK, i % AUI_FONT_STACK);
        if (!fi) continue;
        snprintf(buf, sizeof buf, "%s · %s · %d 字形", i / AUI_FONT_STACK ? "等宽" : "界面", fi->family, fi->glyphs);
        aui_text_box(ctx, aui_cut_top(&c, 20), buf, 12, t->ink2, AUI_TEXT_ELLIPSIS | AUI_TEXT_TNUM);
        aui_text_box(ctx, aui_cut_top(&c, 20), short_path(fi->path, buf, sizeof buf), 11, t->muted, AUI_TEXT_MONO | AUI_TEXT_ELLIPSIS);
    }
    if (!aui_font_count(ctx, 0) && !aui_font_count(ctx, 1))
        aui_text_box(ctx, aui_cut_top(&c, 20), "没有找到字体文件", 12, t->red, 0);
    aui_cut_top(&c, 14);
    aui_get_stats(ctx, &st);
    aui_text_box(ctx, aui_cut_top(&c, 22), "A8 字形图集（上限 4 MiB，按带 LRU 淘汰）", 12, t->muted, 0);
    snprintf(buf, sizeof buf, "%u × %u · %u 个字形 · 占用 %u KB · 命中率 %.1f%% · 淘汰 %u 次", st.atlas_w, st.atlas_h, st.atlas_glyphs,
             (unsigned)(st.atlas_used / 1024),
             st.glyph_hits + st.glyph_misses ? 100.0 * (double)st.glyph_hits / (double)(st.glyph_hits + st.glyph_misses) : 0.0,
             st.atlas_evictions);
    aui_text_box(ctx, aui_cut_top(&c, 22), buf, 13, t->ink2, AUI_TEXT_TNUM | AUI_TEXT_ELLIPSIS);
}

static void tab_image(aui_ctx *ctx, aui_rect r) {
    const aui_theme *t = aui_theme_get(ctx);
    aui_rect row = aui_cut_top(&r, 34), b;
    char buf[96];
    b = aui_cut_left(&row, 112);
    if (aui_button(ctx, b, "适应窗口  F", D.view.fit ? AUI_BTN_PRIMARY : AUI_BTN_SECONDARY, 0)) D.view.fit = 1;
    aui_cut_left(&row, 8);
    b = aui_cut_left(&row, 80);
    if (aui_button(ctx, b, "1:1  1", AUI_BTN_SECONDARY, 0)) aui_imageview_zoom(&D.view, r, &D.img[0], 1.0f, 0, 0);
    aui_cut_left(&row, 8);
    b = aui_cut_left(&row, 34);
    if (aui_icon_button(ctx, b, AUI_ICON_FIT, "fit-icon", AUI_BTN_SUBTLE, 0, D.view.fit)) D.view.fit = 1;
    aui_tooltip(ctx, b, "适应窗口大小\tF");
    aui_cut_left(&row, 12);
    snprintf(buf, sizeof buf, "%d × %d RGBA · %d 级 mip · 滚轮以指针为中心缩放 10%%–1600%% · 拖拽平移", D.img[0].w, D.img[0].h, D.nimg);
    aui_text_box(ctx, row, buf, 12, t->muted, AUI_TEXT_ELLIPSIS | AUI_TEXT_TNUM);
    aui_cut_top(&r, 10);
    aui_imageview(ctx, r, &D.view, D.img, D.nimg);
}

/* cursor previews: the vector cursors as images for the window's scale and theme, shadow
 * included, a third larger than the hardware cursor (64 pixels at 1.5x); PROGRESS and WAIT
 * as four phases, 0, 0.25, 0.5 and 0.75 of a turn, at the cursor's own size */
#define PREVIEWS (AUI_CURSOR_COUNT + 6)
#define PREVIEW_MAX 128
static uint8_t *prev_px; /* PREVIEWS images of prev_size squared, allocated (a static array would
                          * be written into the program file by some linkers) */
static aui_image prev_img[PREVIEWS];
static int prev_size, prev_dark = -1;
static uint32_t prev_gen;

static void make_previews(int size, int small, int dark) {
    int i, k, n = 0, p;
    uint8_t *buf = realloc(prev_px, (size_t)PREVIEWS * (size_t)size * (size_t)size * 4);
    if (!buf) return;
    prev_px = buf;
    prev_gen += 64;
    for (i = 0; i < AUI_CURSOR_COUNT; i++) {
        int frames = i == AUI_CURSOR_PROGRESS || i == AUI_CURSOR_WAIT ? 4 : 1, sz = frames > 1 ? small : size;
        for (k = 0; k < frames; k++, n++) {
            uint8_t *px = prev_px + (size_t)n * (size_t)size * (size_t)size * 4;
            int hx, hy;
            aui_cursor_raster(i, sz, dark, (float)k / 4.0f, AUI_PIX_RGBA8, px, &hx, &hy);
            for (p = 0; p < sz * sz; p++) { /* premultiplied to straight alpha, for aui_draw_image */
                uint8_t *q = px + p * 4;
                unsigned a = q[3], c;
                if (a && a < 255)
                    for (c = 0; c < 3; c++) {
                        unsigned v = (q[c] * 255u + a / 2) / a;
                        q[c] = (uint8_t)(v > 255 ? 255 : v);
                    }
            }
            prev_img[n].pixels = px;
            prev_img[n].w = prev_img[n].h = sz;
            prev_img[n].stride = sz * 4;
            prev_img[n].gen = prev_gen + (uint32_t)n;
        }
    }
    prev_size = size;
    prev_dark = dark;
}

/* the built-in icons, and the vector cursors to try: hovering a card shows its cursor */
static void tab_icons(aui_ctx *ctx, aui_rect r) {
    static const char *names[AUI_CURSOR_COUNT] = {"ARROW 箭头", "IBEAM 文本", "HRESIZE 左右缩放", "HAND 手指", "MOVE 移动",
                                                  "VRESIZE 上下缩放", "NESW 斜向缩放", "NWSE 斜向缩放", "CROSSHAIR 准星",
                                                  "NOT_ALLOWED 禁止", "PROGRESS 后台忙", "WAIT 等待"};
    const aui_theme *t = aui_theme_get(ctx);
    float s = aui_scale(ctx), img, cw, ch;
    aui_rect top, c, cell, b;
    int i, k, n = 0, cols, rows, small = aui_cursor_size(s), size = small * 4 / 3;
    char buf[64];
    if (size > PREVIEW_MAX) size = PREVIEW_MAX;
    if (small > size) small = size;
    /* the icons: 72 x 58 cells, the name under each, the enum name in a tooltip */
    cols = (int)((r.w - 32) / 76);
    if (cols < 1) cols = 1;
    rows = (AUI_ICON_COUNT + cols - 1) / cols;
    top = aui_cut_top(&r, 54 + (float)rows * 62);
    aui_cut_top(&r, 12);
    card(ctx, top);
    c = aui_inset(top, 16, 12);
    aui_text_box(ctx, aui_cut_top(&c, 24), "内置 SVG 图标：61 枚，24 × 24 光学网格，由纯 C99 路径引擎展平为 PATH 指令（悬停查看名称）", 12, t->muted,
                 AUI_TEXT_ELLIPSIS);
    aui_cut_top(&c, 6);
    for (i = 0; i < AUI_ICON_COUNT; i++) {
        const char *nm = aui_icon_name(i);
        int j;
        cell.x = c.x + (float)(i % cols) * 76;
        cell.y = c.y + (float)(i / cols) * 62;
        cell.w = 72;
        cell.h = 58;
        if (aui_mouse_in(ctx, cell)) aui_draw_rect(ctx, cell, 6, t->hover, 0, 0);
        b.x = cell.x + (cell.w - 22) * 0.5f;
        b.y = cell.y + 8;
        b.w = b.h = 22;
        aui_icon(ctx, i, b, t->ink, 0);
        b.x = cell.x + 2;
        b.y = cell.y + 35;
        b.w = cell.w - 4;
        b.h = 18;
        aui_text_box(ctx, b, nm, 10, t->muted, AUI_TEXT_CENTER | AUI_TEXT_MONO | AUI_TEXT_ELLIPSIS);
        snprintf(buf, sizeof buf, "AUI_ICON_");
        for (j = 0; nm[j] && j < 40; j++) buf[9 + j] = nm[j] == '-' ? '_' : (char)(nm[j] >= 'a' && nm[j] <= 'z' ? nm[j] - 32 : nm[j]);
        buf[9 + j] = 0;
        aui_tooltip(ctx, cell, buf);
    }
    /* the cursors: six cards a row; the card under the pointer asks for its cursor */
    card(ctx, r);
    c = aui_inset(r, 16, 12);
    aui_text_box(ctx, aui_cut_top(&c, 24),
                 "全矢量硬件指针：12 种（静态轮廓源自 mocu-xcursor，CC0），悬停卡片即可体验；PROGRESS / WAIT 为 48 帧彗尾动画，"
                 "60 FPS 只切换硬件光标，不重绘界面", 12, t->muted,
                 AUI_TEXT_ELLIPSIS);
    aui_cut_top(&c, 6);
    if (prev_size != size || prev_dark != t->dark) make_previews(size, small, t->dark);
    if (!prev_px) return;
    cw = (c.w - 5 * 12) / 6;
    ch = (c.h - 12) / 2;
    for (i = 0; i < AUI_CURSOR_COUNT; i++) {
        int frames = i == AUI_CURSOR_PROGRESS || i == AUI_CURSOR_WAIT ? 4 : 1, hover;
        float x0;
        cell.x = c.x + (float)(i % 6) * (cw + 12);
        cell.y = c.y + (float)(i / 6) * (ch + 12);
        cell.w = cw;
        cell.h = ch;
        hover = aui_mouse_in(ctx, cell);
        if (hover) aui_set_cursor(ctx, i);
        aui_draw_rect(ctx, cell, 8, hover ? t->hover : t->canvas, hover ? t->line : t->line_soft, 1);
        b = aui_inset(cell, 12, 8);
        aui_text_box(ctx, aui_cut_top(&b, 20), names[i], 12, t->ink2, AUI_TEXT_ELLIPSIS);
        img = (float)prev_img[n].w / s; /* one image pixel a screen pixel */
        x0 = cell.x + (cell.w - ((float)frames * (img + 6) - 6)) * 0.5f;
        for (k = 0; k < frames; k++, n++) {
            aui_rect dst, src;
            dst.x = x0 + (float)k * (img + 6);
            dst.y = cell.y + 30 + (ch - 30 - 22 - img) * 0.5f;
            dst.w = dst.h = img;
            src.x = src.y = 0;
            src.w = src.h = (float)prev_img[n].w;
            aui_draw_image(ctx, dst, src, &prev_img[n], AUI_FILTER_NEAREST, 0, 0xFFFFFFFFu, 0);
        }
        b = cell;
        b.y = cell.y + ch - 26;
        b.h = 20;
        aui_text_box(ctx, b, frames > 1 ? "48 帧 · 60 FPS · 0.8 秒一圈" : hover ? "当前指针" : "悬停体验", 11, hover ? t->accent : t->muted,
                     AUI_TEXT_CENTER);
    }
}

static void frame(aui_ctx *ctx, void *user) {
    const aui_theme *t = aui_theme_get(ctx);
    aui_vec2 size = aui_size(ctx);
    aui_rect all, bar;
    double now = aui_time();
    (void)user;
    if (!D.snapshot) {
        sample(now);
        if (D.nft == 128) {
            memmove(D.frame_times, D.frame_times + 1, sizeof(double) * 127);
            D.nft--;
        }
        D.frame_times[D.nft++] = now;
        if (!D.paused && D.tab == 0) aui_request_frame(ctx, 1.0 / 60.0);
    }
    if (aui_key_pressed(ctx, AUI_KEY_D, AUI_MOD_CTRL)) {
        D.debug_dirty = !D.debug_dirty;
        aui_set_debug_dirty(ctx, D.debug_dirty);
    }
    all.x = all.y = 0;
    all.w = size.x;
    all.h = size.y;
    aui_draw_rect(ctx, all, 0, t->page, 0, 0);
    bar = aui_cut_top(&all, 52);
    all = aui_inset(all, 16, 14);
    if (D.tab == 0) tab_overview(ctx, all);
    else if (D.tab == 1) tab_type(ctx, all);
    else if (D.tab == 2) tab_image(ctx, all);
    else tab_icons(ctx, all);
    topbar(ctx, bar);
}

/* on_drop_files: the last file's name (not its directory) goes to the drop bar */
static void on_drop(aui_ctx *ctx, void *user, const char *const *paths, int count) {
    const char *base, *s;
    (void)ctx;
    (void)user;
    if (count <= 0) return;
    base = paths[count - 1];
    for (s = base; *s; s++)
        if (*s == '/' || *s == '\\') base = s + 1;
    snprintf(D.dropped, sizeof D.dropped, "收到 %d 个文件：%s%s", count, base, count > 1 ? " 等" : "");
    D.status[0] = 0;
}

/* ------------------------------------------------------------------ PNG (stored as fixed-Huffman deflate) */

typedef struct obuf { uint8_t *p; size_t n, cap; uint64_t acc; int nb; int err; } obuf;

static void ob_byte(obuf *o, uint8_t b) {
    if (o->n == o->cap) {
        size_t c = o->cap ? o->cap * 2 : 65536;
        uint8_t *q = realloc(o->p, c);
        if (!q) { o->err = 1; return; }
        o->p = q;
        o->cap = c;
    }
    o->p[o->n++] = b;
}

static void ob_bits(obuf *o, uint32_t v, int n) {
    o->acc |= (uint64_t)v << o->nb;
    o->nb += n;
    while (o->nb >= 8) {
        ob_byte(o, (uint8_t)o->acc);
        o->acc >>= 8;
        o->nb -= 8;
    }
}

static uint32_t rev(uint32_t c, int n) {
    uint32_t r = 0;
    int i;
    for (i = 0; i < n; i++) r |= ((c >> i) & 1u) << (n - 1 - i);
    return r;
}

static void lit(obuf *o, int s) { /* fixed Huffman literal/length code */
    if (s < 144) ob_bits(o, rev(0x30u + (uint32_t)s, 8), 8);
    else if (s < 256) ob_bits(o, rev(0x190u + (uint32_t)(s - 144), 9), 9);
    else if (s < 280) ob_bits(o, rev((uint32_t)(s - 256), 7), 7);
    else ob_bits(o, rev(0xC0u + (uint32_t)(s - 280), 8), 8);
}

static void match(obuf *o, int len, int dist) {
    static const int lb[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int le[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const int db[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                             4097, 6145, 8193, 12289, 16385, 24577};
    static const int de[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    int i = 28, j = 29;
    while (lb[i] > len) i--;
    lit(o, 257 + i);
    if (le[i]) ob_bits(o, (uint32_t)(len - lb[i]), le[i]);
    while (db[j] > dist) j--;
    ob_bits(o, rev((uint32_t)j, 5), 5);
    if (de[j]) ob_bits(o, (uint32_t)(dist - db[j]), de[j]);
}

static void deflate_fixed(obuf *o, const uint8_t *d, size_t n) {
    int32_t *head = malloc(sizeof(int32_t) * 65536);
    size_t i = 0;
    if (!head) { o->err = 1; return; }
    memset(head, 0xFF, sizeof(int32_t) * 65536);
    ob_bits(o, 1, 1); /* final block */
    ob_bits(o, 1, 2); /* fixed Huffman */
    while (i < n) {
        int best = 0;
        size_t cand = 0;
        if (i + 3 <= n) {
            uint32_t h = ((uint32_t)d[i] * 506832829u ^ (uint32_t)d[i + 1] * 2654435761u ^ (uint32_t)d[i + 2] * 40503u) >> 16;
            int32_t c = head[h];
            head[h] = (int32_t)i;
            if (c >= 0 && i - (size_t)c <= 32768) {
                size_t m = 0, lim = n - i < 258 ? n - i : 258;
                while (m < lim && d[(size_t)c + m] == d[i + m]) m++;
                if (m >= 3) {
                    best = (int)m;
                    cand = (size_t)c;
                }
            }
        }
        if (best) {
            size_t k;
            match(o, best, (int)(i - cand));
            for (k = 1; k < (size_t)best && i + k + 3 <= n; k++) {
                uint32_t h = ((uint32_t)d[i + k] * 506832829u ^ (uint32_t)d[i + k + 1] * 2654435761u ^ (uint32_t)d[i + k + 2] * 40503u) >> 16;
                head[h] = (int32_t)(i + k);
            }
            i += (size_t)best;
        } else {
            lit(o, d[i++]);
        }
    }
    lit(o, 256);
    if (o->nb) ob_bits(o, 0, 8 - o->nb);
    free(head);
}

static uint32_t crc_table[256];
static uint32_t crc32_of(const uint8_t *p, size_t n, uint32_t c) {
    size_t i;
    if (!crc_table[1]) {
        uint32_t k, b;
        for (k = 0; k < 256; k++) {
            uint32_t x = k;
            for (b = 0; b < 8; b++) x = x & 1 ? 0xEDB88320u ^ (x >> 1) : x >> 1;
            crc_table[k] = x;
        }
    }
    c = ~c;
    for (i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void chunk(obuf *o, const char *type, const uint8_t *data, size_t n) {
    uint8_t h[8];
    uint32_t c;
    size_t i;
    be32(h, (uint32_t)n);
    memcpy(h + 4, type, 4);
    for (i = 0; i < 8; i++) ob_byte(o, h[i]);
    for (i = 0; i < n; i++) ob_byte(o, data[i]);
    c = crc32_of((const uint8_t *)type, 4, 0);
    c = crc32_of(data, n, c);
    be32(h, c);
    for (i = 0; i < 4; i++) ob_byte(o, h[i]);
}

/* RGB PNG of an opaque RGBA8 frame; rows filtered with the cheapest of None, Sub and Up */
static uint8_t *png_encode(const uint8_t *rgba, int w, int h, int stride, size_t *len) {
    size_t rl = (size_t)w * 3 + 1, i;
    uint8_t *raw = malloc(rl * (size_t)h), *cand = malloc(rl * 3), ihdr[13];
    obuf z, png;
    uint32_t a = 1, b = 0;
    int x, y, f;
    memset(&z, 0, sizeof z);
    memset(&png, 0, sizeof png);
    if (!raw || !cand) {
        free(raw);
        free(cand);
        return NULL;
    }
    for (y = 0; y < h; y++) {
        const uint8_t *s = rgba + (size_t)y * (size_t)stride, *u = y ? rgba + (size_t)(y - 1) * (size_t)stride : NULL;
        unsigned long cost[3] = {0, 0, 0};
        int bestf = 0;
        for (x = 0; x < w * 3; x++) {
            int px = x / 3, ch = x % 3;
            uint8_t cur = s[px * 4 + ch], left = px ? s[(px - 1) * 4 + ch] : 0, up = u ? u[px * 4 + ch] : 0;
            cand[1 + x] = cur;
            cand[rl + 1 + x] = (uint8_t)(cur - left);
            cand[2 * rl + 1 + x] = (uint8_t)(cur - up);
            for (f = 0; f < 3; f++) {
                int v = (int8_t)cand[f * rl + 1 + x];
                cost[f] += (unsigned long)(v < 0 ? -v : v);
            }
        }
        for (f = 1; f < 3; f++)
            if (cost[f] < cost[bestf]) bestf = f;
        raw[(size_t)y * rl] = (uint8_t)(bestf == 0 ? 0 : bestf == 1 ? 1 : 2);
        memcpy(raw + (size_t)y * rl + 1, cand + (size_t)bestf * rl + 1, rl - 1);
    }
    free(cand);
    ob_byte(&z, 0x78);
    ob_byte(&z, 0x01);
    deflate_fixed(&z, raw, rl * (size_t)h);
    for (i = 0; i < rl * (size_t)h; i++) { /* Adler-32 */
        a = (a + raw[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    free(raw);
    {
        uint8_t ad[4];
        be32(ad, b << 16 | a);
        for (i = 0; i < 4; i++) ob_byte(&z, ad[i]);
    }
    {
        static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
        for (i = 0; i < 8; i++) ob_byte(&png, sig[i]);
    }
    be32(ihdr, (uint32_t)w);
    be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 2;  /* RGB */
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(&png, "IHDR", ihdr, 13);
    chunk(&png, "IDAT", z.p, z.n);
    chunk(&png, "IEND", NULL, 0);
    free(z.p);
    if (z.err || png.err) {
        free(png.p);
        return NULL;
    }
    *len = png.n;
    return png.p;
}

/* ------------------------------------------------------------------ headless rendering */

typedef struct offscreen { uint8_t *px; aui_target t; } offscreen;

static int off_init(offscreen *o, int w, int h, int format) {
    o->px = calloc((size_t)w * (size_t)h, 4);
    o->t.pixels = o->px;
    o->t.w = w;
    o->t.h = h;
    o->t.stride = w * 4;
    o->t.format = format;
    return o->px ? 0 : -1;
}

/* frame time: the clock, or for the snapshots a clock of their own, a 60th of a second a
 * frame, that a snapshot can move on (a tooltip's hover delay) without waiting */
static double snap_clock;
static double frame_clock(void) { return snap_clock > 0 ? (snap_clock += 1.0 / 60.0) : aui_time(); }

static void render_frame(aui_ctx *ctx, offscreen *o, float scale) {
    aui_irect rects[32];
    aui_begin(ctx, o->t.w, o->t.h, scale, frame_clock());
    frame(ctx, NULL);
    aui_end(ctx);
    aui_render(ctx, &o->t, rects, 32);
}

static void setup_state(aui_ctx *ctx, int tab, int dark) {
    D.tab = tab;
    D.dark = dark;
    aui_theme_set_dark(ctx, dark);
    aui_invalidate_all(ctx);
}

/* the table's context menu as a user opens it: a right click on the third row, then the
 * pointer on its second item, "打开文件位置" (the card is at the pointer: 5 units of padding,
 * then 30-unit items) */
static void open_menu(aui_ctx *ctx, offscreen *o, float scale) {
    float x = D.table_rect.x + 300, y = D.table_rect.y + 32 + 2 * 28 + 14;
    aui_in_mouse_move(ctx, x * scale, y * scale);
    aui_in_mouse_button(ctx, AUI_MOUSE_RIGHT, 1);
    render_frame(ctx, o, scale);
    aui_in_mouse_button(ctx, AUI_MOUSE_RIGHT, 0); /* released where it went down: the menu stays */
    render_frame(ctx, o, scale);
    aui_in_mouse_move(ctx, (x + 48) * scale, (y + 5 + 30 + 15) * scale);
    render_frame(ctx, o, scale);
}

/* the dirty-region button's tooltip as a user sees it: the menu of the previous snapshot
 * closed with Escape, then the pointer resting on the button for 0.6 s */
static void show_tooltip(aui_ctx *ctx, offscreen *o, float scale) {
    aui_in_key(ctx, AUI_KEY_ESCAPE, 1, 0);
    aui_in_key(ctx, AUI_KEY_ESCAPE, 0, 0);
    render_frame(ctx, o, scale);
    aui_in_mouse_move(ctx, (D.dirty_rect.x + D.dirty_rect.w * 0.5f) * scale, (D.dirty_rect.y + D.dirty_rect.h * 0.5f) * scale);
    render_frame(ctx, o, scale); /* the pointer arrives */
    snap_clock += 0.6;
    render_frame(ctx, o, scale); /* 0.6 s later: the tooltip */
}

static int snapshot(aui_ctx *ctx, const char *dir, float scale) {
    static const char *names[] = {"demo-light.png", "demo-dark.png", "demo-type.png", "demo-image.png", "demo-menu.png",
                                  "demo-tooltip.png", "demo-icons.png", "demo-icons-dark.png"};
    static const int tabs[] = {0, 0, 1, 2, 0, 0, 3, 3}, darks[] = {0, 1, 0, 1, 0, 0, 0, 1};
    offscreen o;
    int i, w = (int)(1280 * scale + 0.5f), h = (int)(800 * scale + 0.5f);
    if (aui_make_dir(dir)) {
        fprintf(stderr, "aui_demo: cannot create %s\n", dir);
        return 1;
    }
    if (off_init(&o, w, h, AUI_PIX_RGBA8)) return 1;
    D.snapshot = 1;
    D.table.sel = 3;
    D.table.sort_col = D.sort_col = 2;
    D.table.sort_desc = D.sort_desc = 1;
    resort();
    snap_clock = aui_time();
    for (i = 0; i < 8; i++) {
        char path[1024];
        size_t len = 0;
        uint8_t *png;
        setup_state(ctx, tabs[i], darks[i]);
        render_frame(ctx, &o, scale);
        if (i == 4) open_menu(ctx, &o, scale);
        if (i == 5) show_tooltip(ctx, &o, scale);
        if (i >= 6) aui_in_mouse_leave(ctx); /* the icons and cursors, nothing hovered */
        render_frame(ctx, &o, scale); /* settled: second frame of the same state */
        png = png_encode(o.px, w, h, w * 4, &len);
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        if (!png || aui_write_file(path, png, len)) {
            fprintf(stderr, "aui_demo: cannot write %s\n", path);
            free(png);
            free(o.px);
            return 1;
        }
        printf("snapshot %s  %d x %d  %lu bytes\n", path, w, h, (unsigned long)len);
        free(png);
    }
    snap_clock = 0; /* the clock again */
    free(o.px);
    return 0;
}

/* ------------------------------------------------------------------ benchmark */

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double median(double *v, int n) {
    qsort(v, (size_t)n, sizeof(double), cmp_double);
    return v[n / 2];
}

/* largest per-byte difference between one display list rasterized at two SIMD levels */
static int simd_compare(aui_ctx *ctx, int level, int *maxdiff, long *ndiff) {
    offscreen a, b;
    aui_atlas_view av;
    aui_irect all;
    int tab, k, best = aui_simd_level();
    size_t i;
    *maxdiff = 0;
    *ndiff = 0;
    if (off_init(&a, 1600, 1000, AUI_PIX_BGRA8) || off_init(&b, 1600, 1000, AUI_PIX_BGRA8)) return -1;
    all.x = all.y = 0;
    all.w = 1600;
    all.h = 1000;
    for (tab = 0; tab < 3; tab++)
        for (k = 0; k < 2; k++) {
            setup_state(ctx, tab, k);
            aui_begin(ctx, 1600, 1000, 1.25f, aui_time());
            frame(ctx, NULL);
            aui_end(ctx);
            av = aui_atlas(ctx);
            aui_simd_set(AUI_SIMD_SCALAR);
            memset(a.px, 0x55, (size_t)1600 * 1000 * 4);
            aui_raster(&a.t, aui_cmds(ctx), &av, all);
            aui_simd_set(level);
            memset(b.px, 0x55, (size_t)1600 * 1000 * 4);
            aui_raster(&b.t, aui_cmds(ctx), &av, all);
            for (i = 0; i < (size_t)1600 * 1000 * 4; i++) {
                int d = (int)a.px[i] - (int)b.px[i];
                if (d < 0) d = -d;
                if (d > *maxdiff) *maxdiff = d;
                *ndiff += d != 0;
            }
        }
    aui_simd_set(best);
    free(a.px);
    free(b.px);
    return 0;
}

static int bench(aui_ctx *ctx) {
    offscreen o;
    aui_irect rects[32];
    double t_build[40], t_raster[40], t_dirty[40], t0;
    aui_stats st;
    int i, n, ok = 1, level = aui_simd_level(), maxdiff = 0;
    long ndiff = 0;
    D.snapshot = 1;
    if (off_init(&o, 1920, 1080, AUI_PIX_BGRA8)) return 1;
    printf("aui_demo %s bench on %s, SIMD %s (best %s), fonts: ui %d, mono %d\n", AUI_VERSION, aui_platform_name(),
           aui_simd_name(level), aui_simd_name(aui_simd_best()), aui_font_count(ctx, 0), aui_font_count(ctx, 1));
    /* 1. full frame of the 100,000-row table at 1920 x 1080 */
    setup_state(ctx, 0, 0);
    render_frame(ctx, &o, 1.0f); /* warm the glyph atlas */
    for (i = 0; i < 40; i++) {
        aui_invalidate_all(ctx);
        t0 = aui_time();
        aui_begin(ctx, 1920, 1080, 1.0f, t0);
        frame(ctx, NULL);
        aui_end(ctx);
        t_build[i] = (aui_time() - t0) * 1000;
        t0 = aui_time();
        aui_render(ctx, &o.t, rects, 32);
        t_raster[i] = (aui_time() - t0) * 1000;
    }
    aui_get_stats(ctx, &st);
    printf("1. 100,000-row table, 1920x1080 full frame: layout + display list %.3f ms (%u commands, %u glyphs), "
           "raster %.3f ms (median of 40)\n",
           median(t_build, 40), st.cmds, st.glyph_cmds, median(t_raster, 40));
    if (median(t_raster, 40) >= 4.0) ok = 0;
    /* 2. a dirty refresh: the hovered row moves by one */
    for (i = 0; i < 40; i++) {
        aui_in_mouse_move(ctx, 600, (float)(420 + (i % 2) * 28));
        aui_begin(ctx, 1920, 1080, 1.0f, aui_time());
        frame(ctx, NULL);
        aui_end(ctx);
        t0 = aui_time();
        n = aui_render(ctx, &o.t, rects, 32);
        t_dirty[i] = (aui_time() - t0) * 1000;
    }
    aui_get_stats(ctx, &st);
    printf("2. dirty refresh (hover moves one row): %.3f ms, %d rectangle(s), %lu pixels (%.1f%% of the frame)\n",
           median(t_dirty, 40), n, (unsigned long)st.dirty_px, 100.0 * (double)st.dirty_px / (1920.0 * 1080.0));
    if (median(t_dirty, 40) >= 1.0) ok = 0;
    aui_in_mouse_leave(ctx);
    /* 3. 1000 distinct Hanzi (the first 1000 of GB 2312 level 1): cold rasterization, then
     * the throughput of drawing them from the atlas */
    if (aui_font_count(ctx, 0)) {
        int len = (int)strlen(HANZI1000);
        uint64_t miss0;
        aui_get_stats(ctx, &st);
        miss0 = st.glyph_misses;
        aui_begin(ctx, 1920, 1080, 1.0f, aui_time());
        t0 = aui_time();
        aui_text(ctx, 0, 0, HANZI1000, len, 20, 0x000000FFu, 0);
        t0 = (aui_time() - t0) * 1000;
        aui_end(ctx);
        aui_get_stats(ctx, &st);
        printf("3. 1000 distinct Hanzi at 20 px, cold: %.2f ms (%.2f us per glyph, %lu rasterized into the atlas)", t0,
               t0 * 1000.0 / 1000.0, (unsigned long)(st.glyph_misses - miss0));
        {
            aui_atlas_view av;
            aui_irect all;
            int reps = 0;
            double tr;
            aui_begin(ctx, 1920, 1080, 1.0f, aui_time());
            for (i = 0; i < 40; i++) aui_text(ctx, 0, (float)(i * 26), HANZI1000, len, 20, 0x181715FFu, 0);
            aui_end(ctx);
            aui_get_stats(ctx, &st);
            av = aui_atlas(ctx);
            all.x = all.y = 0;
            all.w = 1920;
            all.h = 1080;
            t0 = aui_time();
            do {
                aui_raster(&o.t, aui_cmds(ctx), &av, all);
                reps++;
                tr = aui_time() - t0;
            } while (tr < 0.3);
            printf("; hot: %.1f M glyphs/s from the atlas (%u glyph commands a frame)\n",
                   (double)st.glyph_cmds * reps / tr / 1e6, st.glyph_cmds);
        }
    } else {
        printf("3. no font found: glyph timings skipped\n");
    }
    /* 4. SIMD against the scalar reference */
    if (level != AUI_SIMD_SCALAR) {
        simd_compare(ctx, level, &maxdiff, &ndiff);
        printf("4. %s vs scalar reference, 6 frames 1600x1000: max difference %d LSB, %ld bytes differ: %s\n",
               aui_simd_name(level), maxdiff, ndiff, maxdiff <= 1 ? "PASS" : "FAIL");
        if (level == AUI_SIMD_AVX2) {
            aui_simd_set(AUI_SIMD_SSE2);
            simd_compare(ctx, AUI_SIMD_SSE2, &maxdiff, &ndiff);
            printf("   SSE2 vs scalar reference: max difference %d LSB, %ld bytes differ: %s\n", maxdiff, ndiff,
                   maxdiff <= 1 ? "PASS" : "FAIL");
            aui_simd_set(level);
        }
        if (maxdiff > 1) ok = 0;
    } else {
        printf("4. scalar build: nothing to compare\n");
    }
    printf("gates: full frame raster < 4 ms, dirty refresh < 1 ms, SIMD <= 1 LSB: %s\n", ok ? "PASS" : "FAIL");
    free(o.px);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------------ self-test */

static int fails;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "selftest FAIL: %s\n", what); fails++; } } while (0)

static int selftest(aui_ctx *ctx) {
    offscreen o;
    aui_cmd_list cl;
    aui_cmd_rect r;
    aui_irect all, rects[32];
    uint32_t cp;
    uint8_t *png;
    size_t len;
    int n, lvl;
    /* UTF-8 */
    CHECK(aui_utf8_decode("\xE4\xB8\xAD", 3, &cp) == 3 && cp == 0x4E2D, "UTF-8 decode");
    CHECK(aui_utf8_decode("\xC0\xAF", 2, &cp) == 1 && cp == 0xFFFD, "UTF-8 overlong");
    CHECK(aui_utf8_decode("\xED\xA0\x80", 3, &cp) == 1 && cp == 0xFFFD, "UTF-8 surrogate");
    CHECK(aui_utf8_decode("\xF0\x9F\x98", 3, &cp) == 3 && cp == 0xFFFD, "UTF-8 truncated");
    /* a rounded rectangle, raster at every SIMD level, identical within 1 LSB */
    if (off_init(&o, 64, 48, AUI_PIX_BGRA8)) return 1;
    aui_cmd_init(&cl);
    memset(&r, 0, sizeof r);
    r.x = 4.5f;
    r.y = 6.25f;
    r.w = 50;
    r.h = 30;
    r.r[0] = r.r[2] = 9;
    r.fill = 0xa84c12FFu;
    r.stroke = 0x181715FFu;
    r.stroke_w = 1.5f;
    aui_cmd_add_rect(&cl, &r);
    all.x = all.y = 0;
    all.w = 64;
    all.h = 48;
    {
        uint8_t ref[64 * 48 * 4];
        int best = aui_simd_level(), diff = 0;
        size_t i;
        aui_simd_set(AUI_SIMD_SCALAR);
        memset(o.px, 0xFF, sizeof ref);
        aui_raster(&o.t, &cl, NULL, all);
        memcpy(ref, o.px, sizeof ref);
        for (lvl = 1; lvl <= 3; lvl++) {
            if (aui_simd_set(lvl) != lvl) continue;
            memset(o.px, 0xFF, sizeof ref);
            aui_raster(&o.t, &cl, NULL, all);
            for (i = 0; i < sizeof ref; i++) {
                int d = (int)ref[i] - (int)o.px[i];
                if ((d < 0 ? -d : d) > diff) diff = d < 0 ? -d : d;
            }
        }
        aui_simd_set(best);
        CHECK(diff <= 1, "SIMD kernels match the scalar reference");
        CHECK(ref[(20 * 64 + 30) * 4 + 2] == 0xa8 && ref[(20 * 64 + 30) * 4] == 0x12, "rectangle interior colour");
        CHECK(ref[(1 * 64 + 1) * 4] == 0xFF, "outside the rectangle untouched");
    }
    aui_cmd_free(&cl);
    free(o.px);
    /* a frame: unchanged frames draw nothing */
    if (off_init(&o, 640, 400, AUI_PIX_BGRA8)) return 1;
    setup_state(ctx, 0, 0);
    D.snapshot = 1;
    render_frame(ctx, &o, 1.0f);
    CHECK(aui_render(ctx, &o.t, rects, 32) == 0, "rendering the same display list twice draws nothing");
    render_frame(ctx, &o, 1.0f); /* the atlas readout settles after the first frame */
    aui_begin(ctx, 640, 400, 1.0f, aui_time());
    frame(ctx, NULL);
    aui_end(ctx);
    n = aui_render(ctx, &o.t, rects, 32);
    CHECK(n == 0, "an unchanged frame draws nothing");
    png = png_encode(o.px, 640, 400, 640 * 4, &len);
    CHECK(png && len > 100 && !memcmp(png + 1, "PNG", 3), "PNG encoder");
    free(png);
    free(o.px);
    printf("aui_demo %s selftest on %s (%s): UTF-8, SIMD kernels against the scalar reference, frame "
           "differencing, PNG encoder: %s\n",
           AUI_VERSION, aui_platform_name(), aui_simd_name(aui_simd_level()), fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}

/* ------------------------------------------------------------------ main */

int main(int argc, char **argv) {
    aui_ctx *ctx;
    aui_app app;
    const char *snap = NULL, *font = NULL, *mono = NULL;
    float scale = 1.5f;
    int i, mode = 0, frames = 0, rc;
    aui_main_args(&argc, &argv);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--snapshot") && i + 1 < argc) { mode = 1; snap = argv[++i]; }
        else if (!strcmp(argv[i], "--bench")) mode = 2;
        else if (!strcmp(argv[i], "--selftest")) mode = 3;
        else if (!strcmp(argv[i], "--font") && i + 1 < argc) font = argv[++i];
        else if (!strcmp(argv[i], "--mono") && i + 1 < argc) mono = argv[++i];
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--tab") && i + 1 < argc) D.tab = atoi(argv[++i]) % 4;
        else if (!strcmp(argv[i], "--dark")) D.dark = 1;
        else if (!strcmp(argv[i], "--version")) { printf("aui_demo %s\n", AUI_VERSION); return 0; }
        else {
            fprintf(stderr, "usage: aui_demo [--snapshot DIR | --bench | --selftest] [--font FILE] [--mono FILE] [--scale S]"
                            " [--frames N] [--tab 0|1|2|3] [--dark]\n");
            return 2;
        }
    }
    if (!(scale >= 1.0f && scale <= 3.0f)) scale = 1.5f;
    ctx = aui_create();
    if (!ctx || make_model()) {
        fprintf(stderr, "aui_demo: out of memory\n");
        return 1;
    }
    if (font && aui_font_add(ctx, AUI_FONT_UI, font, 0, NULL)) fprintf(stderr, "aui_demo: cannot load %s\n", font);
    if (mono && aui_font_add(ctx, AUI_FONT_MONO, mono, 0, NULL)) fprintf(stderr, "aui_demo: cannot load %s\n", mono);
    aui_font_autodetect(ctx);
    aui_theme_set_dark(ctx, D.dark);
    aui_vtable_init(&D.table);
    aui_imageview_init(&D.view);
    make_image(1024, 768);
    D.last_sample = aui_time() - (double)SPARK / 60.0;
    sample(aui_time()); /* a full plot from the start */
    if (mode == 1) rc = snapshot(ctx, snap, scale);
    else if (mode == 2) rc = bench(ctx);
    else if (mode == 3) rc = selftest(ctx);
    else {
        memset(&app, 0, sizeof app);
        app.title = "Acuens / ui — 演示";
        app.width = 1280;
        app.height = 800;
        app.frame = frame;
        app.on_drop_files = on_drop;
        app.exit_after_frames = frames;
        rc = aui_run(ctx, &app);
    }
    aui_image_mips_free(D.img, D.nimg);
    free(D.img_px);
    free(prev_px);
    free(D.p);
    free(D.order);
    free(D.vis);
    aui_destroy(ctx);
    return rc;
}
