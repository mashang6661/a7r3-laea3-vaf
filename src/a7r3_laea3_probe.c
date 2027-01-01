/* Standalone read-only diagnostic probe for Sony ILCE-7RM3 v3.10 + LA-EA3.
 *
 * Dumps live lens_obj, g_lens_info, raw lens info buffer (0x64726e8e),
 * NID_LENS_INFORMATION (0x64655b9b), FPPD flags, Mount_DividedInfo, cam_ctx,
 * and pre-flight verification of all 21 LA-EA3 Video AF patch sites.
 * Zero writes to RAM or Flash.
 */
#include <stdint.h>
#include "a7r3_laea3_patches.h"

extern int printk(const char *fmt, ...);

#define VA_G_LENS_OBJ_SLOT    0x647282c8u
#define VA_G_LENS_INFO_SLOT   0x6472e364u
#define VA_RAW_LENS_INFO      0x64726e8eu
#define VA_NID_LENS_INFO      0x64655b9bu
#define VA_FPPD_FLAG_1        0x64655b70u
#define VA_FPPD_FLAG_2        0x64655b6fu
#define VA_MOUNT_DIVIDED      0x6430fe7cu
#define VA_CAM_CTX            0x645f7ff0u
#define VA_RESTR_BYTE         0x64659490u
#define VA_DEBUG_OVR_SLOT     0x647295c4u
#define VA_CAPS_4D49E         0x64655b91u
#define VA_LAEA_STATUS_BUF    0x64659af3u
#define VA_AF_INHIBIT_STRUCT  0x64625c9eu
#define VA_AF_STATE_OBJ       0x64213148u
#define VA_NID_PUB_OBJ        0x643538e8u
#define VA_CACHED_CAPS_4D49E  0x6466c1ccu
#define VA_CACHED_NID_LENS    0x6466c246u

static int valid_ram_ptr(uint32_t addr)
{
    return (addr >= 0x60000000u && addr < 0x68000000u && (addr & 3u) == 0u);
}

static void dump_telemetry(void)
{
    uint32_t obj_addr = *(const volatile uint32_t *)(uintptr_t)VA_G_LENS_OBJ_SLOT;
    uint32_t info_addr = *(const volatile uint32_t *)(uintptr_t)VA_G_LENS_INFO_SLOT;
    const volatile unsigned char *raw = (const volatile unsigned char *)(uintptr_t)VA_RAW_LENS_INFO;
    const volatile unsigned char *nid = (const volatile unsigned char *)(uintptr_t)VA_NID_LENS_INFO;
    const volatile unsigned char *fppd1 = (const volatile unsigned char *)(uintptr_t)VA_FPPD_FLAG_1;
    const volatile unsigned char *fppd2 = (const volatile unsigned char *)(uintptr_t)VA_FPPD_FLAG_2;
    const volatile uint32_t *mdiv = (const volatile uint32_t *)(uintptr_t)VA_MOUNT_DIVIDED;
    const volatile unsigned char *ctx = (const volatile unsigned char *)(uintptr_t)VA_CAM_CTX;
    uint32_t lens_type = 0xffffffffu;

    if (valid_ram_ptr(obj_addr))
        lens_type = *(const volatile uint32_t *)(uintptr_t)(obj_addr + 0x10u);

    printk("a7r3_laea3_probe: lens_obj=%08x lens_type=%u g_lens_info=%08x\n",
           obj_addr, lens_type, info_addr);

    if (valid_ram_ptr(info_addr)) {
        const volatile unsigned char *info = (const volatile unsigned char *)(uintptr_t)info_addr;
        uint32_t proto = (uint32_t)info[0x24] | ((uint32_t)info[0x25] << 8);
        uint32_t lid = (uint32_t)info[0x2b] | ((uint32_t)info[0x2c] << 8);
        printk("a7r3_laea3_probe: info proto=%04x lid=%04x +4e=%02x +52=%02x +65=%02x +9a=%02x +106=%02x\n",
               proto, lid,
               (unsigned)info[0x4e], (unsigned)info[0x52], (unsigned)info[0x65],
               (unsigned)info[0x9a], (unsigned)info[0x106]);
    } else {
        printk("a7r3_laea3_probe: info pointer invalid/NULL\n");
    }

    printk("a7r3_laea3_probe: raw[0..4]=%02x %02x %02x %02x %02x raw[1c..1f]=%02x %02x %02x %02x\n",
           (unsigned)raw[0], (unsigned)raw[1], (unsigned)raw[2],
           (unsigned)raw[3], (unsigned)raw[4],
           (unsigned)raw[0x1c], (unsigned)raw[0x1d], (unsigned)raw[0x1e], (unsigned)raw[0x1f]);

    printk("a7r3_laea3_probe: raw[5..10]=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
           (unsigned)raw[0x05], (unsigned)raw[0x06], (unsigned)raw[0x07],
           (unsigned)raw[0x08], (unsigned)raw[0x09], (unsigned)raw[0x0a],
           (unsigned)raw[0x0b], (unsigned)raw[0x0c], (unsigned)raw[0x0d],
           (unsigned)raw[0x0e], (unsigned)raw[0x0f], (unsigned)raw[0x10]);

    printk("a7r3_laea3_probe: raw[11..1b]=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
           (unsigned)raw[0x11], (unsigned)raw[0x12], (unsigned)raw[0x13],
           (unsigned)raw[0x14], (unsigned)raw[0x15], (unsigned)raw[0x16],
           (unsigned)raw[0x17], (unsigned)raw[0x18], (unsigned)raw[0x19],
           (unsigned)raw[0x1a], (unsigned)raw[0x1b]);

    printk("a7r3_laea3_probe: nid +8=%02x +9=%02x +a=%02x +b=%02x +c=%02x +72=%02x +76=%02x +78=%02x +79=%02x +86=%02x\n",
           (unsigned)nid[0x08], (unsigned)nid[0x09], (unsigned)nid[0x0a],
           (unsigned)nid[0x0b], (unsigned)nid[0x0c],
           (unsigned)nid[0x72], (unsigned)nid[0x76], (unsigned)nid[0x78],
           (unsigned)nid[0x79], (unsigned)nid[0x86]);

    printk("a7r3_laea3_probe: nid +d..10=%02x %02x %02x %02x +73..77=%02x %02x %02x %02x %02x\n",
           (unsigned)nid[0x0d], (unsigned)nid[0x0e], (unsigned)nid[0x0f], (unsigned)nid[0x10],
           (unsigned)nid[0x73], (unsigned)nid[0x74], (unsigned)nid[0x75],
           (unsigned)nid[0x76], (unsigned)nid[0x77]);

    printk("a7r3_laea3_probe: nid +7a..85=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x +87..89=%02x %02x %02x\n",
           (unsigned)nid[0x7a], (unsigned)nid[0x7b], (unsigned)nid[0x7c],
           (unsigned)nid[0x7d], (unsigned)nid[0x7e], (unsigned)nid[0x7f],
           (unsigned)nid[0x80], (unsigned)nid[0x81], (unsigned)nid[0x82],
           (unsigned)nid[0x83], (unsigned)nid[0x84], (unsigned)nid[0x85],
           (unsigned)nid[0x87], (unsigned)nid[0x88], (unsigned)nid[0x89]);

    {
        unsigned restr = (unsigned)*(const volatile unsigned char *)(uintptr_t)VA_RESTR_BYTE;
        uint32_t ovr_ptr = *(const volatile uint32_t *)(uintptr_t)VA_DEBUG_OVR_SLOT;
        unsigned ovr_86 = valid_ram_ptr(ovr_ptr)
            ? (unsigned)*(const volatile unsigned char *)(uintptr_t)(ovr_ptr + 0x86u)
            : 0xffu;
        const volatile unsigned char *caps = (const volatile unsigned char *)(uintptr_t)VA_CAPS_4D49E;
        const volatile unsigned char *stat = (const volatile unsigned char *)(uintptr_t)VA_LAEA_STATUS_BUF;

        printk("a7r3_laea3_probe: restr(64659490)=%02x ovr_ptr=%08x ovr[86]=%02x\n",
               restr, ovr_ptr, ovr_86);
        printk("a7r3_laea3_probe: caps4d49e +8=%02x +9=%02x laea_stat[0..5]=%02x %02x %02x %02x %02x %02x\n",
               (unsigned)caps[8], (unsigned)caps[9],
               (unsigned)stat[0], (unsigned)stat[1], (unsigned)stat[2],
               (unsigned)stat[3], (unsigned)stat[4], (unsigned)stat[5]);
    }

    printk("a7r3_laea3_probe: fppd1=%02x fppd2=%02x mdiv0=%u\n",
           (unsigned)*fppd1, (unsigned)*fppd2, mdiv[0]);

    printk("a7r3_laea3_probe: ctx +178=%u +17c=%u +544=%u +5c4=%u +5ec=%u +674=%u +718=%02x\n",
           *(const volatile uint32_t *)(uintptr_t)(VA_CAM_CTX + 0x178u),
           *(const volatile uint32_t *)(uintptr_t)(VA_CAM_CTX + 0x17cu),
           *(const volatile uint32_t *)(uintptr_t)(VA_CAM_CTX + 0x544u),
           *(const volatile uint32_t *)(uintptr_t)(VA_CAM_CTX + 0x5c4u),
           *(const volatile uint32_t *)(uintptr_t)(VA_CAM_CTX + 0x5ecu),
           *(const volatile uint32_t *)(uintptr_t)(VA_CAM_CTX + 0x674u),
           (unsigned)ctx[0x718u]);

    {
        const volatile unsigned char *af_inh = (const volatile unsigned char *)(uintptr_t)VA_AF_INHIBIT_STRUCT;
        const volatile unsigned char *af_st = (const volatile unsigned char *)(uintptr_t)VA_AF_STATE_OBJ;
        uint32_t pub_ctx = *(const volatile uint32_t *)(uintptr_t)(VA_NID_PUB_OBJ + 0x2cu);
        unsigned pub_162 = valid_ram_ptr(pub_ctx)
            ? (unsigned)*(const volatile unsigned char *)(uintptr_t)(pub_ctx + 0x162u)
            : 0xffu;
        const volatile unsigned char *ccaps = (const volatile unsigned char *)(uintptr_t)VA_CACHED_CAPS_4D49E;
        const volatile unsigned char *cnid = (const volatile unsigned char *)(uintptr_t)VA_CACHED_NID_LENS;

        printk("a7r3_laea3_probe: af_inh[36]=%02x [8f]=%02x af_st[36]=%02x [162]=%02x pub_ctx=%08x pub[162]=%02x\n",
               (unsigned)af_inh[0x36u], (unsigned)af_inh[0x8fu],
               (unsigned)af_st[0x36u], (unsigned)af_st[0x162u],
               pub_ctx, pub_162);
        printk("a7r3_laea3_probe: cached caps +8=%02x +9=%02x nid +8=%02x +9=%02x +a=%02x +b=%02x +c=%02x +72=%02x +78=%02x +85=%02x\n",
               (unsigned)ccaps[8], (unsigned)ccaps[9],
               (unsigned)cnid[0x08], (unsigned)cnid[0x09], (unsigned)cnid[0x0a],
               (unsigned)cnid[0x0b], (unsigned)cnid[0x0c],
               (unsigned)cnid[0x72], (unsigned)cnid[0x78], (unsigned)cnid[0x85]);
    }
}

static void verify_sites(void)
{
    uint32_t i;
    uint32_t n_stock = 0u;
    uint32_t n_patched = 0u;
    uint32_t n_mismatch = 0u;

    for (i = 0u; i < A7R3_LAEA3_TOTAL_COUNT; i++) {
        const unsigned char *live = (const unsigned char *)(uintptr_t)g_laea3_patches[i].va;
        if (a7r3_mem_eq(live, g_laea3_patches[i].orig, g_laea3_patches[i].len)) {
            n_stock++;
        } else if (a7r3_mem_eq(live, g_laea3_patches[i].repl, g_laea3_patches[i].len)) {
            n_patched++;
        } else {
            n_mismatch++;
            printk("a7r3_laea3_probe: MISMATCH #%u @ %08x (%02x %02x %02x %02x)\n",
                   i, g_laea3_patches[i].va,
                   (unsigned)live[0], (unsigned)live[1],
                   (unsigned)live[2], (unsigned)live[3]);
        }
    }
    printk("a7r3_laea3_probe: sites stock=%u/%u patched=%u/%u mismatch=%u\n",
           n_stock, A7R3_LAEA3_TOTAL_COUNT,
           n_patched, A7R3_LAEA3_TOTAL_COUNT,
           n_mismatch);
}

int init_module(void)
{
    dump_telemetry();
    verify_sites();
    return 0;
}

void cleanup_module(void)
{
    printk("a7r3_laea3_probe: unloaded (read-only)\n");
}
