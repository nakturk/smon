#include "theme.h"
#include "platform.h"

#define HEX(r_, g_, b_, a_) { (r_) / 255.0, (g_) / 255.0, (b_) / 255.0, (a_) }

static const SmonTheme g_themes[THEME_COUNT] = {
    [THEME_OBSIDIAN] = {
        .name = "Obsidian Slate",
        .id_str = "obsidian",
        .card_bg = HEX(14, 18, 27, 1.0),
        .card_border = HEX(148, 163, 184, 0.16),
        .card_highlight = HEX(255, 255, 255, 0.08),
        .shadow_color = HEX(2, 6, 14, 0.42),

        .text_primary = HEX(241, 245, 249, 1.0),
        .text_secondary = HEX(148, 163, 184, 1.0),
        .text_muted = HEX(100, 116, 139, 1.0),

        .track_bg = HEX(148, 163, 184, 0.14),
        .grid_line = HEX(148, 163, 184, 0.10),

        .cpu_color = HEX(56, 189, 248, 1.0),       /* #38BDF8 */
        .gpu_color = HEX(163, 230, 53, 1.0),       /* #A3E635 */
        .gpu_vram_color = HEX(129, 140, 248, 1.0), /* #818CF8 */
        .mem_color = HEX(52, 211, 153, 1.0),       /* #34D399 */
        .mem_cache_color = HEX(52, 211, 153, 0.36),
        .swap_color = HEX(167, 139, 250, 1.0),     /* #A78BFA */
        .disk_read_color = HEX(34, 211, 238, 1.0), /* #22D3EE */
        .disk_write_color = HEX(245, 158, 11, 1.0),/* #F59E0B */
        .net_down_color = HEX(74, 222, 128, 1.0),  /* #4ADE80 */
        .net_up_color = HEX(251, 113, 133, 1.0),   /* #FB7185 */

        .warn_color = HEX(245, 158, 11, 1.0),
        .crit_color = HEX(244, 63, 94, 1.0),
    },
    [THEME_NORD] = {
        .name = "Nord",
        .id_str = "nord",
        .card_bg = HEX(46, 52, 64, 1.0),           /* #2E3440 */
        .card_border = HEX(216, 222, 233, 0.15),
        .card_highlight = HEX(236, 239, 244, 0.08),
        .shadow_color = HEX(15, 19, 26, 0.40),

        .text_primary = HEX(236, 239, 244, 1.0),   /* #ECEFF4 */
        .text_secondary = HEX(216, 222, 233, 0.82),
        .text_muted = HEX(129, 144, 168, 1.0),

        .track_bg = HEX(216, 222, 233, 0.14),
        .grid_line = HEX(216, 222, 233, 0.09),

        .cpu_color = HEX(136, 192, 208, 1.0),      /* #88C0D0 */
        .gpu_color = HEX(208, 135, 112, 1.0),      /* #D08770 */
        .gpu_vram_color = HEX(180, 142, 173, 1.0), /* #B48EAD */
        .mem_color = HEX(163, 190, 140, 1.0),      /* #A3BE8C */
        .mem_cache_color = HEX(163, 190, 140, 0.36),
        .swap_color = HEX(180, 142, 173, 1.0),     /* #B48EAD */
        .disk_read_color = HEX(143, 188, 187, 1.0),/* #8FBCBB */
        .disk_write_color = HEX(235, 203, 139, 1.0),/* #EBCB8B */
        .net_down_color = HEX(163, 190, 140, 1.0), /* #A3BE8C */
        .net_up_color = HEX(208, 135, 112, 1.0),   /* #D08770 */

        .warn_color = HEX(235, 203, 139, 1.0),
        .crit_color = HEX(191, 97, 106, 1.0),
    },
    [THEME_GRUVBOX] = {
        .name = "Gruvbox Dark",
        .id_str = "gruvbox",
        .card_bg = HEX(40, 40, 40, 1.0),           /* #282828 */
        .card_border = HEX(235, 219, 178, 0.15),
        .card_highlight = HEX(251, 241, 199, 0.07),
        .shadow_color = HEX(12, 10, 9, 0.44),

        .text_primary = HEX(251, 241, 199, 1.0),   /* #FBF1C7 */
        .text_secondary = HEX(213, 196, 161, 0.90),
        .text_muted = HEX(146, 131, 116, 1.0),

        .track_bg = HEX(235, 219, 178, 0.13),
        .grid_line = HEX(235, 219, 178, 0.09),

        .cpu_color = HEX(131, 165, 152, 1.0),      /* #83A598 */
        .gpu_color = HEX(254, 128, 25, 1.0),       /* #FE8019 */
        .gpu_vram_color = HEX(142, 192, 124, 1.0), /* #8EC07C */
        .mem_color = HEX(184, 187, 38, 1.0),       /* #B8BB26 */
        .mem_cache_color = HEX(184, 187, 38, 0.36),
        .swap_color = HEX(211, 134, 155, 1.0),     /* #D3869B */
        .disk_read_color = HEX(142, 192, 124, 1.0),/* #8EC07C */
        .disk_write_color = HEX(250, 189, 47, 1.0),/* #FABD2F */
        .net_down_color = HEX(184, 187, 38, 1.0),
        .net_up_color = HEX(254, 128, 25, 1.0),    /* #FE8019 */

        .warn_color = HEX(250, 189, 47, 1.0),
        .crit_color = HEX(251, 73, 52, 1.0),
    },
    [THEME_DRACULA] = {
        .name = "Dracula",
        .id_str = "dracula",
        .card_bg = HEX(40, 42, 54, 1.0),           /* #282A36 */
        .card_border = HEX(189, 147, 249, 0.20),
        .card_highlight = HEX(248, 248, 242, 0.08),
        .shadow_color = HEX(13, 14, 20, 0.45),

        .text_primary = HEX(248, 248, 242, 1.0),   /* #F8F8F2 */
        .text_secondary = HEX(198, 206, 232, 0.86),
        .text_muted = HEX(98, 114, 164, 1.0),

        .track_bg = HEX(248, 248, 242, 0.13),
        .grid_line = HEX(248, 248, 242, 0.09),

        .cpu_color = HEX(139, 233, 253, 1.0),      /* #8BE9FD */
        .gpu_color = HEX(255, 121, 198, 1.0),      /* #FF79C6 */
        .gpu_vram_color = HEX(189, 147, 249, 1.0), /* #BD93F9 */
        .mem_color = HEX(80, 250, 123, 1.0),       /* #50FA7B */
        .mem_cache_color = HEX(80, 250, 123, 0.36),
        .swap_color = HEX(189, 147, 249, 1.0),     /* #BD93F9 */
        .disk_read_color = HEX(139, 233, 253, 1.0),
        .disk_write_color = HEX(255, 184, 108, 1.0),/* #FFB86C */
        .net_down_color = HEX(80, 250, 123, 1.0),
        .net_up_color = HEX(255, 121, 198, 1.0),   /* #FF79C6 */

        .warn_color = HEX(241, 250, 140, 1.0),
        .crit_color = HEX(255, 85, 85, 1.0),
    },
    [THEME_LIGHT] = {
        .name = "Light Glass",
        .id_str = "light",
        .card_bg = HEX(248, 250, 252, 1.0),        /* #F8FAFC */
        .card_border = HEX(15, 23, 42, 0.14),
        .card_highlight = HEX(255, 255, 255, 0.72),
        .shadow_color = HEX(15, 23, 42, 0.18),

        .text_primary = HEX(15, 23, 42, 1.0),      /* #0F172A */
        .text_secondary = HEX(51, 65, 85, 1.0),    /* #334155 */
        .text_muted = HEX(100, 116, 139, 1.0),     /* #64748B */

        .track_bg = HEX(15, 23, 42, 0.11),
        .grid_line = HEX(15, 23, 42, 0.08),

        .cpu_color = HEX(2, 132, 199, 1.0),        /* #0284C7 */
        .gpu_color = HEX(101, 163, 13, 1.0),       /* #65A30D */
        .gpu_vram_color = HEX(79, 70, 229, 1.0),   /* #4F46E5 */
        .mem_color = HEX(5, 150, 105, 1.0),        /* #059669 */
        .mem_cache_color = HEX(5, 150, 105, 0.30),
        .swap_color = HEX(124, 58, 237, 1.0),      /* #7C3AED */
        .disk_read_color = HEX(8, 145, 178, 1.0),  /* #0891B2 */
        .disk_write_color = HEX(217, 119, 6, 1.0), /* #D97706 */
        .net_down_color = HEX(22, 163, 74, 1.0),   /* #16A34A */
        .net_up_color = HEX(225, 29, 72, 1.0),     /* #E11D48 */

        .warn_color = HEX(217, 119, 6, 1.0),
        .crit_color = HEX(220, 38, 38, 1.0),
    },
};

const SmonTheme *theme_get(int id) {
    if (id < 0 || id >= THEME_COUNT) {
        return &g_themes[THEME_OBSIDIAN];
    }
    return &g_themes[id];
}

int theme_from_name(const char *name) {
    if (!name || !*name) {
        return THEME_OBSIDIAN;
    }
    for (int i = 0; i < THEME_COUNT; i++) {
        if (smon_strcasecmp(name, g_themes[i].id_str) == 0 ||
            smon_strcasecmp(name, g_themes[i].name) == 0) {
            return i;
        }
    }
    return THEME_OBSIDIAN;
}
