/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise a warm boot through the emulator firmware, then send the same
 * empty command 86 the USB MIDI editor service passes to crb_handle. */
#include "../tools/emu/web/emu_web.c"
#include <assert.h>

static const uint8_t query[] = {0x7d, 0x46, 0x4c, 86};
static uint32_t word(unsigned i) { return crb_r32(CRB_OUT + 7u + 5u * i); }

static void query_report(void)
{
    assert(crb_handle(query, sizeof query));
    assert(crb_n == 78 && CRB_OUT[0] == 0xf0 && !memcmp(CRB_OUT + 1, query, sizeof query));
    assert(CRB_OUT[5] == 1 && CRB_OUT[6] == 14 && CRB_OUT[77] == 0xf7);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    /* A completed run can still crash after its boot guard has settled. */
    bootguard_clear(&bootguard);
    cf_reset_marker = CF_PATH_TAG + CF_PATH_FAULT;
    assert(emu_fw_boot_options(-1, "soft", BS_LOOP_DRAW));
    web_boot();
    query_report();
    assert(!word(0) && word(1) == BG_P3_SOFT && !word(2) && word(3));
    assert(word(4) == CF_PATH_FAULT && word(5) == BS_LOOP_DRAW && word(6));
    assert(word(7) == BOOT_NORMAL && !word(8));
    assert(!word(9) && !word(10) && !word(11));  /* simulated run lacks hardware exception registers */
    assert(word(12) == BG_RST_SOFT);
    uint8_t first[78];
    memcpy(first, CRB_OUT, sizeof first);
    emu_fw_tick(BG_SETTLE_MS + 1);
    emu_fw_frame();
    assert(!bootguard.pending && felucca_dbg.stage == BS_LOOP_IDLE);
    unsigned writes = emu_flash_writes;
    for (int n = 0; n < 2; n++) {
        query_report();
        assert(!memcmp(CRB_OUT, first, sizeof first - 6)); /* uptime and terminator follow */
        assert(word(13) > BG_SETTLE_MS);
        assert(emu_flash_writes == writes && !crb.listed && !crb.put && !crb.reboot);
    }
    FILE *f = fopen(argv[1], "wb");
    assert(f);
    assert(fwrite(CRB_OUT, 1, crb_n, f) == crb_n);
    assert(!fclose(f));

    bootguard_intentional(&bootguard);
    assert(emu_fw_boot_options(-1, "0x100", BS_LOOP_INPUT));
    emu_boot_guard();
    query_report();
    assert(word(1) == 0 && word(2) == 0x20 && word(4) == CF_PATH_INTENTIONAL && word(6) && !word(8));

    /* The new boot runs long enough to settle before a subsequent watchdog:
     * the stale exception/intent from earlier boots must not be reported. */
    bootguard_settled(&bootguard);
    assert(emu_fw_boot_options(-1, "wdt", BS_AUDIO));
    emu_boot_guard();
    query_report();
    assert(word(4) == CF_PATH_RUNNING && word(5) == BS_AUDIO && word(6) && !word(8));
    assert(!word(9) && !word(10) && !word(11));

    struct { uint32_t p3, src, ok, marker, stage, path, valid; } cases[] = {
        {4, 0xf0000020, 1, CF_PATH_TAG + CF_PATH_RUNNING, BS_AUDIO, CF_PATH_RUNNING, 1},
        {4, 0, 1, CF_PATH_TAG + CF_PATH_RUNNING, 0xffffffff, CF_PATH_RUNNING, 0},
        {1, 0, 1, CF_PATH_TAG + CF_PATH_FAULT, BS_AUDIO, CF_PATH_UNKNOWN, 0},
        {0x45, 0, 1, CF_PATH_TAG + CF_PATH_FAULT, BS_AUDIO, CF_PATH_UNKNOWN, 0},
        {0x22, 0, 1, CF_PATH_TAG + CF_PATH_INTENTIONAL, BS_AUDIO, CF_PATH_UNKNOWN, 0},
        {4, 0, 0, CF_PATH_TAG + CF_PATH_FAULT, BS_AUDIO, CF_PATH_UNKNOWN, 0},
        {0, 0, 1, CF_PATH_TAG + CF_PATH_INTENTIONAL, BS_AUDIO, CF_PATH_UNKNOWN, 0},
        {0x40, 0, 1, 0, BS_AUDIO, CF_PATH_UNKNOWN, 0},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        cf_reset_capture(cases[i].p3, cases[i].src, cases[i].ok, cases[i].marker);
        felucca_dbg.prev_stage = cases[i].stage;
        query_report();
        assert(word(1) == cases[i].p3 && word(2) == cases[i].src && word(3) == cases[i].ok);
        assert(word(4) == cases[i].path && word(6) == cases[i].valid);
    }
    /* Hardware-source fixtures run the actual guard, including its precedence
     * when several signals arrive set. The reply reports every raw bit. */
    assert(emu_fw_boot_options(0, "0x145", BS_LOOP_IDLE));
    emu_boot_guard();
    query_report();
    assert(word(1) == 0x45 && word(2) == 0x20 && word(12) == BG_RST_WDT && word(8));
    assert(!word(6));   /* a simultaneous power bit makes the old RAM untrustworthy */
    assert(emu_fw_boot_options(0, "0x101", BS_LOOP_IDLE));
    emu_boot_guard();
    query_report();
    assert(word(12) == BG_RST_SOFT && !word(6));
    uint8_t extra[] = {0x7d, 0x46, 0x4c, 86, 1};
    assert(!crb_handle(extra, sizeof extra));
    puts("PASS boot, settle, diagnostic dispatcher, previous path, raw sources, stage validity, passive repeat");
}
