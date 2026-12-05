/* SPDX-License-Identifier: GPL-3.0-only */
/* One background autosave in the existing A/B + delta format. Planning,
 * writing and verification use private snapshots, leaving st_buf untouched:
 * a foreground st_put may drain this job with its own source already in it. */
#define ST_ASYNC_MAX 512u
#ifndef ST_ASYNC_IO
/* Emulator without the NOR timing model: the same transaction state machine,
 * with one immediate low-level command per step. */
static int st_io_result;
static int st_io_begin(uint32_t off, const uint8_t *src, uint32_t n)
{
    st_io_result = n ? st_prog(off, src, n) : st_erase(off);
    return st_io_result;
}
static int st_io_poll(void) { return st_io_result; }
#else
static int st_io_begin(uint32_t off, const uint8_t *src, uint32_t n);
static int st_io_poll(void);
#endif
#ifndef ST_ASYNC_WAIT
#define ST_ASYNC_WAIT() ((void)0)
#endif
enum { STA_IDLE, STA_ERASE, STA_ERASING, STA_BLANK, STA_DATA, STA_WRITING,
       STA_HEADER, STA_COMMITTING, STA_VERIFY, STA_LOOKUP, STA_SCAN, STA_BODY, STA_DELTAS, STA_FREE };
static struct {
    uint8_t data[ST_ASYNC_MAX];
    st_drec_t delta[ST_DMAX];
    st_hdr_t header, base_header, other_header;
    uint8_t previous[ST_ASYNC_MAX];
    void (*done)(int);
    const uint8_t *source;          /* copied small record or caller-owned immutable chunk */
    uint32_t obj, copy, entry, at, count, pos, len;
    uint32_t how, scan, next_delta, changes;
    uint16_t dcseq;
    uint8_t phase, is_delta, erase_only, tidy, other_valid, group_n;
} st_async
#ifndef __APPLE__
    __attribute__((section(".pool"), aligned(4)))
#else
    __attribute__((aligned(4)))
#endif
;

static int st_async_busy(void) { return st_async.phase != STA_IDLE; }
static void st_async_end(int rc)
{
    void (*done)(int) = st_async.done;
    st_async.phase = STA_IDLE;
    if (done) done(rc);
}
static int st_async_cached(uint32_t obj, void *dst, uint32_t max)
{
    if (!st_async_busy() || st_async.erase_only || obj != st_async.obj) return -2;
    if (st_async.len > max) return -1;
    memcpy(dst, st_async.source, st_async.len);
    return (int)st_async.len;
}
/* Planning is incremental too: a logged object's lookup can scan a full sector.
 * Keep its reconstructed body private; foreground readers may use st_buf between polls. */
static void st_async_whole(int cur, uint32_t seq, uint32_t e)
{
    uint32_t copy = cur == 0 ? 1u : 0u;
    if (e) copy = (uint32_t)cur;
    if (cur < 0 && !st_is_blank(st_async.obj, 0) && st_is_blank(st_async.obj, 1)) copy = 1;
    if (!e && !st_is_blank(st_async.obj, copy) && (st_async.how & ST_NOERASE)) {
        st_async_end(-1); return;
    }
    st_async.copy = copy; st_async.entry = e;
    st_async.at = st_sector(st_async.obj, copy) + st_data(st_async.obj, e);
    st_async.count = st_async.len; st_async.pos = 0;
    st_hdr_t *h = &st_async.header;
    h->magic = ST_MAGIC; h->type = (uint16_t)st_async.obj; h->slot = (uint16_t)copy;
    h->seq = seq + 1u; h->len = st_async.len; h->crc = st_crc32(st_async.source, st_async.len);
    h->rsv[0] = e ? e : 0xFFFFFFFFu; h->rsv[1] = ST_STRIDE_MARK(st_async.obj);
    h->hcrc = st_crc32(h, sizeof *h - 4u);
    st_async.phase = !e && !st_is_blank(st_async.obj, copy) ? STA_ERASE : STA_DATA;
    st_set_blank(st_async.obj, copy, 0);
}
static void st_async_found(int cur)
{
    uint32_t obj = st_async.obj;
    int n;
    if (st_async.tidy) {
        if (cur < 0) { st_async_end(1); return; }
        if (!st_async.entry && !st_async.changes) {
            uint32_t copy = cur == 0 ? 1u : 0u;
            if (st_is_blank(obj, copy)) { st_async_end(1); return; }
            st_async.copy = copy; st_async.erase_only = 1;
            st_async.pos = 0; st_async.phase = STA_ERASE; return;
        }
        if (st_async.header.len > ST_ASYNC_MAX) { st_async_end(-1); return; }
        st_async.len = st_async.header.len;
        memcpy(st_async.data, st_async.previous, st_async.len);
        st_async.source = st_async.data; st_async.how = ST_ROLL; st_async.erase_only = 0;
    }
    st_async.how = st_write_how(obj, st_async.how);
    if (ST_LOGGED(obj) && cur >= 0 && !(st_async.how & (ST_ROLL | ST_WHOLE)) &&
        st_async.len == st_async.header.len &&
        (n = st_dprepare_from(obj, cur, &st_async.header, st_async.source, st_async.len,
                              st_async.delta, st_async.previous, st_async.next_delta, st_async.dcseq)) >= 0) {
        st_async.is_delta = 1; st_async.at = st_async.next_delta;
        st_async.count = (uint32_t)n * 32u; st_async.pos = 0;
        st_async.phase = n ? STA_DATA : STA_VERIFY; return;
    }
    if (ST_LOGGED(obj) && cur >= 0 && !(st_async.how & ST_ROLL) && st_async.len <= ST_LMAX(obj)) {
        st_async.scan = st_async.entry + 1u; st_async.pos = 0;
        st_async.phase = STA_FREE; return;
    }
    st_async_whole(cur, cur < 0 ? 0u : st_async.header.seq, 0);
}
static void st_async_candidate(void)
{
    st_async.header = st_async.base_header;
    st_async.entry = 0;
    st_async.scan = ST_LOGGED(st_async.obj) ? st_ln(st_async.obj) - 1u : 0u;
    st_async.pos = 0; st_async.count = 0xFFFFFFFFu;
    st_async.phase = st_async.scan ? STA_SCAN : STA_BODY;
}
static void st_async_older(void)
{
    if (st_async.other_valid) {
        st_async.other_valid = 0; st_async.copy ^= 1u;
        st_async.base_header = st_async.other_header;
        if (st_async.obj == OBJ_CFPSND)
            st_cfps_legacy = st_async.base_header.rsv[1] != 512u && st_async.base_header.len <= 224u;
        st_async_candidate();
    } else st_async_found(-1);
}
/* 0 queued, <0 rejected. Borrowed data remains immutable until done. */
static int st_async_start(uint32_t obj, const void *src, uint32_t len, uint32_t how, void (*done)(int), int borrow)
{
    if (st_async_busy() || ST_BLOCKED() || obj >= OBJ_COUNT || len > (borrow ? ST_PAYLOAD_MAX : ST_ASYNC_MAX)) return -1;
    if (!borrow && len) memcpy(st_async.data, src, len);
    st_async.source = borrow ? (const uint8_t *)src : st_async.data;
    st_async.obj = obj; st_async.len = len; st_async.done = done; st_async.how = how;
    st_async.is_delta = st_async.erase_only = st_async.tidy = 0;
    st_async.phase = STA_LOOKUP; return 0;
}
static int st_async_put(uint32_t obj, const void *src, uint32_t len, uint32_t how, void (*done)(int))
{
    return st_async_start(obj, src, len, how, done, 0);
}
static int st_async_put_ref(uint32_t obj, const void *src, uint32_t len, uint32_t how, void (*done)(int))
{
    return st_async_start(obj, src, len, how, done, 1);
}
/* Completion 1: already tidy; 0: rolled or erased one copy; negative: retry. */
static int st_async_tidy(uint32_t obj, void (*done)(int))
{
    int rc = st_async_start(obj, 0, 0, ST_ROLL, done, 0);
    if (!rc) st_async.tidy = st_async.erase_only = 1;
    return rc;
}
static void st_async_poll(void)
{
    uint8_t b[256];
    const uint8_t *data = st_async.is_delta ? (const uint8_t *)st_async.delta : st_async.source;
    uint32_t base = st_sector(st_async.obj, st_async.copy), n, i;
    int rc = 0;
    if (!st_async_busy()) return;
    if (st_async.phase >= STA_SCAN && st_async.obj == OBJ_CFPSND)
        st_cfps_legacy = st_async.base_header.rsv[1] != 512u && st_async.base_header.len <= 224u;
    switch (st_async.phase) {
    case STA_LOOKUP: {
        st_hdr_t a, c;
        int va = st_head(st_async.obj, 0, 0, &a) == 0;
        int vb = st_head(st_async.obj, 1, 0, &c) == 0;
        st_async.changes = st_async.group_n = 0; st_async.dcseq = 0;
        if (!va && !vb) { st_async_found(-1); break; }
        st_async.copy = vb && (!va || (c.seq != a.seq && c.seq - a.seq < 0x80000000u));
        st_async.base_header = st_async.copy ? c : a;
        st_async.other_header = st_async.copy ? a : c;
        st_async.other_valid = st_async.copy ? va : vb;
        if (st_async.obj == OBJ_CFPSND)
            st_cfps_legacy = st_async.base_header.rsv[1] != 512u && st_async.base_header.len <= 224u;
        st_async_candidate(); break;
    }
    case STA_SCAN: {
        st_hdr_t h;
        if (st_head(st_async.obj, st_async.copy, st_async.scan, &h) == 0 &&
            h.seq - st_async.base_header.seq - 1u < 0x80000000u) {
            st_async.header = h; st_async.entry = st_async.scan;
            st_async.pos = 0; st_async.count = 0xFFFFFFFFu; st_async.phase = STA_BODY;
        } else if (!--st_async.scan) {
            st_async.header = st_async.base_header; st_async.entry = 0;
            st_async.pos = 0; st_async.count = 0xFFFFFFFFu; st_async.phase = STA_BODY;
        }
        break;
    }
    case STA_BODY:
        n = st_async.header.len - st_async.pos; if (n > sizeof b) n = sizeof b;
        rc = st_read(base + st_data(st_async.obj, st_async.entry) + st_async.pos, b, n);
        if (!rc) {
            st_async.count = st_crc32_more(st_async.count, b, n);
            if (ST_LOGGED(st_async.obj) && st_async.header.len <= ST_ASYNC_MAX)
                memcpy(st_async.previous + st_async.pos, b, n);
            st_async.pos += n;
        }
        if (rc || st_async.pos == st_async.header.len) {
            if (rc || ~st_async.count != st_async.header.crc) {
                rc = 0;
                if (st_async.entry) {
                    st_async.scan = st_async.entry - 1u;
                    st_async.header = st_async.base_header; st_async.entry = 0;
                    st_async.pos = 0; st_async.count = 0xFFFFFFFFu;
                    st_async.phase = st_async.scan ? STA_SCAN : STA_BODY;
                } else st_async_older();
            } else if (ST_LOGGED(st_async.obj)) {
                if (st_async.header.len > ST_ASYNC_MAX) { st_async_end(-1); break; }
                st_async.scan = base + st_entry(st_async.obj, st_async.entry + 1u);
                st_async.next_delta = st_async.scan;
                st_async.changes = st_async.group_n = 0; st_async.dcseq = 0;
                st_async.phase = STA_DELTAS;
            } else st_async_found((int)st_async.copy);
        }
        break;
    case STA_DELTAS:
        if (st_async.scan >= base + ST_SECTOR) { st_async_found((int)st_async.copy); break; }
        rc = st_read(st_async.scan, b, sizeof b);
        if (rc) break;
        for (uint32_t j = 0; j < sizeof b / sizeof(st_drec_t); j++) {
            st_drec_t r; memcpy(&r, b + j * sizeof r, sizeof r);
            for (i = 0; i < sizeof r && b[j * sizeof r + i] == 255u; i++) ;
            if (i == sizeof r) { st_async.group_n = 0; continue; }
            st_async.next_delta = st_async.scan + (j + 1u) * sizeof r;
            if (r.tag != ST_DTAG || r.bseq != st_async.header.seq || r.crc != st_crc32(&r, sizeof r - 4u)) {
                st_async.group_n = 0; continue;
            }
            st_async.dcseq = r.cseq;
            uint32_t k = r.idx & 127u;
            if (!k) st_async.group_n = 0;
            else if (k != st_async.group_n || r.cseq != st_async.delta[0].cseq || st_async.group_n >= ST_DMAX) {
                st_async.group_n = 0; continue;
            }
            st_async.delta[st_async.group_n++] = r;
            if (r.idx & 128u) {
                if (!st_dapply_to(st_async.delta, st_async.group_n, st_async.header.len, st_async.previous))
                    st_async.changes++;
                st_async.group_n = 0;
            }
        }
        st_async.scan += sizeof b; break;
    case STA_FREE:
        if (st_async.scan >= st_ln(st_async.obj)) {
            st_async_whole((int)st_async.copy, st_async.header.seq, 0); break;
        }
        n = ST_LSZ(st_async.obj) - st_async.pos; if (n > sizeof b) n = sizeof b;
        rc = st_read(base + st_entry(st_async.obj, st_async.scan) + st_async.pos, b, n);
        if (rc) break;
        for (i = 0; i < n && b[i] == 255u; i++) ;
        if (i != n) { st_async.scan++; st_async.pos = 0; }
        else if ((st_async.pos += n) == ST_LSZ(st_async.obj))
            st_async_whole((int)st_async.copy, st_async.header.seq, st_async.scan);
        break;

    case STA_ERASE:
        rc = st_io_begin(base, 0, 0); st_async.phase = STA_ERASING; break;
    case STA_ERASING:
        rc = st_io_poll();
        if (!rc) { st_async.pos = 0; st_async.phase = STA_BLANK; }
        break;
    case STA_BLANK:
        rc = st_read(base + st_async.pos, b, sizeof b);
        for (i = 0; !rc && i < sizeof b; i++) if (b[i] != 255u) rc = -7;
        st_async.pos += sizeof b;
        if (!rc && st_async.pos == ST_SECTOR) {
            st_async.pos = 0;
            if (st_async.erase_only) { st_set_blank(st_async.obj, st_async.copy, 1); st_async_end(0); }
            else st_async.phase = STA_DATA;
        }
        break;
    case STA_DATA:
        n = st_async.count - st_async.pos;
        if (!n) { st_async.pos = 0; st_async.phase = st_async.is_delta ? STA_VERIFY : STA_HEADER; break; }
#ifdef CF_FLASH_COOP
        if (n > FLS_PROGRAM_BYTES) n = FLS_PROGRAM_BYTES;
#else
        if (n > 256u) n = 256u;
#endif
        if (n > 256u - ((st_async.at + st_async.pos) & 255u)) n = 256u - ((st_async.at + st_async.pos) & 255u);
        rc = st_io_begin(st_async.at + st_async.pos, data + st_async.pos, n);
        st_async.pos += n; st_async.phase = STA_WRITING; break;
    case STA_WRITING:
        rc = st_io_poll(); if (!rc) st_async.phase = STA_DATA; break;
    case STA_HEADER:
        rc = st_io_begin(base + st_write_entry(st_async.obj, st_async.entry), (const uint8_t *)&st_async.header, 32u);
        st_async.phase = STA_COMMITTING; break;
    case STA_COMMITTING:
        rc = st_io_poll(); if (!rc) st_async.phase = STA_VERIFY; break;
    case STA_VERIFY:
        /* Exact readback also verifies every prepared CRC/commit byte. No
         * st_current here: a foreground caller can own st_buf during drain. */
        if (!st_async.is_delta && !st_async.pos) {
            rc = st_read(base + st_write_entry(st_async.obj, st_async.entry), b, sizeof st_async.header);
            if (!rc && memcmp(b, &st_async.header, sizeof st_async.header)) rc = -7;
        }
        n = st_async.count - st_async.pos;
        if (n > sizeof b) n = sizeof b;
        if (!rc && n) {
            rc = st_read(st_async.at + st_async.pos, b, n);
            if (!rc && memcmp(b, data + st_async.pos, n)) rc = -7;
        }
        st_async.pos += n;
        if (!rc && st_async.pos == st_async.count) st_async_end(0);
        break;
    }
    if (rc < 0) st_async_end(rc);
}
static void st_async_drain(void)
{
    while (st_async_busy()) { ST_ASYNC_WAIT(); st_async_poll(); }
}
