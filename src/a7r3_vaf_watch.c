/* Strictly read-only pure-RAM RTOS state flight recorder for Sony ILCE-7RM3 v3.10.
 *
 * Maps the RTOS DRAM window via /dev/mem (O_RDONLY | O_SYNC, PROT_READ) and logs
 * state transitions into /tmp_bt/vaf_watch.log so Movie-mode AF-C blockers can be
 * observed without keeping USB attached.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define RTOS_VA_BASE        0x64000000u
#define RTOS_VA_SIZE        0x00800000u
#define DEFAULT_PA_BASE     0x04000000u

#define LOG_PATH            "/tmp_bt/vaf_watch.log"
#define PID_PATH            "/tmp_bt/vaf_watch.pid"
#define STOP_PATH           "/tmp_bt/vaf_watch.stop"
#define LOG_MAX_BYTES       524288L
#define MAX_TICKS           6000u /* 10 min @ 100ms */

#define LIBMWF_MP_INHTBL_OFF 0x41cc0u
#define INH_WORDS            192u

/* Verified ILCE-7RM3 v3.10 RTOS addresses */
#define VA_G_LENS_OBJ_SLOT   0x647282c8u
#define VA_G_LENS_INFO_SLOT  0x6472e364u
#define VA_RAW_LENS_INFO     0x64726e8eu
#define VA_NID_LENS_INFO     0x64655b9bu
#define VA_CAPS_4D49E        0x64655b91u
#define VA_NID_206A          0x64655c61u
#define VA_CACHED_CAPS_4D49E 0x6466c1ccu
#define VA_CACHED_NID_LENS   0x6466c246u
#define VA_LAEA_STATUS_BUF   0x64659af3u
#define VA_FPPD_FLAG_1       0x64655b70u
#define VA_FPPD_FLAG_2       0x64655b6fu
#define VA_MOUNT_DIVIDED     0x6430fe7cu
#define VA_RESTR_BYTE        0x64659490u
#define VA_CAM_CTX           0x645f7ff0u
#define VA_AF_INHIBIT_STRUCT 0x64625c9eu
#define VA_AF_STATE_OBJ      0x64213148u
#define VA_NID_PUB_OBJ       0x643538e8u
#define VA_G_638206F4        0x6421df38u
#define VA_G_6380B0C0        0x64219244u
#define VA_G_640E0800        0x640e0800u
#define VA_AF_OBJ_SLOT       0x646cb3b4u
#define VA_ZPD_EN_848A7C     0x64655b6eu
#define VA_ZPD_READY_84955C  0x64655b7au
#define VA_ZPD_BLK_CF784C    0x642bc894u
#define VA_CAPS_26D4         0x6462789eu
#define VA_FLAG_CE3FC6       0x64654acbu
#define VA_FLAG_7C9CE2       0x64654ab5u
#define VA_FLAG_5F0C         0x64654cedu
#define VA_HYB_7E7B44        0x642145ecu
#define VA_HYB_7E7B7C        0x642145edu
#define VA_HYB_MODE          0x642145ecu
#define VA_HYB_ACTIVE        0x642145edu
#define VA_HYB_AUX_EF        0x642145efu
#define VA_AF_MODE_C04       0x64212c04u
#define VA_AF_MODE_C08       0x64212c08u
#define VA_MON_81FD64        0x640de308u
#define VA_GATE_C2E40        0x64726c0au
#define VA_AF_PRODUCER_ROOT  0x643538e8u
#define VA_CURRENT_AF_REQ    0x64212cdcu
#define VA_GLOBAL_AF_CMD     0x6460a44cu
#define VA_AF_WINDOW_DST     0x64654b06u
#define VA_AF_WINDOW_SRC     0x64654b35u
#define VA_MOV_KILL_15       0x64214101u /* 0x642140ec + 0x15 */
#define VA_MOV_3AB8          0x64213ab8u
#define VA_LC_RAN_E2B        0x64654e2bu
#define VA_LC_CTRL_83FE      0x646183feu
#define VA_CFG_117E          0x6462117eu
#define VA_CF7FA4_2CA        0x640de762u /* 0x640de498 + 0x2ca */
#define VA_ST_4E             0x64213196u /* 0x64213148 + 0x4e */
#define VA_INH_73            0x64625d11u /* 0x64625c9e + 0x73 */
#define VA_FLG_ABE           0x64654abeu
#define VA_LC_SPD_BR1        0x6460a6dau
#define VA_LC_SPD_BR2        0x6460a728u

static const volatile uint8_t *g_map = NULL;

struct raw_timespec32 {
    long tv_sec;
    long tv_nsec;
};

static void sys_msleep(unsigned ms)
{
    struct raw_timespec32 req;
    register long r0 __asm__("r0") = (long)&req;
    register long r1 __asm__("r1") = 0;
    register long r7 __asm__("r7") = 162; /* ARM EABI __NR_nanosleep */

    req.tv_sec = (long)(ms / 1000u);
    req.tv_nsec = (long)((ms % 1000u) * 1000000u);
    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r7)
                     : "memory");
}

static inline uint8_t rd8(uint32_t va)
{
    if (va < RTOS_VA_BASE || va >= RTOS_VA_BASE + RTOS_VA_SIZE)
        return 0xffu;
    return g_map[va - RTOS_VA_BASE];
}

static inline uint32_t rd32(uint32_t va)
{
    uint32_t off;
    if (va < RTOS_VA_BASE || va > RTOS_VA_BASE + RTOS_VA_SIZE - 4u)
        return 0xffffffffu;
    if ((va & 3u) != 0u)
        return 0xffffffffu;
    off = va - RTOS_VA_BASE;
    return *(const volatile uint32_t *)(g_map + off);
}

static inline uint16_t rd16(uint32_t va)
{
    if (va < RTOS_VA_BASE || va > RTOS_VA_BASE + RTOS_VA_SIZE - 2u)
        return 0xffffu;
    return (uint16_t)rd8(va) | ((uint16_t)rd8(va + 1u) << 8);
}

static inline int in_win(uint32_t va, uint32_t len)
{
    return (va >= RTOS_VA_BASE && va <= RTOS_VA_BASE + RTOS_VA_SIZE - len);
}

struct vaf_snap {
    uint32_t lens_obj;
    uint32_t lens_type;
    uint32_t g_lens_info;
    uint16_t info_proto;
    uint16_t info_lid;
    uint8_t  info_4e;
    uint8_t  info_52;
    uint8_t  info_65;
    uint8_t  info_9a;
    uint8_t  info_106;
    uint8_t  raw[32];
    uint8_t  nid_8_10[9];
    uint8_t  nid_72_89[24];
    uint8_t  caps[2];
    uint8_t  nid206a[4];
    uint8_t  ccaps[2];
    uint8_t  cnid[10]; /* +8,+9,+a,+b,+c,+72,+78,+79,+85,+86 */
    uint8_t  laea_stat[6];
    uint8_t  fppd1;
    uint8_t  fppd2;
    uint32_t mdiv0;
    uint8_t  restr;
    uint32_t ctx_178;
    uint32_t ctx_17c;
    uint32_t ctx_544;
    uint32_t ctx_5c4;
    uint32_t ctx_5ec;
    uint32_t ctx_674;
    uint8_t  ctx_718;
    uint8_t  af_inh_0_8[9];
    uint8_t  af_inh_36;
    uint8_t  af_inh_8f;
    uint8_t  af_st_36;
    uint8_t  af_st_162;
    uint32_t pub_ctx;
    uint8_t  pub_162;
    uint32_t g_638206f4;
    uint32_t g_6380b0c0;
    uint8_t  g_640e0800[8];
    uint8_t  g_640e0833[2];
    uint32_t af_obj;
    uint8_t  af_state;
    uint32_t af_1a4;
    uint8_t  af_1a8;
    uint32_t ctx_630;
    uint32_t ctx_634;
    uint8_t  g206_14;
    uint32_t g206_18;
    uint32_t g206_20;
    uint32_t g206_38;
    uint8_t  mon_81fd64[4];
    uint8_t  zpd_848a7c;
    uint8_t  zpd_5b78;
    uint8_t  zpd_5b7a;
    uint8_t  zpd_c892;
    uint8_t  zpd_c894;
    uint8_t  zpd_c895;
    uint8_t  caps_6c;
    uint8_t  caps_74;
    uint8_t  caps_7b;
    uint8_t  caps_93;
    uint8_t  caps_95;
    uint8_t  flag_ce3fc6;
    uint8_t  flag_7c9ce2;
    uint8_t  flag_5f0c;
    uint8_t  hyb_7e7b44;
    uint8_t  hyb_7e7b7c;
    uint8_t  hyb_ec;
    uint8_t  hyb_ed;
    uint8_t  hyb_ef;
    uint32_t af_mode_c04;
    uint32_t af_mode_c08;
    uint8_t  gate_c2e40;
    uint32_t af_producer_root;
    uint16_t upstream_af_cmd;
    uint32_t current_af_req;
    uint16_t current_req_cmd;
    uint16_t global_af_cmd;
    uint8_t  af_drive_mode_1b0;
    uint16_t af_obj_cmd_1b2;
    uint16_t af_obj_prev_4a;
    uint8_t  af_engine_drive_state;
    uint8_t  af_engine_override_bd5;
    uint8_t  native_auto_override_flag;
    uint8_t  af_window_dst[12];
    uint8_t  af_window_src[12];
    uint8_t  mov_kill_15;
    uint8_t  mov_en_27;
    uint8_t  mov_29;
    uint8_t  mov_out_dir;
    uint8_t  mov_mode_91;
    uint32_t mov_spd_5c;
    uint32_t mov_out_delta;
    uint32_t mov_out_spd;
    uint8_t  lc_ran_e2b;
    uint8_t  lc_br_3;
    uint8_t  lc_ff;
    uint8_t  lc_flags[7]; /* +0x4b,+0x4d,+0x4e,+0x4f,+0x50,+0x51,+0x55 */
    uint8_t  cfg_11;
    uint8_t  cfg_1a;
    uint8_t  cf7fa4_2ca;
    uint8_t  st_4e;
    uint8_t  inh_73;
    uint8_t  flg_abe;
    uint8_t  af_37;
    uint8_t  af_16a;
    uint8_t  af_1bc;
    uint32_t af_58;
    uint16_t lc_spd_br1;
    uint16_t lc_spd_br2;
    int      im_pid;
    uint32_t mwf_base;
    uint32_t inh_tbl_ptr;
    uint8_t  inh_row0_ok;
    uint8_t  inh_15d_ok;
    uint8_t  inh_15e_ok;
    uint8_t  inh_161_ok;
    uint8_t  inh_423_ok;
    uint32_t inh_row0[INH_WORDS];
    uint32_t inh_15d[INH_WORDS]; /* Feature 0x015d FocusMode ROOT */
    uint32_t inh_15e[INH_WORDS]; /* Feature 0x015e FocusMode MF */
    uint32_t inh_161[INH_WORDS]; /* Feature 0x0161 FocusMode AF-C */
    uint32_t inh_423[INH_WORDS]; /* Feature 0x0423 FocusMode AF-Z */
};

static int is_all_digits(const char *s)
{
    const char *p = s;
    if (!p || !*p)
        return 0;
    while (*p) {
        if (*p < '0' || *p > '9')
            return 0;
        p++;
    }
    return 1;
}

static int find_im_elf_mwf(int *out_pid, uint32_t *out_mwf_base)
{
    DIR *dir;
    struct dirent *ent;
    int found_pid = -1;
    uint32_t mwf_base = 0u;

    *out_pid = -1;
    *out_mwf_base = 0u;

    dir = opendir("/proc");
    if (!dir)
        return -1;
    while ((ent = readdir(dir)) != NULL) {
        char path[96];
        char buf[256];
        FILE *fp;
        size_t n;
        int match = 0;

        if (!is_all_digits(ent->d_name))
            continue;

        snprintf(path, sizeof(path), "/proc/%s/cmdline", ent->d_name);
        fp = fopen(path, "rb");
        if (fp) {
            n = fread(buf, 1, sizeof(buf) - 1, fp);
            fclose(fp);
            buf[n] = '\0';
            if (n > 0 && strstr(buf, "im.elf") != NULL)
                match = 1;
        }
        if (!match) {
            snprintf(path, sizeof(path), "/proc/%s/comm", ent->d_name);
            fp = fopen(path, "rb");
            if (fp) {
                n = fread(buf, 1, sizeof(buf) - 1, fp);
                fclose(fp);
                buf[n] = '\0';
                if (n > 0 && strstr(buf, "im.elf") != NULL)
                    match = 1;
            }
        }
        if (!match)
            continue;

        found_pid = (int)strtol(ent->d_name, NULL, 10);
        snprintf(path, sizeof(path), "/proc/%d/maps", found_pid);
        fp = fopen(path, "r");
        if (fp) {
            char line[384];
            while (fgets(line, sizeof(line), fp) != NULL) {
                if (strstr(line, "/usr/lib/libMWF.so") != NULL) {
                    mwf_base = (uint32_t)strtoul(line, NULL, 16);
                    break;
                }
            }
            fclose(fp);
        }
        break;
    }
    closedir(dir);

    if (found_pid <= 0)
        return -1;
    *out_pid = found_pid;
    *out_mwf_base = mwf_base;
    return 0;
}

static int read_proc_mem(int mem_fd, uint32_t va, void *buf, size_t len)
{
    uint8_t *dst = (uint8_t *)buf;
    size_t got = 0;

    if (mem_fd < 0)
        return -1;
    if (lseek(mem_fd, (off_t)(uint64_t)va, SEEK_SET) == (off_t)-1)
        return -1;
    while (got < len) {
        ssize_t n = read(mem_fd, dst + got, len - got);
        if (n <= 0)
            return -1;
        got += (size_t)n;
    }
    return 0;
}

static void capture_snap(struct vaf_snap *s, int im_mem_fd, int im_pid, uint32_t mwf_base)
{
    uint32_t i;
    static const uint32_t cnid_offs[10] = {
        0x08u, 0x09u, 0x0au, 0x0bu, 0x0cu,
        0x72u, 0x78u, 0x79u, 0x85u, 0x86u
    };

    memset(s, 0, sizeof(*s));
    s->lens_obj = rd32(VA_G_LENS_OBJ_SLOT);
    s->lens_type = (in_win(s->lens_obj, 0x14u) && (s->lens_obj & 3u) == 0u)
        ? rd32(s->lens_obj + 0x10u) : 0xffffffffu;
    s->g_lens_info = rd32(VA_G_LENS_INFO_SLOT);
    if (in_win(s->g_lens_info, 0x108u)) {
        s->info_proto = (uint16_t)rd8(s->g_lens_info + 0x24u) |
                        ((uint16_t)rd8(s->g_lens_info + 0x25u) << 8);
        s->info_lid = (uint16_t)rd8(s->g_lens_info + 0x2bu) |
                      ((uint16_t)rd8(s->g_lens_info + 0x2cu) << 8);
        s->info_4e = rd8(s->g_lens_info + 0x4eu);
        s->info_52 = rd8(s->g_lens_info + 0x52u);
        s->info_65 = rd8(s->g_lens_info + 0x65u);
        s->info_9a = rd8(s->g_lens_info + 0x9au);
        s->info_106 = rd8(s->g_lens_info + 0x106u);
    }

    for (i = 0u; i < 32u; i++)
        s->raw[i] = rd8(VA_RAW_LENS_INFO + i);
    for (i = 0u; i < 9u; i++)
        s->nid_8_10[i] = rd8(VA_NID_LENS_INFO + 0x08u + i);
    for (i = 0u; i < 24u; i++)
        s->nid_72_89[i] = rd8(VA_NID_LENS_INFO + 0x72u + i);

    s->caps[0] = rd8(VA_CAPS_4D49E + 8u);
    s->caps[1] = rd8(VA_CAPS_4D49E + 9u);
    for (i = 0u; i < 4u; i++)
        s->nid206a[i] = rd8(VA_NID_206A + 8u + i);

    s->ccaps[0] = rd8(VA_CACHED_CAPS_4D49E + 8u);
    s->ccaps[1] = rd8(VA_CACHED_CAPS_4D49E + 9u);
    for (i = 0u; i < 10u; i++)
        s->cnid[i] = rd8(VA_CACHED_NID_LENS + cnid_offs[i]);

    for (i = 0u; i < 6u; i++)
        s->laea_stat[i] = rd8(VA_LAEA_STATUS_BUF + i);
    s->fppd1 = rd8(VA_FPPD_FLAG_1);
    s->fppd2 = rd8(VA_FPPD_FLAG_2);
    s->mdiv0 = rd32(VA_MOUNT_DIVIDED);
    s->restr = rd8(VA_RESTR_BYTE);

    s->ctx_178 = rd32(VA_CAM_CTX + 0x178u);
    s->ctx_17c = rd32(VA_CAM_CTX + 0x17cu);
    s->ctx_544 = rd32(VA_CAM_CTX + 0x544u);
    s->ctx_5c4 = rd32(VA_CAM_CTX + 0x5c4u);
    s->ctx_5ec = rd32(VA_CAM_CTX + 0x5ecu);
    s->ctx_674 = rd32(VA_CAM_CTX + 0x674u);
    s->ctx_718 = rd8(VA_CAM_CTX + 0x718u);

    for (i = 0u; i < 9u; i++)
        s->af_inh_0_8[i] = rd8(VA_AF_INHIBIT_STRUCT + i);
    s->af_inh_36 = rd8(VA_AF_INHIBIT_STRUCT + 0x36u);
    s->af_inh_8f = rd8(VA_AF_INHIBIT_STRUCT + 0x8fu);
    s->af_st_36 = rd8(VA_AF_STATE_OBJ + 0x36u);
    s->af_st_162 = rd8(VA_AF_STATE_OBJ + 0x162u);

    s->pub_ctx = rd32(VA_NID_PUB_OBJ + 0x2cu);
    s->pub_162 = in_win(s->pub_ctx, 0x163u) ? rd8(s->pub_ctx + 0x162u) : 0xffu;

    s->g_638206f4 = rd32(VA_G_638206F4);
    s->g_6380b0c0 = rd32(VA_G_6380B0C0);
    for (i = 0u; i < 8u; i++)
        s->g_640e0800[i] = rd8(VA_G_640E0800 + i);
    s->g_640e0833[0] = rd8(VA_G_640E0800 + 0x33u);
    s->g_640e0833[1] = rd8(VA_G_640E0800 + 0x34u);

    s->af_obj = rd32(VA_AF_OBJ_SLOT);
    if (in_win(s->af_obj, 0x1c0u)) {
        s->af_37 = rd8(s->af_obj + 0x37u);
        s->af_58 = ((s->af_obj & 3u) == 0u) ? rd32(s->af_obj + 0x58u) : 0xffffffffu;
        s->af_16a = rd8(s->af_obj + 0x16au);
        s->af_state = rd8(s->af_obj + 0x188u);
        s->af_1a4 = ((s->af_obj & 3u) == 0u) ? rd32(s->af_obj + 0x1a4u) : 0xffffffffu;
        s->af_1a8 = rd8(s->af_obj + 0x1a8u);
        s->af_drive_mode_1b0 = rd8(s->af_obj + 0x1b0u);
        s->af_obj_cmd_1b2 = ((s->af_obj & 1u) == 0u) ?
            rd16(s->af_obj + 0x1b2u) : 0xffffu;
        s->af_obj_prev_4a = ((s->af_obj & 1u) == 0u) ?
            rd16(s->af_obj + 0x4au) : 0xffffu;
        s->af_1bc = rd8(s->af_obj + 0x1bcu);
    } else {
        s->af_37 = 0xffu;
        s->af_58 = 0xffffffffu;
        s->af_16a = 0xffu;
        s->af_state = 0xffu;
        s->af_1a4 = 0xffffffffu;
        s->af_1a8 = 0xffu;
        s->af_drive_mode_1b0 = 0xffu;
        s->af_obj_cmd_1b2 = 0xffffu;
        s->af_obj_prev_4a = 0xffffu;
        s->af_1bc = 0xffu;
    }
    s->af_engine_drive_state = rd8(0x64654cd2u);
    s->af_engine_override_bd5 = rd8(0x64654bd5u);
    s->native_auto_override_flag = rd8(0x64654cf2u);
    s->ctx_630 = rd32(VA_CAM_CTX + 0x630u);
    s->ctx_634 = rd32(VA_CAM_CTX + 0x634u);
    s->g206_14 = rd8(VA_G_638206F4 + 0x14u);
    s->g206_18 = rd32(VA_G_638206F4 + 0x18u);
    s->g206_20 = rd32(VA_G_638206F4 + 0x20u);
    s->g206_38 = rd32(VA_G_638206F4 + 0x38u);
    for (i = 0u; i < 4u; i++)
        s->mon_81fd64[i] = rd8(VA_MON_81FD64 + i);
    s->zpd_848a7c = rd8(VA_ZPD_EN_848A7C);
    s->zpd_5b78 = rd8(0x64655b78u);
    s->zpd_5b7a = rd8(VA_ZPD_READY_84955C);
    s->zpd_c892 = rd8(0x642bc892u);
    s->zpd_c894 = rd8(VA_ZPD_BLK_CF784C);
    s->zpd_c895 = rd8(VA_ZPD_BLK_CF784C + 1u);
    s->caps_6c = rd8(VA_CAPS_26D4 + 0x6cu);
    s->caps_74 = rd8(VA_CAPS_26D4 + 0x74u);
    s->caps_7b = rd8(VA_CAPS_26D4 + 0x7bu);
    s->caps_93 = rd8(VA_CAPS_26D4 + 0x93u);
    s->caps_95 = rd8(VA_CAPS_26D4 + 0x95u);
    s->flag_ce3fc6 = rd8(VA_FLAG_CE3FC6);
    s->flag_7c9ce2 = rd8(VA_FLAG_7C9CE2);
    s->flag_5f0c = rd8(VA_FLAG_5F0C);
    s->hyb_7e7b44 = rd8(VA_HYB_7E7B44);
    s->hyb_7e7b7c = rd8(VA_HYB_7E7B7C);
    s->hyb_ec = rd8(VA_HYB_MODE);
    s->hyb_ed = rd8(VA_HYB_ACTIVE);
    s->hyb_ef = rd8(VA_HYB_AUX_EF);
    s->af_mode_c04 = rd32(VA_AF_MODE_C04);
    s->af_mode_c08 = rd32(VA_AF_MODE_C08);
    s->gate_c2e40 = rd8(VA_GATE_C2E40);
    s->af_producer_root = rd32(VA_AF_PRODUCER_ROOT);
    s->upstream_af_cmd = in_win(s->af_producer_root, 0x10u)
        ? rd16(s->af_producer_root + 4u) : 0xffffu;
    s->current_af_req = rd32(VA_CURRENT_AF_REQ);
    s->current_req_cmd = in_win(s->current_af_req, 0x10u)
        ? rd16(s->current_af_req + 4u) : 0xffffu;
    s->global_af_cmd = rd16(VA_GLOBAL_AF_CMD);
    for (i = 0u; i < 12u; i++)
        s->af_window_dst[i] = rd8(VA_AF_WINDOW_DST + i);
    for (i = 0u; i < 12u; i++)
        s->af_window_src[i] = rd8(VA_AF_WINDOW_SRC + i);

    {
        static const uint32_t lcf_offs[7] = {
            0x4bu, 0x4du, 0x4eu, 0x4fu, 0x50u, 0x51u, 0x55u
        };
        s->mov_kill_15 = rd8(VA_MOV_KILL_15);
        s->mov_en_27 = rd8(VA_MOV_3AB8 + 0x27u);
        s->mov_29 = rd8(VA_MOV_3AB8 + 0x29u);
        s->mov_spd_5c = rd32(VA_MOV_3AB8 + 0x5cu);
        s->mov_out_delta = rd32(VA_MOV_3AB8 + 0x88u);
        s->mov_out_spd = rd32(VA_MOV_3AB8 + 0x8cu);
        s->mov_out_dir = rd8(VA_MOV_3AB8 + 0x90u);
        s->mov_mode_91 = rd8(VA_MOV_3AB8 + 0x91u);
        s->lc_ran_e2b = rd8(VA_LC_RAN_E2B);
        s->lc_br_3 = rd8(VA_LC_CTRL_83FE + 3u);
        s->lc_ff = rd8(VA_LC_CTRL_83FE + 0xffu);
        for (i = 0u; i < 7u; i++)
            s->lc_flags[i] = rd8(VA_LC_CTRL_83FE + lcf_offs[i]);
        s->cfg_11 = rd8(VA_CFG_117E + 0x11u);
        s->cfg_1a = rd8(VA_CFG_117E + 0x1au);
        s->cf7fa4_2ca = rd8(VA_CF7FA4_2CA);
        s->st_4e = rd8(VA_ST_4E);
        s->inh_73 = rd8(VA_INH_73);
        s->flg_abe = rd8(VA_FLG_ABE);
        s->lc_spd_br1 = rd16(VA_LC_SPD_BR1);
        s->lc_spd_br2 = rd16(VA_LC_SPD_BR2);
    }

    s->im_pid = im_pid;
    s->mwf_base = mwf_base;
    if (im_mem_fd >= 0 && mwf_base != 0u) {
        uint32_t ptr = 0u;
        if (read_proc_mem(im_mem_fd, mwf_base + LIBMWF_MP_INHTBL_OFF, &ptr, sizeof(ptr)) == 0 &&
            ptr >= 0x00100000u && ptr < 0xbf000000u && (ptr & 3u) == 0u) {
            const uint32_t row_bytes = INH_WORDS * 4u;
            s->inh_tbl_ptr = ptr;
            if (read_proc_mem(im_mem_fd, ptr, s->inh_row0, row_bytes) == 0)
                s->inh_row0_ok = 1u;
            if (read_proc_mem(im_mem_fd, ptr + 0x015du * row_bytes, s->inh_15d, row_bytes) == 0)
                s->inh_15d_ok = 1u;
            if (read_proc_mem(im_mem_fd, ptr + 0x015eu * row_bytes, s->inh_15e, row_bytes) == 0)
                s->inh_15e_ok = 1u;
            if (read_proc_mem(im_mem_fd, ptr + 0x0161u * row_bytes, s->inh_161, row_bytes) == 0)
                s->inh_161_ok = 1u;
            if (read_proc_mem(im_mem_fd, ptr + 0x0423u * row_bytes, s->inh_423, row_bytes) == 0)
                s->inh_423_ok = 1u;
        }
    }
}

static void print_active_bits(FILE *fp, const char *tag, const uint32_t words[INH_WORDS])
{
    uint32_t w, b;
    uint32_t printed = 0u;
    uint32_t total = 0u;

    fprintf(fp, " %s=", tag);
    for (w = 0u; w < INH_WORDS; w++) {
        uint32_t val = words[w];
        if (val == 0u)
            continue;
        for (b = 0u; b < 32u; b++) {
            if ((val & (1u << b)) != 0u) {
                uint32_t fid = w * 32u + b;
                total++;
                if (printed < 128u) {
                    if (printed > 0u)
                        fputc(',', fp);
                    fprintf(fp, "%04x", fid);
                    printed++;
                }
            }
        }
    }
    if (total == 0u)
        fprintf(fp, "(none)");
    else if (total > printed)
        fprintf(fp, "...(+%u)", total - printed);
}

static void print_snap(FILE *fp, uint32_t tick, const struct vaf_snap *s)
{
    uint32_t i;
    fprintf(fp, "[t=%u.%us] ctx=%u/%u 544=%u 5c4=%u 5ec=%u 674=%u 718=%02x lens_obj=%08x type=%u info=%08x proto=%04x lid=%04x\n",
            tick / 10u, tick % 10u,
            s->ctx_178, s->ctx_17c, s->ctx_544, s->ctx_5c4, s->ctx_5ec, s->ctx_674, (unsigned)s->ctx_718,
            s->lens_obj, s->lens_type, s->g_lens_info,
            (unsigned)s->info_proto, (unsigned)s->info_lid);
    fprintf(fp, "  info +4e=%02x +52=%02x +65=%02x +9a=%02x +106=%02x caps=%02x %02x nid206a=%02x %02x %02x %02x ccaps=%02x %02x\n",
            (unsigned)s->info_4e, (unsigned)s->info_52, (unsigned)s->info_65,
            (unsigned)s->info_9a, (unsigned)s->info_106,
            (unsigned)s->caps[0], (unsigned)s->caps[1],
            (unsigned)s->nid206a[0], (unsigned)s->nid206a[1],
            (unsigned)s->nid206a[2], (unsigned)s->nid206a[3],
            (unsigned)s->ccaps[0], (unsigned)s->ccaps[1]);
    fprintf(fp, "  raw=");
    for (i = 0u; i < 32u; i++)
        fprintf(fp, "%02x", (unsigned)s->raw[i]);
    fprintf(fp, " nid8..10=");
    for (i = 0u; i < 9u; i++)
        fprintf(fp, "%02x", (unsigned)s->nid_8_10[i]);
    fprintf(fp, " nid72..89=");
    for (i = 0u; i < 24u; i++)
        fprintf(fp, "%02x", (unsigned)s->nid_72_89[i]);
    fprintf(fp, "\n  cnid=");
    for (i = 0u; i < 10u; i++)
        fprintf(fp, "%02x", (unsigned)s->cnid[i]);
    fprintf(fp, " stat=");
    for (i = 0u; i < 6u; i++)
        fprintf(fp, "%02x", (unsigned)s->laea_stat[i]);
    fprintf(fp, " fppd=%02x/%02x mdiv0=%u restr=%02x inh0..8=",
            (unsigned)s->fppd1, (unsigned)s->fppd2, s->mdiv0, (unsigned)s->restr);
    for (i = 0u; i < 9u; i++)
        fprintf(fp, "%02x", (unsigned)s->af_inh_0_8[i]);
    fprintf(fp, " inh36=%02x inh8f=%02x st36=%02x st162=%02x pub=%08x/%02x\n",
            (unsigned)s->af_inh_36, (unsigned)s->af_inh_8f,
            (unsigned)s->af_st_36, (unsigned)s->af_st_162,
            s->pub_ctx, (unsigned)s->pub_162);
    fprintf(fp, "  g206f4=%08x gb0c0=%08x g0800=", s->g_638206f4, s->g_6380b0c0);
    for (i = 0u; i < 8u; i++)
        fprintf(fp, "%02x", (unsigned)s->g_640e0800[i]);
    fprintf(fp, " g0833=%02x%02x\n",
            (unsigned)s->g_640e0833[0], (unsigned)s->g_640e0833[1]);
    fprintf(fp, "  pdaf af_obj=%08x st=%02x 1a4=%08x 1a8=%02x ctx630=%u/%u g206(+14=%02x +18=%08x +20=%08x +38=%u) mon=%02x%02x%02x%02x\n",
            s->af_obj, (unsigned)s->af_state, s->af_1a4, (unsigned)s->af_1a8,
            s->ctx_630, s->ctx_634,
            (unsigned)s->g206_14, s->g206_18, s->g206_20, s->g206_38,
            (unsigned)s->mon_81fd64[0], (unsigned)s->mon_81fd64[1],
            (unsigned)s->mon_81fd64[2], (unsigned)s->mon_81fd64[3]);
    fprintf(fp, "  afcmd producer=%08x up=%04x req=%08x reqcmd=%04x global=%04x\n",
            s->af_producer_root, (unsigned)s->upstream_af_cmd,
            s->current_af_req, (unsigned)s->current_req_cmd,
            (unsigned)s->global_af_cmd);
    fprintf(fp, "  afengine mode1b0=%02x objcmd=%04x objprev=%04x drive=%02x override=%02x autoflag=%02x\n",
            (unsigned)s->af_drive_mode_1b0, (unsigned)s->af_obj_cmd_1b2,
            (unsigned)s->af_obj_prev_4a, (unsigned)s->af_engine_drive_state,
            (unsigned)s->af_engine_override_bd5,
            (unsigned)s->native_auto_override_flag);
    fprintf(fp, "  afwin dst=");
    for (i = 0u; i < 12u; i++)
        fprintf(fp, "%02x", (unsigned)s->af_window_dst[i]);
    fprintf(fp, " src=");
    for (i = 0u; i < 12u; i++)
        fprintf(fp, "%02x", (unsigned)s->af_window_src[i]);
    fputc('\n', fp);
    fprintf(fp, "  pdaf2 zpd(6e=%02x 78=%02x 7a=%02x c892=%02x c894=%02x%02x) c26d4(6c=%02x 74=%02x 7b=%02x 93=%02x 95=%02x) flg(cb=%02x b5=%02x ed=%02x) hyb=%02x/%02x/%02x%02x%02x m=%u/%u gate=%02x\n",
            (unsigned)s->zpd_848a7c, (unsigned)s->zpd_5b78, (unsigned)s->zpd_5b7a,
            (unsigned)s->zpd_c892, (unsigned)s->zpd_c894, (unsigned)s->zpd_c895,
            (unsigned)s->caps_6c, (unsigned)s->caps_74, (unsigned)s->caps_7b,
            (unsigned)s->caps_93, (unsigned)s->caps_95,
            (unsigned)s->flag_ce3fc6, (unsigned)s->flag_7c9ce2, (unsigned)s->flag_5f0c,
            (unsigned)s->hyb_7e7b44, (unsigned)s->hyb_7e7b7c,
            (unsigned)s->hyb_ec, (unsigned)s->hyb_ed, (unsigned)s->hyb_ef,
            s->af_mode_c04, s->af_mode_c08, (unsigned)s->gate_c2e40);
    fprintf(fp, "  movieaf kill15=%02x en27=%02x m29=%02x m91=%02x ran=%02x br3=%02x ff=%02x cfg11=%02x cfg1a=%02x cf7=%02x st4e=%02x inh73=%02x abe=%02x\n",
            (unsigned)s->mov_kill_15, (unsigned)s->mov_en_27, (unsigned)s->mov_29,
            (unsigned)s->mov_mode_91, (unsigned)s->lc_ran_e2b, (unsigned)s->lc_br_3,
            (unsigned)s->lc_ff, (unsigned)s->cfg_11, (unsigned)s->cfg_1a,
            (unsigned)s->cf7fa4_2ca, (unsigned)s->st_4e, (unsigned)s->inh_73,
            (unsigned)s->flg_abe);
    fprintf(fp, "  movieaf2 af37=%02x af58=%08x af16a=%02x af1bc=%02x spd5c=%08x out=%08x/%08x/%02x lcspd=%04x/%04x lcf=%02x%02x%02x%02x%02x%02x%02x\n",
            (unsigned)s->af_37, s->af_58, (unsigned)s->af_16a, (unsigned)s->af_1bc,
            s->mov_spd_5c, s->mov_out_delta, s->mov_out_spd, (unsigned)s->mov_out_dir,
            (unsigned)s->lc_spd_br1, (unsigned)s->lc_spd_br2,
            (unsigned)s->lc_flags[0], (unsigned)s->lc_flags[1],
            (unsigned)s->lc_flags[2], (unsigned)s->lc_flags[3],
            (unsigned)s->lc_flags[4], (unsigned)s->lc_flags[5],
            (unsigned)s->lc_flags[6]);
    fprintf(fp, "  im pid=%d mwf=%08x inh_tbl=%08x",
            s->im_pid, s->mwf_base, s->inh_tbl_ptr);
    if (s->inh_row0_ok)
        print_active_bits(fp, "r0", s->inh_row0);
    if (s->inh_15d_ok)
        print_active_bits(fp, "f15d", s->inh_15d);
    if (s->inh_15e_ok)
        print_active_bits(fp, "f15e", s->inh_15e);
    if (s->inh_161_ok)
        print_active_bits(fp, "f161", s->inh_161);
    if (s->inh_423_ok)
        print_active_bits(fp, "f423", s->inh_423);
    fputc('\n', fp);
    fflush(fp);
}

static void daemonize(void)
{
    pid_t pid;
    int fd;

    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    pid = fork();
    if (pid < 0)
        _exit(1);
    if (pid > 0)
        _exit(0);

    (void)setsid();

    pid = fork();
    if (pid < 0)
        _exit(1);
    if (pid > 0)
        _exit(0);

    fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        (void)dup2(fd, 0);
        (void)dup2(fd, 1);
        (void)dup2(fd, 2);
        if (fd > 2)
            close(fd);
    }
}

static int map_rtos_dram(uint32_t pa_base, int *out_fd, void **out_map, char *errbuf, size_t errlen)
{
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    void *mapped;

    if (fd < 0) {
        snprintf(errbuf, errlen, "open(/dev/mem) failed: %s", strerror(errno));
        return -1;
    }
    mapped = mmap(NULL, RTOS_VA_SIZE, PROT_READ, MAP_SHARED, fd, (off_t)pa_base);
    if (mapped == MAP_FAILED) {
        snprintf(errbuf, errlen, "mmap(/dev/mem, pa=%08x, sz=%08x) failed: %s",
                 pa_base, RTOS_VA_SIZE, strerror(errno));
        close(fd);
        return -1;
    }
    *out_fd = fd;
    *out_map = mapped;
    g_map = (const volatile uint8_t *)mapped;
    return 0;
}

int main(int argc, char **argv)
{
    uint32_t pa_base = DEFAULT_PA_BASE;
    int mode_daemon = 0;
    int mode_once = 0;
    int mode_sleep_test = 0;
    int mode_find = 0;
    uint32_t find_value = 0u;
    int mode_dump = 0;
    uint32_t dump_addr = 0u;
    uint32_t dump_words = 0u;
    int i, fd = -1;
    void *mapped = MAP_FAILED;
    char errbuf[160];
    struct vaf_snap cur, prev;
    FILE *fp;
    uint32_t tick;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--daemon") == 0) {
            mode_daemon = 1;
        } else if (strcmp(argv[i], "--once") == 0) {
            mode_once = 1;
        } else if (strcmp(argv[i], "--sleep-test") == 0) {
            mode_sleep_test = 1;
        } else if (strcmp(argv[i], "--find32") == 0 && i + 1 < argc) {
            find_value = (uint32_t)strtoul(argv[++i], NULL, 0);
            mode_find = 1;
        } else if (strcmp(argv[i], "--dump32") == 0 && i + 2 < argc) {
            dump_addr = (uint32_t)strtoul(argv[++i], NULL, 0);
            dump_words = (uint32_t)strtoul(argv[++i], NULL, 0);
            mode_dump = 1;
        } else if (strcmp(argv[i], "--pa-base") == 0 && i + 1 < argc) {
            pa_base = (uint32_t)strtoul(argv[++i], NULL, 0);
        } else {
            fprintf(stderr, "usage: %s (--once | --daemon | --sleep-test) [--pa-base HEX]\n", argv[0]);
            return 2;
        }
    }
    if (!mode_once && !mode_daemon && !mode_sleep_test && !mode_find && !mode_dump) {
        fprintf(stderr, "usage: %s (--once | --daemon | --sleep-test) [--pa-base HEX]\n", argv[0]);
        return 2;
    }

    if (mode_sleep_test) {
        sys_msleep(100u);
        sys_msleep(100u);
        sys_msleep(100u);
        printf("SLEEP_OK\n");
        fflush(stdout);
        return 0;
    }

    if (mode_find) {
        uint32_t off;
        uint32_t matches = 0u;
        if (map_rtos_dram(pa_base, &fd, &mapped, errbuf, sizeof(errbuf)) != 0) {
            fprintf(stderr, "%s\n", errbuf);
            return 1;
        }
        for (off = 0u; off <= RTOS_VA_SIZE - 4u; off += 4u) {
            uint32_t val = *(const volatile uint32_t *)(g_map + off);
            if (val == find_value || val == (find_value | 1u)) {
                printf("%08x %08x\n", RTOS_VA_BASE + off, val);
                matches++;
            }
        }
        printf("matches=%u value=%08x\n", matches, find_value);
        munmap(mapped, RTOS_VA_SIZE);
        close(fd);
        return 0;
    }

    if (mode_dump) {
        uint32_t i;
        if (map_rtos_dram(pa_base, &fd, &mapped, errbuf, sizeof(errbuf)) != 0) {
            fprintf(stderr, "%s\n", errbuf);
            return 1;
        }
        for (i = 0u; i < dump_words; i++) {
            uint32_t va = dump_addr + i * 4u;
            if (i == 0u || (i % 4u) == 0u)
                printf("%08x:", va);
            printf(" %08x", rd32(va));
            if ((i % 4u) == 3u || i + 1u == dump_words)
                printf("\n");
        }
        munmap(mapped, RTOS_VA_SIZE);
        close(fd);
        return 0;
    }

    if (mode_once) {
        int im_pid = -1;
        uint32_t mwf_base = 0u;
        int im_mem_fd = -1;
        char mem_path[64];

        if (map_rtos_dram(pa_base, &fd, &mapped, errbuf, sizeof(errbuf)) != 0) {
            fprintf(stderr, "%s\n", errbuf);
            return 1;
        }
        if (find_im_elf_mwf(&im_pid, &mwf_base) == 0 && im_pid > 0) {
            snprintf(mem_path, sizeof(mem_path), "/proc/%d/mem", im_pid);
            im_mem_fd = open(mem_path, O_RDONLY);
        }
        capture_snap(&cur, im_mem_fd, im_pid, mwf_base);
        print_snap(stdout, 0u, &cur);
        if (im_mem_fd >= 0)
            close(im_mem_fd);
        munmap(mapped, RTOS_VA_SIZE);
        close(fd);
        return 0;
    }

    /* Fork/daemonize BEFORE opening or mapping /dev/mem so VM_IO|VM_PFNMAP is never duplicated across fork(). */
    daemonize();
    unlink(STOP_PATH);

    fp = fopen(PID_PATH, "w");
    if (fp) {
        fprintf(fp, "%d\n", (int)getpid());
        fclose(fp);
    }

    fp = fopen(LOG_PATH, "w");
    if (!fp) {
        unlink(PID_PATH);
        return 1;
    }

    if (map_rtos_dram(pa_base, &fd, &mapped, errbuf, sizeof(errbuf)) != 0) {
        fprintf(fp, "# %s\n", errbuf);
        fclose(fp);
        unlink(PID_PATH);
        return 1;
    }

    {
        int im_pid = -1;
        uint32_t mwf_base = 0u;
        int im_mem_fd = -1;
        char mem_path[64];

        if (find_im_elf_mwf(&im_pid, &mwf_base) == 0 && im_pid > 0) {
            snprintf(mem_path, sizeof(mem_path), "/proc/%d/mem", im_pid);
            im_mem_fd = open(mem_path, O_RDONLY);
        }

        fprintf(fp, "# vaf_watch started pa_base=%08x pid=%d im_pid=%d mwf=%08x mem_fd=%d\n",
                pa_base, (int)getpid(), im_pid, mwf_base, im_mem_fd);
        capture_snap(&cur, im_mem_fd, im_pid, mwf_base);
        print_snap(fp, 0u, &cur);
        prev = cur;

        for (tick = 1u; tick <= MAX_TICKS; tick++) {
            sys_msleep(100u);
            if (access(STOP_PATH, F_OK) == 0) {
                fprintf(fp, "# stopped by flag at tick=%u\n", tick);
                break;
            }
            capture_snap(&cur, im_mem_fd, im_pid, mwf_base);
            if (memcmp(&cur, &prev, sizeof(cur)) != 0 || (cur.ctx_178 == 3u && (tick % 50u) == 0u)) {
                if (ftell(fp) >= LOG_MAX_BYTES) {
                    fprintf(fp, "# log size cap reached at tick=%u\n", tick);
                    break;
                }
                print_snap(fp, tick, &cur);
                prev = cur;
            }
        }

        if (im_mem_fd >= 0)
            close(im_mem_fd);
    }

    fclose(fp);
    unlink(PID_PATH);
    munmap(mapped, RTOS_VA_SIZE);
    close(fd);
    return 0;
}
