/* Optional host-side services for object modules. Only guest offsets cross
   back to SUB. The caller serializes sub_run and owns the runtime handles. */
#include "nir.h"
#include "sub_db.h"
#include "sub_tls.h"
#include <string.h>

typedef unsigned char Byte;
typedef uint64_t U;
typedef struct {
    Byte *mem;
    U *dirty;
} Arena;

static void store(Byte *p, U v) {
    for (int i = 0; i < 8; i++)
        p[i] = (Byte)(v >> (i * 8));
}

static U reserve(Arena a, U bytes) {
    U start = 0;
    for (int i = 0; i < 8; i++)
        start |= (U)a.mem[i] << (i * 8);
    if (start < NIR_BSS_BASE + NIR_BSS_HEAP_OFF || start > NIR_BSS_BASE + NIR_BSS_SIZE ||
        bytes > NIR_BSS_BASE + NIR_BSS_SIZE - start)
        return 0;
    U end = (start + bytes + 7) & ~(U)7;
    store(a.mem, end);
    if (*a.dirty < end - NIR_BSS_BASE)
        *a.dirty = end - NIR_BSS_BASE;
    return start;
}

static Byte *at(Arena a, U addr) { return a.mem + (addr - NIR_BSS_BASE); }

static U text(Arena a, const char *s) {
    if (!s)
        s = "";
    size_t n = strlen(s) + 1;
    U addr = reserve(a, n);
    if (addr)
        memcpy(at(a, addr), s, n);
    return addr;
}

long long sub_object_write(int h, const char *s) { return sub_tls_write(h, s, strlen(s)); }
U sub_object_read(Byte *mem, U *dirty, int h, long long size) {
    Arena a = {mem, dirty};
    if (size < 1)
        return text(a, "");
    if (size > 16777216)
        size = 16777216;
    U addr = reserve(a, size + 1);
    if (!addr)
        return 0;
    char *buf = (char *)at(a, addr);
    long long n = sub_tls_read(h, buf, size);
    buf[n > 0 ? n : 0] = 0;
    return addr;
}

U sub_object_tls_version(Byte *mem, U *dirty) { return text((Arena){mem, dirty}, sub_tls_version()); }
U sub_object_tls_error(Byte *mem, U *dirty) { return text((Arena){mem, dirty}, sub_tls_last_error()); }
U sub_object_db_version(Byte *mem, U *dirty) {
    return text((Arena){mem, dirty}, sub_db_sqlite_version());
}
U sub_object_db_error(Byte *mem, U *dirty) { return text((Arena){mem, dirty}, sub_db_last_error()); }
U sub_object_db_driver(Byte *mem, U *dirty, int h) {
    return text((Arena){mem, dirty}, sub_db_driver(h));
}

/* Headers share data/count/capacity fields. Leave capacity for a push
   even on an empty result. */
static U container(Arena a, int count, int stride) {
    if (count < 0)
        return 0;
    U capacity = count ? count : 1;
    U base = reserve(a, 24 + capacity * stride);
    if (!base)
        return 0;
    Byte *p = at(a, base);
    store(p, base + 24);
    store(p + 8, count);
    /* The only array built by this bridge contains database row objects. */
    store(p + 16, stride == 8 ? capacity | ((U)NIR_TAG_OBJECT << 32) : capacity);
    return base;
}
static int field(Arena a, U obj, int index, const char *key, U value, int tag) {
    U name = text(a, key);
    if (!name || (tag == NIR_TAG_STRING && !value))
        return 0;
    Byte *p = at(a, obj) + NIR_OBJ_HDR_SIZE + (size_t)index * NIR_OBJ_ENT_SIZE;
    store(p + NIR_OBJ_ENT_KEY, name);
    store(p + NIR_OBJ_ENT_VAL, value);
    store(p + NIR_OBJ_ENT_TAG, tag);
    return 1;
}
U sub_object_exec(Byte *mem, U *dirty, int h, const char *sql) {
    Arena a = {mem, dirty};
    SubDbExecInfo info = {0};
    U obj = container(a, 4, NIR_OBJ_ENT_SIZE);
    if (!obj)
        return 0;
    sub_db_exec(h, sql, NULL, 0, &info);
    if (!field(a, obj, 0, "ok", info.ok, NIR_TAG_BOOL) ||
        !field(a, obj, 1, "rows_affected", info.rows_affected, NIR_TAG_INT) ||
        !field(a, obj, 2, "last_insert_id", info.last_insert_id, NIR_TAG_INT) ||
        !field(a, obj, 3, "error", text(a, info.error), NIR_TAG_STRING))
        return 0;
    return obj;
}
U sub_object_query(Byte *mem, U *dirty, int h, const char *sql) {
    Arena a = {mem, dirty};
    SubDbResult *r = sub_db_query(h, sql, NULL, 0);
    if (!r)
        return 0;
    U rows = container(a, r->row_count, 8);
    for (int i = 0; rows && i < r->row_count; i++) {
        U row = container(a, r->col_count, NIR_OBJ_ENT_SIZE);
        if (!row) {
            rows = 0;
            break;
        }
        store(at(a, rows) + NIR_ARR_HDR_SIZE + 8 * i, row);
        for (int j = 0; j < r->col_count; j++) {
            SubDbVal v = r->rows[i][j];
            U val = 0;
            int tag = NIR_TAG_NULL;
            switch (v.kind) {
            case SUB_DB_INT:
                val = v.iv;
                tag = NIR_TAG_INT;
                break;
            case SUB_DB_FLOAT:
                memcpy(&val, &v.fv, 8);
                tag = NIR_TAG_FLOAT;
                break;
            case SUB_DB_BOOL:
                val = v.bv;
                tag = NIR_TAG_BOOL;
                break;
            case SUB_DB_STRING:
                val = text(a, v.sv);
                tag = NIR_TAG_STRING;
                break;
            case SUB_DB_NULL:
                break;
            }
            if (!field(a, row, j, r->col_names[j], val, tag)) {
                rows = 0;
                break;
            }
        }
    }
    sub_db_result_free(r);
    return rows;
}
