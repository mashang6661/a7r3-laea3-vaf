/* Pure-RAM LA-EA3 + SSM/SAM Video AF patch table and cache helpers
 * for Sony ILCE-7RM3 (A7R3) firmware v3.10 (av-cam.bin VA base 0x635c6000).
 *
 * Clean-room implementation based on static analysis of ILCE-7RM3 v3.10
 * av-cam.bin / libObj.so cross-referenced with:
 *   - Kevin2651486613/a7r3-ram-extension-menu (Pure-RAM kmod ABI & cache sync)
 *   - weiziqian/E-mount-protocol-RE (lens_types, msg 0x07, msg 0x08)
 *   - Aestate/A7R5-Toolbox (docs/research/a-mount.md: dual EXC gates)
 *   - Liwenru88/a7r5-rea & Hearts-Ace/sony-a7r5-custom-firmware
 *
 * All patches are pure in-place Thumb-2 edits (zero trampolines into module
 * memory), so rmmod restores stock bytes safely without leaving dangling PCs.
 */
#ifndef A7R3_LAEA3_PATCHES_H
#define A7R3_LAEA3_PATCHES_H

#include <stdint.h>

#define A7R3_LAEA3_LAYER1  1u
#define A7R3_LAEA3_LAYER2  2u

#define A7R3_LAEA3_L1_COUNT     8u
#define A7R3_LAEA3_TOTAL_COUNT  31u

struct a7r3_patch_rec {
    uint32_t va;
    uint32_t len;
    uint8_t  layer;
    unsigned char orig[32];
    unsigned char repl[32];
};

static const struct a7r3_patch_rec g_laea3_patches[A7R3_LAEA3_TOTAL_COUNT] = {
    /* ===== Layer 1: NID_LENS_INFORMATION capability publication (8 sites, 32 B) ===== */
    /* 0: build_raw_lens_info (0x63892b7a, 10 B)
     * Entered ONLY when get_lens_type()==5, g_lens_info!=NULL, proto_ver>=0x108,
     * and (g_lens_info[0x4e] & 0x0f) != 0 (SSM/SAM motor lenses only).
     *   r4[0]=1 (AMOUNT) is already written at 0x63892b42..0x63892b44 so
     *   "AF系统" menu stays enabled and Still PDAF works (avoids libObj ExcBig
     *   0xb0cf14 forcing 0x9ae4 to INVALID -> CAPCON 0x4107=1 -> ctx+0x674=1).
     *   repl: movs r3,#0; strb r3,[r4,#1]; strb r3,[r4,#3]; strb r3,[r4,#0x1b]; b 0x63892c04
     *   sets r4[1]=0 (AF_C_SUPPORT), r4[3]=0 (CONTRAST_AF_SUPPORT),
     *   r4[0x1b]=0 (nid[+0x85]=0, clearing 4K/100p-120p/S&Q Movie AF blocks),
     *   and jumps to 0x63892c04 (r4[4]=0 -> PHASE_SHIFT_NA/FPPD -> r4[0x1c]=3). */
    { 0x63892b7au, 10u, A7R3_LAEA3_LAYER1,
      { 0x11, 0xf0, 0x01, 0x0f, 0x0a, 0xd0, 0x01, 0xf0, 0x40, 0x02, 0, 0 },
      { 0x00, 0x23, 0x63, 0x70, 0xe3, 0x70, 0xe3, 0x76, 0x3f, 0xe0, 0, 0 } },
    /* 1: build_raw_lens_info r4[2] AF_AreaCenterOnly (0x63892c1a, 2 B)
     *   movs r3,#0 -> movs r3,#1 (VALUEID_LENS_AF_AREA_NORMAL) */
    { 0x63892c1au, 2u, A7R3_LAEA3_LAYER1,
      { 0x00, 0x23, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x01, 0x23, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 2: build_NID_LENS_INFO NID[+0x09] AF_C downgrade guard (0x6384cf16, 2 B)
     *   cmp r0,#5 -> cmp r0,#0xff (skip downgrade when fppd==0) */
    { 0x6384cf16u, 2u, A7R3_LAEA3_LAYER1,
      { 0x05, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0xff, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 3: build_NID_LENS_INFO NID[+0x78] FPPD flag clear guard (0x6384cfc8, 2 B)
     *   cmp r0,#5 -> cmp r0,#0xff */
    { 0x6384cfc8u, 2u, A7R3_LAEA3_LAYER1,
      { 0x05, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0xff, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 4: build_NID_LENS_AF_POSSIBLE (0x63891f22, 6 B, lens_type==5 branch only)
     *   ldrb r3,[r0,#3]; ubfx r3,r3,#6,#1 -> movs r3,#0; nop; nop
     *   forces CAPS_4D49E+9 (uc_AF_Impossible) = 0 (POSSIBLE), leaving 0x63891f1a
     *   (AFMF_SW) intact so the physical AF/MF switch on the lens still works. */
    { 0x63891f22u, 6u, A7R3_LAEA3_LAYER1,
      { 0xc3, 0x78, 0xc3, 0xf3, 0x80, 0x13, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x23, 0x00, 0xbf, 0x00, 0xbf, 0, 0, 0, 0, 0, 0 } },
    /* 5: is_mount_adapter_fppd_enabled (0x637d684c, 4 B)
     *   Entered only after 0x63ce0464 (LA-EA3/1 check) and 0x63cde340
     *   (FPPD-compatible lens ID check).
     *   ldr.w r0,[r3,#0x674] -> movs r0,#0; nop
     *   guarantees return 1 (FPPD/PDAF enabled across all 25 callers in Still
     *   and Movie modes even if cam_ctx+0x674 becomes 1). */
    { 0x637d684cu, 4u, A7R3_LAEA3_LAYER1,
      { 0xd3, 0xf8, 0x74, 0x06, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 6: CAPS_4D49E publisher override guard (0x63bba400, 4 B)
     *   In NID 0x2059 (CAPS_4D49E) publisher 0x63bba3ec, after 0x6384d490()
     *   returns CAPS_4D49E[+9]=0, [[0x643538e8+0x2c]+0x162]==1 overwrites
     *   CAPS_4D49E[+9] (uc_AF_Impossible) = 1, bypassing #4 and triggering
     *   libObj ExcBig 0xc03c==0x20b2 ("Invalid with this lens").
     *   it eq; strb r3,[r0,#0x9] -> nop; nop */
    { 0x63bba400u, 4u, A7R3_LAEA3_LAYER1,
      { 0x08, 0xbf, 0x43, 0x72, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 7: build_raw_lens_info raw[7] (nid[+0x0f]) DMF_NONE guard (0x63892c94, 2 B)
     *   Reached ONLY inside the lens_type >= 3 (A-mount adapter) section of
     *   build_raw_lens_info (0x63892b38: cmp r0,#2; ble 0x63892e7a excludes
     *   E-mount lenses). Because 0x63891c14() returns (g_lens_info[0x9a] & 1)==0
     *   on older SSM lenses (e.g. Zeiss 24-70/2.8 SSM), 0x63892c78: cbz r0, 0x63892c94
     *   jumps directly here.
     *   movs r3,#1 -> movs r3,#0 so 0x63892c96: strb r3,[r4,#7] writes raw[7]=0
     *   -> nid[+0x0f]=0 -> libObj 0xc03a=0x20ae (DMF_SUPPORT) instead of 0x20af
     *   (DMF_NONE), clearing Movie-only ExcBase 0x00ab050a InhFactor 0x0b1b. */
    { 0x63892c94u, 2u, A7R3_LAEA3_LAYER1,
      { 0x01, 0x23, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x23, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },

    /* ===== Layer 2: RTOS LiroSeq / AfCtrl / SRP Movie AF gates (15 sites, 48 B) ===== */
    /* 8: AF inhibit builder LA-EA r11=17 gate (0x637d2190, 4 B)
     *   Skips the LA-EA-only r11=17 (0x11) inhibit block (cbz r0, 0x637d21b6
     *   always taken), removing both [0x64625c9e+0x36]=0x11 and the Movie-mode
     *   [0x64213148+0x162]=1 upstream trigger (0x637d49bc excludes bit 3).
     *   bl 0x63ce0464 -> movs r0,#0; nop */
    { 0x637d2190u, 4u, A7R3_LAEA3_LAYER2,
      { 0x0e, 0xf1, 0x68, 0xf1, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 9: AF inhibit builder r11=41 gate (0x637d20b8, 4 B)
     *   Because #5 forces 0x637d6828() to return 1, 0x637d20be would jump to
     *   0x637d2410 and set r11=41 (0x29). Returning 0 previously fell through to
     *   0x637d20c2: bl 0x638206f4(), which returns 0 in Movie mode (g206f4==0)
     *   and also jumps to 0x637d2410 (r11=41). Branching directly to 0x637d20cc
     *   skips both checks cleanly, matching Still-mode flow.
     *   bl 0x637d6828 -> b 0x637d20cc; nop */
    { 0x637d20b8u, 4u, A7R3_LAEA3_LAYER2,
      { 0x04, 0xf0, 0xb6, 0xfb, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x08, 0xe0, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 10: SET_AF_MODE CAPCON 0x8306 notify gate (0x63bc53d8, 2 B)
     *   cbnz r0, 0x63bc53fe -> nop */
    { 0x63bc53d8u, 2u, A7R3_LAEA3_LAYER2,
      { 0x88, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 11: LiroSeq Movie (+0x178==3) AF-C commit gate (0x63bc623c, 2 B)
     *   cbnz r0, 0x63bc6254 -> nop */
    { 0x63bc623cu, 2u, A7R3_LAEA3_LAYER2,
      { 0x50, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 12: LiroSeq mode-2 gate (0x63bb55da, 2 B)
     *   cbnz r0, 0x63bb55ea -> nop */
    { 0x63bb55dau, 2u, A7R3_LAEA3_LAYER2,
      { 0x30, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 13: LiroSeq AF dispatch (0x63dae8e2, 4 B)
     *   bne.w 0x63daea1e -> nop; nop (enter native E-mount AF-C branch) */
    { 0x63dae8e2u, 4u, A7R3_LAEA3_LAYER2,
      { 0x40, 0xf0, 0x9c, 0x80, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 14: LiroSeq AF eval 1a (0x63db35ee, 4 B)
     *   bl 0x638922c0 -> movs r0,#0; nop */
    { 0x63db35eeu, 4u, A7R3_LAEA3_LAYER2,
      { 0xde, 0xf6, 0x67, 0xf6, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 15: LiroSeq AF eval 1b (0x63db3604, 4 B)
     *   bl 0x638922c0 -> movs r0,#0; nop */
    { 0x63db3604u, 4u, A7R3_LAEA3_LAYER2,
      { 0xde, 0xf6, 0x5c, 0xf6, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 16: LiroSeq AF eval 2a (0x63db47ac, 4 B)
     *   bl 0x638922c0 -> movs r0,#0; nop */
    { 0x63db47acu, 4u, A7R3_LAEA3_LAYER2,
      { 0xdd, 0xf6, 0x88, 0xf5, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 17: LiroSeq AF eval 2b (0x63db4824, 4 B)
     *   bl 0x638922c0 -> movs r0,#0; nop */
    { 0x63db4824u, 4u, A7R3_LAEA3_LAYER2,
      { 0xdd, 0xf6, 0x4c, 0xf5, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 18: AfCtrl mode-2 isNotLAEA (0x63da7c70, 6 B)
     *   subs r0,#5; it ne; movne r0,#1 -> movs r0,#1; nop; nop */
    { 0x63da7c70u, 6u, A7R3_LAEA3_LAYER2,
      { 0x05, 0x38, 0x18, 0xbf, 0x01, 0x20, 0, 0, 0, 0, 0, 0 },
      { 0x01, 0x20, 0x00, 0xbf, 0x00, 0xbf, 0, 0, 0, 0, 0, 0 } },
    /* 19: SRP ZPD PDAF gate 1 (0x63ba7716, 2 B)
     *   cmp r0,#5 -> cmp r0,#0xff */
    { 0x63ba7716u, 2u, A7R3_LAEA3_LAYER2,
      { 0x05, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0xff, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 20: SRP ZPD PDAF gate 2 (0x63b8350a, 2 B)
     *   cmp r0,#5 -> cmp r0,#0xff */
    { 0x63b8350au, 2u, A7R3_LAEA3_LAYER2,
      { 0x05, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0xff, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 21: AF state 2/4 movie Phase-AF entry gate (0x6381c5fa, 2 B)
     *   This is the narrow gate validated in v5e: Movie AF-C with S1 enters
     *   g206f4=2 and the native State 5 handler, while autonomous AF request
     *   generation and focus-frame UI remain disabled.  cbz r0 -> nop. */
    { 0x6381c5fau, 2u, A7R3_LAEA3_LAYER2,
      { 0xb8, 0xb1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 22: extend FPPD-enable result to cover 0x637d6828's early lens check
     *   (0x637d6844, 2 B).  Patch #5 forces the final cam_ctx+0x674 result to
     *   1, but only if execution first passes 0x637d6840 -> 0x63cde340().
     *   Runtime progression showed the video LensCat=3 path was still absent;
     *   with the wide diagnostic eligibility bypasses removed, neutralize this
     *   earlier cbnz so every already-established LA-EA lens reaches #5.
     *   cbnz r0, 0x637d685a -> nop */
    { 0x637d6844u, 2u, A7R3_LAEA3_LAYER2,
      { 0x48, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 23: v6a - bypass 0x637e9800() inhibit force-set in per-frame AF cmd
     *   dispatcher (0x637e432e, 2 B).  When 0x637e9800() returns 1 (LA-EA3),
     *   bne #0x637e43d8 forces [0x642140ec+0x15]=1 every frame, killing all
     *   LC_MovieAF motor output at 0x637ea358.  Bypassing lets Movie 0x0207/0x0209
     *   clear it to 0 while keeping Still LV & power-off 0x021f/0x0283 natively 1.
     *   r0 is dead after this branch.  bne #0x637e43d8 -> nop */
    { 0x637e432eu, 2u, A7R3_LAEA3_LAYER2,
      { 0x53, 0xd1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x34, 0xe0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 27: v6e_safe - keep kill15=1 for 0x0283 and every non-0x0207/0x0209 cmd */
    { 0x637e43a6u, 2u, A7R3_LAEA3_LAYER2,
      { 0x08, 0xd1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x17, 0xd1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 24: v6a - bypass 0x637e9800() gate inside LC_MovieAF Branch 1
     *   (0x637f78b8, 2 B).  r0 is dead afterward.  cbnz r0, #0x637f78e0 -> nop */
    { 0x637f78b8u, 2u, A7R3_LAEA3_LAYER2,
      { 0x90, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 25: v6a - bypass 0x637e9800() gate inside LC_MovieAF Branch 2 (Hybrid
     *   PDAF Movie AF, 0x637f90c4, 2 B).  r0 is dead afterward.
     *   cbnz r0, #0x637f90e6 -> nop */
    { 0x637f90c4u, 2u, A7R3_LAEA3_LAYER2,
      { 0x78, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 26: v6a - force 0x637e9800() result to 0 inside 0x637ce9a8 (0x637ce9ce, 4 B).
     *   Reached only when [0x64213ab8+0x91]!=0 (Movie mode).  Must replace the call
     *   with movs r0,#0; nop (not just nop the branch) so the following
     *   0x637ce9d4: adds r0,#2 computes 2 (not 3) for 0x637d7bfc(2). */
    { 0x637ce9ceu, 4u, A7R3_LAEA3_LAYER2,
      { 0x1a, 0xf0, 0x17, 0xff, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0x20, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 28: v6f_ssm_nocancel - stop 0x638566bc SSM branch from canceling
     *   prev drive every frame (0x6385672a: bl #0x63855be4 -> nop; nop).
     *   Lets native SSM FSM 0x6385623c gate msg 0x1D via 0x63855ce8(). */
    { 0x6385672au, 4u, A7R3_LAEA3_LAYER2,
      { 0xff, 0xf7, 0x5b, 0xfa, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 29: v6g_ssm_fast - skip 0x64655e34==0 -> msg 0x1C detour in SSM FSM State 1
     *   (0x63856268: cbz r3, #0x6385628a -> nop). */
    { 0x63856268u, 2u, A7R3_LAEA3_LAYER2,
      { 0x7b, 0xb1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x00, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
    /* 30: v6g_ssm_fast - jump directly from SSM FSM State 1 (abs flags==0) to
     *   State 3 (0x638562bc), which gates on 0x63855ce8() UART busy before calling
     *   safe 0x63d02396(target,0,0,0,0,0,0) + 0x6385587c() + state=0.
     *   Eliminates the 2-tick reset race caused by 0x6385674e every frame. */
    { 0x63856274u, 2u, A7R3_LAEA3_LAYER2,
      { 0x06, 0xd0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { 0x22, 0xd0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
};

static inline int a7r3_mem_eq(const unsigned char *a, const unsigned char *b, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static inline void a7r3_sync_cache_range(uintptr_t addr, uint32_t len)
{
    uintptr_t p = addr & ~31u;
    uintptr_t end = addr + len;
    while (p < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(p) : "memory");
        p += 32u;
    }
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory"); /* dsb sy */
    p = addr & ~31u;
    while (p < end) {
        __asm__ volatile("mcr p15, 0, %0, c7, c5, 1" :: "r"(p) : "memory");
        p += 32u;
    }
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 6" :: "r"(0) : "memory"); /* BPIALL */
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory"); /* dsb sy */
    __asm__ volatile(".inst 0xf57ff06f" ::: "memory"); /* isb */
}

static inline void a7r3_invalidate_icache_all(void *arg)
{
    (void)arg;
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory"); /* ICIALLU */
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory"); /* dsb sy */
    __asm__ volatile(".inst 0xf57ff06f" ::: "memory"); /* isb */
}

#endif /* A7R3_LAEA3_PATCHES_H */
