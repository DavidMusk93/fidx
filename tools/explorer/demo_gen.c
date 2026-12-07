#include "fidx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Generates a real TPC-H-style multi-column FIDX demo file with embedded PAGE_MAP. */
int main(int argc, char **argv)
{
    const char *out_path = argc > 1 ? argv[1] : "/tmp/fidx_demo.fidx";
    const uint32_t groups = 3;
    const uint32_t rows[3] = {2048, 2048, 2048};
    uint8_t source[FIDX_SOURCE_BYTES];
    for (unsigned i = 0; i < FIDX_SOURCE_BYTES; ++i) source[i] = (uint8_t)(0xa0 + i);

    fidx_col_writer *w_order = NULL, *w_clerk = NULL, *w_status = NULL;
    if (fidx_col_writer_open(&w_order, "o_orderkey", "h(r)", 1729, groups, rows) != FIDX_OK ||
        fidx_col_writer_open(&w_clerk, "o_clerk", "h(r)", 1729, groups, rows) != FIDX_OK ||
        fidx_col_writer_open(&w_status, "o_orderpriority", "h(r)", 1729, groups, rows) != FIDX_OK) {
        return 1;
    }
    static const char *priorities[5] = {"1-URGENT", "2-HIGH", "3-MEDIUM", "4-NOT SPECIFIED", "5-LOW"};
    for (uint32_t g = 0; g < groups; ++g) {
        fidx_col_writer_begin(w_order);
        fidx_col_writer_begin(w_clerk);
        fidx_col_writer_begin(w_status);
        for (uint32_t r = 0; r < rows[g]; ++r) {
            char k1[32], k2[32];
            uint32_t oid = g * 4096u + r + 1u;
            int n1 = snprintf(k1, sizeof(k1), "%u", oid);
            int n2 = snprintf(k2, sizeof(k2), "Clerk#%09u", (r % 256u) + 1u);
            const char *prio = priorities[r % 5u];
            fidx_col_writer_add(w_order, k1, (size_t)n1);
            fidx_col_writer_add(w_clerk, k2, (size_t)n2);
            fidx_col_writer_add(w_status, prio, strlen(prio));
        }
        fidx_col_writer_end(w_order);
        fidx_col_writer_end(w_clerk);
        fidx_col_writer_end(w_status);
    }

    const char *pmap_json =
        "{\"parquet\":\"tpch_orders_demo.parquet\",\"groups\":3,\"pages_per_group\":4,\"page_bytes\":16384}";
    fidx_col_writer *cols[3] = {w_order, w_clerk, w_status};
    fidx_status st = fidx_publish(out_path, source, cols, 3, pmap_json, strlen(pmap_json));
    fidx_col_writer_close(w_order);
    fidx_col_writer_close(w_clerk);
    fidx_col_writer_close(w_status);
    return st == FIDX_OK ? 0 : 2;
}
