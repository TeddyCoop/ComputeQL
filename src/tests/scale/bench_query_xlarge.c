#define BUILD_ENTRY_DEFINING_UNIT 1
#define BUILD_CONSOLE_INTERFACE 1
#define PROFILE_CUSTOM 1
#define ARENA_FREE_LIST 1
#define GPU_MAX_BUFFER_SIZE GB(2)
#define BENCH_TIMED_RUNS 10
#define BENCH_WARMUP_MIN_MICROSECONDS 300000

#include "base/base_inc.h"
#include "os/os_inc.h"
#include "thread_pool/thread_pool.h"
#include "settings/settings.h"
#include "cql/cql_inc.h"
#include "ir_gen/ir_gen_inc.h"
#include "gpu/gpu_inc.h"
#include "planner/plan_node.h"
#include "query_exec/query_exec.h"
#include "optimizer/optimizer_inc.h"
#include "planner/planner.h"
#include "application.h"
#include "third_party/sqlite/sqlite3.h"
#include "third_party/duckdb/duckdb.h"

#include "base/base_inc.c"
#include "os/os_inc.c"
#include "thread_pool/thread_pool.c"
#include "settings/settings.c"
#include "gpu/gpu_inc.c"
#include "ir_gen/ir_gen_inc.c"
#include "cql/cql_inc.c"
#include "query_exec/query_exec.c"
#include "optimizer/optimizer_inc.c"
#include "planner/planner.c"
#include "application.c"

#include "tests/bench_common.h"

//~ tec: every measure column holds whole numbers so sums are exact in F64 regardless of summation order,
// which keeps the cross engine checksums comparable at 10M rows. score is the one 2 decimal column and is only used with MIN/MAX

#define XL_NUM_USERS    1000000
#define XL_NUM_PRODUCTS 10000
#define XL_MAX_COLS     32

typedef enum XL_ColKind XL_ColKind;
enum XL_ColKind
{
  XL_ColKind_U32,
  XL_ColKind_F64,
  XL_ColKind_Str,
};

typedef enum XL_StrKind XL_StrKind;
enum XL_StrKind
{
  XL_StrKind_None,
  XL_StrKind_Country,
  XL_StrKind_Category,
  XL_StrKind_Status,
  XL_StrKind_Channel,
  XL_StrKind_Session,
  XL_StrKind_Segment,
  XL_StrKind_Brand,
};

typedef struct XL_Col XL_Col;
struct XL_Col
{
  char* name;
  XL_ColKind kind;
  U32 slot;
  XL_StrKind str_kind;
};

typedef struct XL_Row XL_Row;
struct XL_Row
{
  U32 u[12];
  F64 f[16];
  U32 s[6];
};

typedef void XL_GenFunc(Bench_Rng* rng, U64 index, XL_Row* row);

typedef struct XL_TableSpec XL_TableSpec;
struct XL_TableSpec
{
  char* name;
  XL_Col* cols;
  U64 col_count;
  XL_GenFunc* gen;
  U64 row_count;
  U64 seed;
};

global char* g_xl_status[]  = { "new", "paid", "shipped", "returned", "cancelled" };
global char* g_xl_channel[] = { "web", "ios", "android", "store", "phone", "partner", "email", "kiosk" };
global char* g_xl_segment[] = { "enterprise", "smb", "consumer", "education", "government", "nonprofit", "startup", "reseller" };

global XL_Col g_xl_event_cols[] =
{
  { "id",         XL_ColKind_U32, 0,  XL_StrKind_None },
  { "user_id",    XL_ColKind_U32, 1,  XL_StrKind_None },
  { "product_id", XL_ColKind_U32, 2,  XL_StrKind_None },
  { "region_id",  XL_ColKind_U32, 3,  XL_StrKind_None },
  { "store_id",   XL_ColKind_U32, 4,  XL_StrKind_None },
  { "ts",         XL_ColKind_U32, 5,  XL_StrKind_None },
  { "quantity",   XL_ColKind_U32, 6,  XL_StrKind_None },
  { "k1",         XL_ColKind_U32, 7,  XL_StrKind_None },
  { "k2",         XL_ColKind_U32, 8,  XL_StrKind_None },
  { "k3",         XL_ColKind_U32, 9,  XL_StrKind_None },
  { "k4",         XL_ColKind_U32, 10, XL_StrKind_None },
  { "price",      XL_ColKind_F64, 0,  XL_StrKind_None },
  { "discount",   XL_ColKind_F64, 1,  XL_StrKind_None },
  { "tax",        XL_ColKind_F64, 2,  XL_StrKind_None },
  { "amount",     XL_ColKind_F64, 3,  XL_StrKind_None },
  { "cost",       XL_ColKind_F64, 4,  XL_StrKind_None },
  { "score",      XL_ColKind_F64, 5,  XL_StrKind_None },
  { "m1",         XL_ColKind_F64, 6,  XL_StrKind_None },
  { "m2",         XL_ColKind_F64, 7,  XL_StrKind_None },
  { "m3",         XL_ColKind_F64, 8,  XL_StrKind_None },
  { "m4",         XL_ColKind_F64, 9,  XL_StrKind_None },
  { "m5",         XL_ColKind_F64, 10, XL_StrKind_None },
  { "m6",         XL_ColKind_F64, 11, XL_StrKind_None },
  { "m7",         XL_ColKind_F64, 12, XL_StrKind_None },
  { "m8",         XL_ColKind_F64, 13, XL_StrKind_None },
  { "country",    XL_ColKind_Str, 0,  XL_StrKind_Country },
  { "category",   XL_ColKind_Str, 1,  XL_StrKind_Category },
  { "status",     XL_ColKind_Str, 2,  XL_StrKind_Status },
  { "channel",    XL_ColKind_Str, 3,  XL_StrKind_Channel },
  { "session",    XL_ColKind_Str, 4,  XL_StrKind_Session },
};

global XL_Col g_xl_user_cols[] =
{
  { "user_id",        XL_ColKind_U32, 0, XL_StrKind_None },
  { "age",            XL_ColKind_U32, 1, XL_StrKind_None },
  { "signup_year",    XL_ColKind_U32, 2, XL_StrKind_None },
  { "lifetime_value", XL_ColKind_F64, 0, XL_StrKind_None },
  { "segment",        XL_ColKind_Str, 0, XL_StrKind_Segment },
};

global XL_Col g_xl_product_cols[] =
{
  { "product_id", XL_ColKind_U32, 0, XL_StrKind_None },
  { "cost",       XL_ColKind_F64, 0, XL_StrKind_None },
  { "weight",     XL_ColKind_F64, 1, XL_StrKind_None },
  { "category",   XL_ColKind_Str, 0, XL_StrKind_Category },
  { "brand",      XL_ColKind_Str, 1, XL_StrKind_Brand },
};

//~ tec: row generation, deterministic per seed so all three engines load byte identical data

internal void
xl_gen_event(Bench_Rng* rng, U64 index, XL_Row* row)
{
  row->u[0] = (U32)(index + 1);
  row->u[1] = (U32)(bench_rng_next(rng) % XL_NUM_USERS);
  row->u[2] = (U32)(bench_rng_next(rng) % XL_NUM_PRODUCTS);
  row->u[3] = (U32)(bench_rng_next(rng) % 50);
  row->u[4] = (U32)(bench_rng_next(rng) % 2000);
  row->u[5] = (U32)(1600000000ULL + index / 4);
  row->u[6] = (U32)(1 + bench_rng_next(rng) % 20);
  for (U32 k = 0; k < 4; k++)
  {
    row->u[7 + k] = (U32)(bench_rng_next(rng) % 100000);
  }
  
  row->f[0] = (F64)(bench_rng_next(rng) % 501);
  row->f[1] = (F64)(bench_rng_next(rng) % 31);
  row->f[2] = (F64)(bench_rng_next(rng) % 101);
  row->f[3] = (F64)(bench_rng_next(rng) % 10001);
  row->f[4] = (F64)(bench_rng_next(rng) % 301);
  row->f[5] = (F64)(bench_rng_next(rng) % 10000) / 100.0;
  for (U32 m = 0; m < 8; m++)
  {
    row->f[6 + m] = (F64)(bench_rng_next(rng) % 1001);
  }
  
  row->s[0] = (U32)(bench_rng_next(rng) % 200);
  row->s[1] = (U32)(bench_rng_next(rng) % 20);
  row->s[2] = (U32)(bench_rng_next(rng) % 5);
  row->s[3] = (U32)(bench_rng_next(rng) % 8);
  row->s[4] = (U32)(bench_rng_next(rng) % 5000000);
}

internal void
xl_gen_user(Bench_Rng* rng, U64 index, XL_Row* row)
{
  row->u[0] = (U32)index;
  row->u[1] = (U32)(18 + bench_rng_next(rng) % 63);
  row->u[2] = (U32)(2010 + bench_rng_next(rng) % 16);
  row->f[0] = (F64)(bench_rng_next(rng) % 100001);
  row->s[0] = (U32)(bench_rng_next(rng) % 8);
}

internal void
xl_gen_product(Bench_Rng* rng, U64 index, XL_Row* row)
{
  row->u[0] = (U32)index;
  row->f[0] = (F64)(bench_rng_next(rng) % 301);
  row->f[1] = (F64)(bench_rng_next(rng) % 51);
  row->s[0] = (U32)(bench_rng_next(rng) % 20);
  row->s[1] = (U32)(bench_rng_next(rng) % 100);
}

internal String8
xl_render_string(char* buf, U64 buf_size, XL_StrKind kind, U32 value)
{
  int length = 0;
  switch (kind)
  {
    case XL_StrKind_Country:  { length = snprintf(buf, buf_size, "c%03u", value); } break;
    case XL_StrKind_Category: { length = snprintf(buf, buf_size, "cat%02u", value); } break;
    case XL_StrKind_Session:  { length = snprintf(buf, buf_size, "s%07u", value); } break;
    case XL_StrKind_Brand:    { length = snprintf(buf, buf_size, "brand%03u", value); } break;
    case XL_StrKind_Status:   { return str8_cstring(g_xl_status[value]); }
    case XL_StrKind_Channel:  { return str8_cstring(g_xl_channel[value]); }
    case XL_StrKind_Segment:  { return str8_cstring(g_xl_segment[value]); }
    default: break;
  }
  return str8((U8*)buf, (U64)length);
}

//~ tec: loaders

internal char*
xl_cstr(Arena* arena, String8 text)
{
  U8* bytes = push_array(arena, U8, text.size + 1);
  MemoryCopy(bytes, text.str, text.size);
  bytes[text.size] = 0;
  return (char*)bytes;
}

internal CQL_Table*
xl_load_cql(CQL_Database* database, XL_TableSpec* spec)
{
  CQL_Table* table = cql_table_alloc(str8_cstring(spec->name));
  for (U64 c = 0; c < spec->col_count; c++)
  {
    CQL_ColumnType type = CQL_ColumnType_String8;
    if (spec->cols[c].kind == XL_ColKind_U32)
    {
      type = CQL_ColumnType_U32;
    }
    else if (spec->cols[c].kind == XL_ColKind_F64)
    {
      type = CQL_ColumnType_F64;
    }
    cql_table_add_column(table, cql_column_schema_create(str8_cstring(spec->cols[c].name), type));
  }
  cql_database_add_table(database, table);
  
  Bench_Rng rng = { spec->seed };
  XL_Row row = {0};
  void* row_data[XL_MAX_COLS] = {0};
  String8 strings[XL_MAX_COLS] = {0};
  char buffers[XL_MAX_COLS][16] = {0};
  
  for (U64 i = 0; i < spec->row_count; i++)
  {
    spec->gen(&rng, i, &row);
    for (U64 c = 0; c < spec->col_count; c++)
    {
      XL_Col* col = &spec->cols[c];
      if (col->kind == XL_ColKind_U32)
      {
        row_data[c] = &row.u[col->slot];
      }
      else if (col->kind == XL_ColKind_F64)
      {
        row_data[c] = &row.f[col->slot];
      }
      else
      {
        strings[c] = xl_render_string(buffers[c], sizeof(buffers[c]), col->str_kind, row.s[col->slot]);
        row_data[c] = &strings[c];
      }
    }
    cql_table_add_row(table, row_data, NULL);
  }
  return table;
}

internal void
xl_sqlite_run(sqlite3* db, String8 sql)
{
  Temp scratch = scratch_begin(0, 0);
  char* err = NULL;
  if (sqlite3_exec(db, xl_cstr(scratch.arena, sql), NULL, NULL, &err) != SQLITE_OK)
  {
    log_error("sqlite3_exec failed: %s", err ? err : "unknown error");
    sqlite3_free(err);
  }
  scratch_end(scratch);
}

internal void
xl_load_sqlite(sqlite3* db, XL_TableSpec* spec)
{
  Temp scratch = scratch_begin(0, 0);
  
  String8List ddl = {0};
  String8List insert = {0};
  str8_list_pushf(scratch.arena, &ddl, "CREATE TABLE %s (", spec->name);
  str8_list_pushf(scratch.arena, &insert, "INSERT INTO %s VALUES (", spec->name);
  for (U64 c = 0; c < spec->col_count; c++)
  {
    char* sql_type = "TEXT";
    if (spec->cols[c].kind == XL_ColKind_U32)
    {
      sql_type = "INTEGER";
    }
    else if (spec->cols[c].kind == XL_ColKind_F64)
    {
      sql_type = "REAL";
    }
    str8_list_pushf(scratch.arena, &ddl, "%s%s %s", c ? ", " : "", spec->cols[c].name, sql_type);
    str8_list_pushf(scratch.arena, &insert, "%s?", c ? "," : "");
  }
  str8_list_pushf(scratch.arena, &ddl, ");");
  str8_list_pushf(scratch.arena, &insert, ");");
  xl_sqlite_run(db, str8_list_join(scratch.arena, &ddl, 0));
  String8 insert_sql = str8_list_join(scratch.arena, &insert, 0);
  
  xl_sqlite_run(db, str8_lit("BEGIN TRANSACTION;"));
  sqlite3_stmt* stmt = NULL;
  sqlite3_prepare_v2(db, (const char*)insert_sql.str, (int)insert_sql.size, &stmt, NULL);
  
  Bench_Rng rng = { spec->seed };
  XL_Row row = {0};
  char buffer[16] = {0};
  for (U64 i = 0; i < spec->row_count; i++)
  {
    spec->gen(&rng, i, &row);
    for (U64 c = 0; c < spec->col_count; c++)
    {
      XL_Col* col = &spec->cols[c];
      int param = (int)c + 1;
      if (col->kind == XL_ColKind_U32)
      {
        sqlite3_bind_int64(stmt, param, (S64)row.u[col->slot]);
      }
      else if (col->kind == XL_ColKind_F64)
      {
        sqlite3_bind_double(stmt, param, row.f[col->slot]);
      }
      else
      {
        String8 text = xl_render_string(buffer, sizeof(buffer), col->str_kind, row.s[col->slot]);
        sqlite3_bind_text(stmt, param, (const char*)text.str, (int)text.size, SQLITE_TRANSIENT);
      }
    }
    sqlite3_step(stmt);
    sqlite3_reset(stmt);
  }
  sqlite3_finalize(stmt);
  xl_sqlite_run(db, str8_lit("COMMIT;"));
  
  scratch_end(scratch);
}

internal void
xl_load_duckdb(duckdb_connection conn, XL_TableSpec* spec)
{
  Temp scratch = scratch_begin(0, 0);
  
  String8List ddl = {0};
  str8_list_pushf(scratch.arena, &ddl, "CREATE TABLE %s (", spec->name);
  for (U64 c = 0; c < spec->col_count; c++)
  {
    char* sql_type = "VARCHAR";
    if (spec->cols[c].kind == XL_ColKind_U32)
    {
      sql_type = "INTEGER";
    }
    else if (spec->cols[c].kind == XL_ColKind_F64)
    {
      sql_type = "DOUBLE";
    }
    str8_list_pushf(scratch.arena, &ddl, "%s%s %s", c ? ", " : "", spec->cols[c].name, sql_type);
  }
  str8_list_pushf(scratch.arena, &ddl, ");");
  String8 ddl_text = str8_list_join(scratch.arena, &ddl, 0);
  
  duckdb_result result = {0};
  if (duckdb_query(conn, xl_cstr(scratch.arena, ddl_text), &result) != DuckDBSuccess)
  {
    log_error("duckdb_query (CREATE TABLE %s) failed: %s", spec->name, duckdb_result_error(&result));
  }
  duckdb_destroy_result(&result);
  
  duckdb_appender appender = NULL;
  if (duckdb_appender_create(conn, NULL, spec->name, &appender) == DuckDBSuccess)
  {
    Bench_Rng rng = { spec->seed };
    XL_Row row = {0};
    char buffer[16] = {0};
    for (U64 i = 0; i < spec->row_count; i++)
    {
      spec->gen(&rng, i, &row);
      for (U64 c = 0; c < spec->col_count; c++)
      {
        XL_Col* col = &spec->cols[c];
        if (col->kind == XL_ColKind_U32)
        {
          duckdb_append_int32(appender, (S32)row.u[col->slot]);
        }
        else if (col->kind == XL_ColKind_F64)
        {
          duckdb_append_double(appender, row.f[col->slot]);
        }
        else
        {
          String8 text = xl_render_string(buffer, sizeof(buffer), col->str_kind, row.s[col->slot]);
          duckdb_append_varchar_length(appender, (const char*)text.str, text.size);
        }
      }
      duckdb_appender_end_row(appender);
    }
  }
  duckdb_appender_destroy(&appender);
  
  scratch_end(scratch);
}

// tec: one line per column and compression of a duckdb table, the way bench_select_scale prints scale_events
internal void
xl_print_duckdb_storage(Bench_Report* report, duckdb_connection conn, char* table_name, char* label)
{
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT compression, count(DISTINCT column_name), count(*), sum(count) FROM pragma_storage_info('%s') "
           "WHERE segment_type <> 'VALIDITY' GROUP BY ALL ORDER BY ALL;", table_name);
  duckdb_result result = {0};
  if (duckdb_query(conn, sql, &result) != DuckDBSuccess)
  {
    log_error("duckdb storage_info failed: %s", duckdb_result_error(&result));
    duckdb_destroy_result(&result);
    return;
  }
  printf("duckdb storage of %s, %s:\n", table_name, label);
  bench_report_text(report, "duckdb storage of %s, %s:", table_name, label);
  idx_t rows = duckdb_row_count(&result);
  for (idx_t row = 0; row < rows; row++)
  {
    char* compression = duckdb_value_varchar(&result, 0, row);
    printf("  %-14s %4llu columns %8llu segments %14llu rows\n", compression, (U64)duckdb_value_int64(&result, 1, row),
           (U64)duckdb_value_int64(&result, 2, row), (U64)duckdb_value_int64(&result, 3, row));
    bench_report_text(report, "  %s: %llu columns, %llu segments, %llu rows", compression, (U64)duckdb_value_int64(&result, 1, row),
                      (U64)duckdb_value_int64(&result, 2, row), (U64)duckdb_value_int64(&result, 3, row));
    duckdb_free(compression);
  }
  duckdb_destroy_result(&result);
}

// tec: a table built through the appender in an in-memory database is not compressed until a checkpoint
internal void
xl_duckdb_checkpoint(Bench_Report* report, duckdb_connection conn, XL_TableSpec* specs, U64 spec_count)
{
  for (U64 s = 0; s < spec_count; s++)
  {
    xl_print_duckdb_storage(report, conn, specs[s].name, "as loaded");
  }
  U64 start = os_now_microseconds();
  duckdb_result result = {0};
  if (duckdb_query(conn, "CHECKPOINT;", &result) != DuckDBSuccess)
  {
    log_error("duckdb CHECKPOINT failed: %s", duckdb_result_error(&result));
  }
  duckdb_destroy_result(&result);
  F64 seconds = (F64)(os_now_microseconds() - start) / 1000000.0;
  printf("duckdb checkpoint %8.2f s\n", seconds);
  bench_report_text(report, "duckdb tables checkpointed before the timed queries (--duckdb_checkpoint), %.2f s", seconds);
  for (U64 s = 0; s < spec_count; s++)
  {
    xl_print_duckdb_storage(report, conn, specs[s].name, "after CHECKPOINT");
  }
}

//~ tec: query cases

typedef struct XL_Case XL_Case;
struct XL_Case
{
  char* label;
  char* cql_sql;
  char* other_sql;
};

// tec: cql spells substring search as `contains`, sqlite and duckdb use LIKE
global XL_Case g_xl_cases[] =
{
  { "filter: selective 0.1%",
    "SELECT id, user_id, amount FROM events WHERE amount > 9990;", NULL },
  { "filter: half the table, count",
    "SELECT COUNT(*) FROM events WHERE amount > 5000;", NULL },
  { "filter: three predicates",
    "SELECT COUNT(*), SUM(amount) FROM events WHERE region_id = 7 AND status = 'shipped' AND amount >= 1000 AND amount <= 9000;", NULL },
  { "filter: dict string equality",
    "SELECT COUNT(*) FROM events WHERE country = 'c042';", NULL },
  { "filter: high card string search",
    "SELECT COUNT(*) FROM events WHERE session contains '777';",
    "SELECT COUNT(*) FROM events WHERE session LIKE '%777%';" },
  { "filter: wide projection 1%",
    "SELECT * FROM events WHERE amount > 9900;", NULL },
  
  { "agg: global five aggregates",
    "SELECT COUNT(*), SUM(amount), AVG(amount), MIN(score), MAX(score) FROM events;", NULL },
  { "agg: group by region (50)",
    "SELECT region_id, COUNT(*), SUM(amount), AVG(price), MIN(score), MAX(score) FROM events GROUP BY region_id;", NULL },
  { "agg: group by region, narrow measures",
    "SELECT region_id, COUNT(*), SUM(amount), AVG(price), MIN(m1), MAX(m2) FROM events GROUP BY region_id;", NULL },
  { "agg: group by product (10k)",
    "SELECT product_id, COUNT(*), SUM(amount) FROM events GROUP BY product_id;", NULL },
  { "agg: group by user (1M)",
    "SELECT user_id, COUNT(*), SUM(amount) FROM events GROUP BY user_id;", NULL },
  { "agg: two keys (region, category)",
    "SELECT region_id, category, SUM(amount), COUNT(*) FROM events GROUP BY region_id, category;", NULL },
  { "agg: group by product, f64 measures",
    "SELECT product_id, SUM(price), AVG(price), MIN(score), MAX(score) FROM events GROUP BY product_id;", NULL },
  { "agg: group by status (5), f64 measures",
    "SELECT status, SUM(price), AVG(score), MIN(score), MAX(score) FROM events GROUP BY status;", NULL },
  { "agg: group by dict string (200)",
    "SELECT country, COUNT(*), SUM(amount) FROM events GROUP BY country;", NULL },
  { "agg: group by session (4M)",
    "SELECT session, COUNT(*) FROM events GROUP BY session;", NULL },
  { "agg: eight measures by region",
    "SELECT region_id, SUM(m1), SUM(m2), SUM(m3), SUM(m4), SUM(m5), SUM(m6), SUM(m7), SUM(m8) FROM events GROUP BY region_id;", NULL },
  { "agg: filtered group by product",
    "SELECT product_id, SUM(amount) FROM events WHERE region_id < 10 GROUP BY product_id;", NULL },
  { "agg: having over 1M groups",
    "SELECT user_id, SUM(amount) FROM events GROUP BY user_id HAVING SUM(amount) > 80000;", NULL },
  
  { "join: products (10k), by category",
    "SELECT products.category, SUM(events.amount), COUNT(*) FROM events JOIN products ON events.product_id = products.product_id GROUP BY products.category;", NULL },
  { "join: users (1M), by segment",
    "SELECT users.segment, SUM(events.amount), COUNT(*) FROM events JOIN users ON events.user_id = users.user_id GROUP BY users.segment;", NULL },
  { "join: three way, filtered dims",
    "SELECT users.segment, products.brand, SUM(events.amount) FROM events JOIN users ON events.user_id = users.user_id JOIN products ON events.product_id = products.product_id WHERE users.age > 60 AND products.cost > 250 GROUP BY users.segment, products.brand;", NULL },
  { "join: count star, users",
    "SELECT COUNT(*) FROM events JOIN users ON events.user_id = users.user_id;", NULL },
  { "join: 1M row output",
    "SELECT events.id, users.segment, events.amount FROM events JOIN users ON events.user_id = users.user_id WHERE events.amount > 9000;", NULL },
  
  { "topn: 100 by amount",
    "SELECT id, amount FROM events ORDER BY amount DESC, id LIMIT 100;", NULL },
  { "topn: filtered, 1000",
    "SELECT id, amount FROM events WHERE region_id = 3 ORDER BY amount DESC, id LIMIT 1000;", NULL },
  { "topn: over 1M groups",
    "SELECT user_id, SUM(amount) AS total FROM events GROUP BY user_id ORDER BY total DESC, user_id LIMIT 100;", NULL },
  { "sort: 200k rows",
    "SELECT id, amount FROM events WHERE region_id = 3 ORDER BY amount, id;", NULL },
  
  // tec: coverage gaps, composite join keys, distinct counts, string group keys and substring filters at mid and high cardinality
  { "gap: join two keys, count",
    "SELECT COUNT(*) FROM events JOIN users ON events.user_id = users.user_id AND events.region_id = users.age;", NULL },
  { "gap: join two keys, group by segment",
    "SELECT users.segment, COUNT(*), SUM(events.amount) FROM events JOIN users ON events.user_id = users.user_id AND events.region_id = users.age GROUP BY users.segment;", NULL },
  { "gap: distinct users (1M)",
    "SELECT COUNT(*) FROM (SELECT user_id FROM events GROUP BY user_id) AS t;", NULL },
  { "gap: distinct sessions (4M)",
    "SELECT COUNT(*) FROM (SELECT session FROM events GROUP BY session) AS t;", NULL },
  { "gap: group by two strings (4000)",
    "SELECT country, category, COUNT(*), SUM(amount) FROM events GROUP BY country, category;", NULL },
  { "gap: group by string after join",
    "SELECT products.brand, COUNT(*), SUM(events.amount) FROM events JOIN products ON events.product_id = products.product_id GROUP BY products.brand;", NULL },
  { "gap: substring filter, mid card",
    "SELECT COUNT(*) FROM events WHERE category contains 'at1';",
    "SELECT COUNT(*) FROM events WHERE category LIKE '%at1%';" },
  { "gap: substring filter then group",
    "SELECT country, COUNT(*) FROM events WHERE session contains '77' GROUP BY country;",
    "SELECT country, COUNT(*) FROM events WHERE session LIKE '%77%' GROUP BY country;" },
  
  { "window: top 3 per region, 1M rows",
    "SELECT COUNT(*) FROM (SELECT id, ROW_NUMBER() OVER (PARTITION BY region_id ORDER BY amount DESC, id) AS rn FROM events WHERE amount > 9000) AS t WHERE rn <= 3;", NULL },
};

//~ tec: --cache_flush_mb=N reads an N MB GPU buffer before every timed ComputeQL run
// this is so columns are not left in the gpu's cahce
#define XL_CACHE_PROBE_BYTES MB(40)
#define XL_CACHE_PROBE_PASSES 10

typedef struct XL_CacheFlush XL_CacheFlush;
struct XL_CacheFlush
{
  GPU_Kernel* kernel;
  GPU_Buffer* buffer;
  GPU_Buffer* sink;
  U64 bytes;
  U64 flush_count;
};

global XL_CacheFlush g_xl_cache_flush = {0};

internal B32 xl_cache_flush_init(U64 bytes);
internal void xl_cache_flush_release(void);
internal void xl_read_buffer(GPU_Kernel* kernel, GPU_Buffer* buffer, GPU_Buffer* sink, U64 bytes);
internal void xl_cache_flush_run(void);
internal F64 xl_cache_probe_gbps(B32 flush_between);

internal B32
xl_cache_flush_init(U64 bytes)
{
  g_xl_cache_flush.bytes = bytes;
  g_xl_cache_flush.kernel = gpu_kernel_alloc(str8_lit("bandwidth_read"));
  g_xl_cache_flush.buffer = gpu_buffer_alloc(bytes, GPU_BufferFlag_ReadWrite, 0);
  g_xl_cache_flush.sink = gpu_buffer_alloc(16, GPU_BufferFlag_ReadWrite, 0);
  if (!g_xl_cache_flush.kernel || !g_xl_cache_flush.buffer || !g_xl_cache_flush.sink)
  {
    xl_cache_flush_release();
    return 0;
  }
  GPU_Batch* fill = gpu_batch_begin(0, 0);
  gpu_batch_buffer_fill(fill, g_xl_cache_flush.buffer, bytes, 0x5a5a5a5au);
  gpu_batch_end(fill);
  return 1;
}

internal void
xl_cache_flush_release(void)
{
  if (g_xl_cache_flush.kernel)
  {
    gpu_kernel_release(g_xl_cache_flush.kernel);
  }
  if (g_xl_cache_flush.buffer)
  {
    gpu_buffer_release(g_xl_cache_flush.buffer);
  }
  if (g_xl_cache_flush.sink)
  {
    gpu_buffer_release(g_xl_cache_flush.sink);
  }
  MemoryZeroStruct(&g_xl_cache_flush);
}

// tec: one pass of the bandwidth_read kernel over the buffer, 128 bytes per thread
internal void
xl_read_buffer(GPU_Kernel* kernel, GPU_Buffer* buffer, GPU_Buffer* sink, U64 bytes)
{
  U64 thread_count = bytes / 128;
  gpu_kernel_set_arg_buffer(kernel, 0, buffer);
  gpu_kernel_set_arg_buffer(kernel, 3, sink);
  gpu_kernel_set_arg_u64(kernel, 0, thread_count);
  gpu_kernel_set_arg_u64(kernel, 1, 1);
  GPU_Batch* batch = gpu_batch_begin(0, 0);
  gpu_batch_kernel_execute(batch, kernel, (U32)thread_count, 256);
  gpu_batch_end(batch);
}

internal void
xl_cache_flush_run(void)
{
  xl_read_buffer(g_xl_cache_flush.kernel, g_xl_cache_flush.buffer, g_xl_cache_flush.sink, g_xl_cache_flush.bytes);
  g_xl_cache_flush.flush_count += 1;
}

// tec: best read rate of a 40 MB buffer, the size of one 4 byte column of the 10M row table, read again and again (it stays in the cache)
// or with the flush between the passes (it comes from VRAM). the gap shows the flush works
internal F64
xl_cache_probe_gbps(B32 flush_between)
{
  GPU_Buffer* probe = gpu_buffer_alloc(XL_CACHE_PROBE_BYTES, GPU_BufferFlag_ReadWrite, 0);
  if (!probe)
  {
    return 0.0;
  }
  GPU_Batch* fill = gpu_batch_begin(0, 0);
  gpu_batch_buffer_fill(fill, probe, XL_CACHE_PROBE_BYTES, 0x3c3c3c3cu);
  gpu_batch_end(fill);
  
  F64 best_gbps = 0.0;
  for (U32 pass = 0; pass < XL_CACHE_PROBE_PASSES; pass++)
  {
    if (flush_between)
    {
      xl_cache_flush_run();
    }
    xl_read_buffer(g_xl_cache_flush.kernel, probe, g_xl_cache_flush.sink, XL_CACHE_PROBE_BYTES);
    U64 microseconds = gpu_get_executed_kernel_time_microseconds();
    if (pass > 0 && microseconds > 0)
    {
      F64 gbps = (F64)XL_CACHE_PROBE_BYTES / 1000.0 / (F64)microseconds;
      best_gbps = Max(best_gbps, gbps);
    }
  }
  gpu_buffer_release(probe);
  return best_gbps;
}

internal void
xl_print_load(Bench_Report* report, char* engine, char* table, U64 rows, U64 start_us)
{
  F64 seconds = (F64)(os_now_microseconds() - start_us) / 1000000.0;
  printf("load %-7s %-9s %10llu rows  %8.2f s  (%.2f M rows/s)\n", engine, table, rows, seconds, (F64)rows / seconds / 1000000.0);
  bench_report_text(report, "load %s %s: %llu rows in %.2f s (%.2f M rows/s)", engine, table, rows, seconds, (F64)rows / seconds / 1000000.0);
}

internal void
entry_point(CmdLine* cmdline)
{
  ProfBeginCapture();
  ProfBeginFunction();
  
  log_alloc();
  
  U64 event_rows = 10000000;
  if (cmd_line_has_argument(cmdline, str8_lit("rows")))
  {
    event_rows = u64_from_str8(cmd_line_string(cmdline, str8_lit("rows")), 10);
  }
  B32 run_sqlite = !cmd_line_has_flag(cmdline, str8_lit("no_sqlite"));
  B32 run_duckdb = !cmd_line_has_flag(cmdline, str8_lit("no_duckdb"));
  U64 duckdb_threads = 0;
  if (cmd_line_has_argument(cmdline, str8_lit("duckdb_threads")))
  {
    duckdb_threads = u64_from_str8(cmd_line_string(cmdline, str8_lit("duckdb_threads")), 10);
  }
  String8 only = cmd_line_string(cmdline, str8_lit("only"));
  B32 explain = cmd_line_has_flag(cmdline, str8_lit("explain"));
  // tec: --profile prints the GPU dispatch time of every query after its timed runs
  B32 profile = cmd_line_has_flag(cmdline, str8_lit("profile"));
  // tec: --dispatches times every dispatch, which serializes them, so the times of such a run are not for reporting
  B32 dispatches = cmd_line_has_flag(cmdline, str8_lit("dispatches"));
  g_bench_print_samples = cmd_line_has_flag(cmdline, str8_lit("samples"));
  // tec: --setting=A:1,B:2 loads each comma separated setting
  String8List setting_list = cmd_line_strings(cmdline, str8_lit("setting"));
  for (String8Node* setting_node = setting_list.first; setting_node; setting_node = setting_node->next)
  {
    settings_load_from_string(setting_node->string);
  }
  
  U64 t0 = os_now_microseconds();
  cql_init();
  gpu_init();
  qk_init();
  U64 t1 = os_now_microseconds();
  printf("engine startup (cql_init + gpu_init, one-time): %.4f ms\n", (F64)(t1 - t0) / 1000.0);
  
  Arena* arena = arena_alloc(.reserve_size = GB(2), .commit_size = MB(64));
  
  Bench_Report* report = bench_report_alloc(arena, "compute_ql vs sqlite vs duckdb - large scale suite");
  bench_report_text(report, "engine startup (cql_init + gpu_init, one-time): %.4f ms", (F64)(t1 - t0) / 1000.0);
  bench_report_text(report, "events: %llu rows, %u columns; users: %u rows; products: %u rows; %u timed runs per query",
                    event_rows, (U32)ArrayCount(g_xl_event_cols), (U32)XL_NUM_USERS, (U32)XL_NUM_PRODUCTS, (U32)BENCH_TIMED_RUNS);
  
  U64 cache_flush_mb = 0;
  if (cmd_line_has_argument(cmdline, str8_lit("cache_flush_mb")))
  {
    cache_flush_mb = u64_from_str8(cmd_line_string(cmdline, str8_lit("cache_flush_mb")), 10);
  }
  if (cache_flush_mb > 0)
  {
    if (xl_cache_flush_init(MB(cache_flush_mb)))
    {
      g_bench_cql_before_timed_run = xl_cache_flush_run;
      F64 resident_gbps = xl_cache_probe_gbps(0);
      F64 flushed_gbps = xl_cache_probe_gbps(1);
      g_xl_cache_flush.flush_count = 0;
      printf("cache flush: %llu MB read before every timed cql run; a 40 MB buffer reads at %.1f GB/s read back to back, %.1f GB/s with the flush between reads\n",
             cache_flush_mb, resident_gbps, flushed_gbps);
      bench_report_text(report, "cache flush: %llu MB read before every timed cql run (--cache_flush_mb); a 40 MB buffer reads at %.1f GB/s read back to back, %.1f GB/s with the flush between reads",
                        cache_flush_mb, resident_gbps, flushed_gbps);
    }
    else
    {
      printf("cache flush: could not allocate %llu MB, running without it\n", cache_flush_mb);
      bench_report_warn(report, "--cache_flush_mb=%llu could not allocate its buffer, the run has no cache flush", cache_flush_mb);
    }
  }
  
  XL_TableSpec specs[3] =
  {
    { "events",   g_xl_event_cols,   ArrayCount(g_xl_event_cols),   xl_gen_event,   event_rows,      0xE7E47500ULL },
    { "users",    g_xl_user_cols,    ArrayCount(g_xl_user_cols),    xl_gen_user,    XL_NUM_USERS,    0x05E45ULL },
    { "products", g_xl_product_cols, ArrayCount(g_xl_product_cols), xl_gen_product, XL_NUM_PRODUCTS, 0x960D0C7ULL },
  };
  
  bench_report_section(report, "load");
  
  CQL_Database* database = cql_database_alloc(str8_lit("xlarge_db"));
  cql_add_database(database);
  for (U64 s = 0; s < ArrayCount(specs); s++)
  {
    U64 start = os_now_microseconds();
    xl_load_cql(database, &specs[s]);
    xl_print_load(report, "cql", specs[s].name, specs[s].row_count, start);
  }
  
  sqlite3* sqlite_db = NULL;
  if (run_sqlite)
  {
    sqlite3_open(":memory:", &sqlite_db);
    for (U64 s = 0; s < ArrayCount(specs); s++)
    {
      U64 start = os_now_microseconds();
      xl_load_sqlite(sqlite_db, &specs[s]);
      xl_print_load(report, "sqlite", specs[s].name, specs[s].row_count, start);
    }
  }
  
  duckdb_database duckdb_db = NULL;
  duckdb_connection duckdb_conn = NULL;
  if (run_duckdb)
  {
    duckdb_open(NULL, &duckdb_db);
    duckdb_connect(duckdb_db, &duckdb_conn);
    for (U64 s = 0; s < ArrayCount(specs); s++)
    {
      U64 start = os_now_microseconds();
      xl_load_duckdb(duckdb_conn, &specs[s]);
      xl_print_load(report, "duckdb", specs[s].name, specs[s].row_count, start);
    }
    if (duckdb_threads > 0)
    {
      char threads_sql[64];
      snprintf(threads_sql, sizeof(threads_sql), "SET threads = %llu;", duckdb_threads);
      duckdb_result threads_result = {0};
      if (duckdb_query(duckdb_conn, threads_sql, &threads_result) != DuckDBSuccess)
      {
        log_error("duckdb '%s' failed: %s", threads_sql, duckdb_result_error(&threads_result));
      }
      duckdb_destroy_result(&threads_result);
      bench_report_text(report, "duckdb runs with %llu threads (--duckdb_threads)", duckdb_threads);
    }
    if (cmd_line_has_flag(cmdline, str8_lit("duckdb_checkpoint")))
    {
      xl_duckdb_checkpoint(report, duckdb_conn, specs, ArrayCount(specs));
    }
  }
  
  bench_report_section(report, "large scale queries (%llu event rows)", event_rows);
  bench_print_table_header(report, "large scale");
  
  for (U64 i = 0; i < ArrayCount(g_xl_cases); i++)
  {
    XL_Case* test_case = &g_xl_cases[i];
    String8 label = str8_cstring(test_case->label);
    if (only.size > 0 && str8_find_needle(label, 0, only, 0) >= label.size)
    {
      continue;
    }
    String8 cql_sql = str8_cstring(test_case->cql_sql);
    String8 other_sql = str8_cstring(test_case->other_sql ? test_case->other_sql : test_case->cql_sql);
    
    // tec: the first execution, with the resident chunks cleared, before any warm-up of this query
    if (dispatches)
    {
      g_gpu_kernel_profile.enabled = 1;
      gpu_kernel_profile_reset();
    }
    Bench_ColdRun cql_cold = bench_cql_cold_run(database, cql_sql, 1);
    U64 cql_rows = 0, cql_checksum = 0;
    gpu_kernel_log_reset();
    Bench_Stats cql_stats = bench_run_cql_query(database, cql_sql, &cql_rows, &cql_checksum);
    if (profile)
    {
      bench_profile_cql(database, label, cql_sql);
    }
    bench_print_table_row(report, label, "cql", cql_rows, cql_checksum, &cql_stats);
    {
      // tec: uses are summed over the warmup and timed runs
      Temp kernel_scratch = scratch_begin(0, 0);
      String8 kernels = bench_kernel_log_string(kernel_scratch.arena);
      printf("  kernels: %.*s\n", str8_varg(kernels));
      scratch_end(kernel_scratch);
    }
    if (dispatches)
    {
      bench_print_dispatches();
      g_gpu_kernel_profile.enabled = 0;
    }
    
    if (explain)
    {
      Arena* explain_arena = arena_alloc(.reserve_size = GB(1), .commit_size = MB(4));
      String8 explain_sql = push_str8f(explain_arena, "EXPLAIN ANALYZE %.*s", str8_varg(cql_sql));
      APP_QueryResult explain_result = app_execute_query_capture(explain_arena, explain_sql, &database, NULL);
      printf("%.*s\n", str8_varg(explain_result.output_text));
      arena_release(explain_arena);
    }
    
    if (run_sqlite)
    {
      U64 rows = 0, checksum = 0;
      Bench_Stats stats = bench_run_sqlite_query(sqlite_db, other_sql, &rows, &checksum);
      bench_print_table_row(report, label, "sqlite", rows, checksum, &stats);
      bench_check_match(report, label, "cql", cql_rows, cql_checksum, "sqlite", rows, checksum);
    }
    
    if (run_duckdb)
    {
      U64 rows = 0, checksum = 0;
      Bench_ColdRun duckdb_cold = bench_duckdb_cold_run(duckdb_conn, other_sql);
      bench_print_cold_pair(label, &cql_cold, &duckdb_cold);
      Bench_Stats stats = bench_run_duckdb_query(duckdb_conn, other_sql, &rows, &checksum);
      bench_print_table_row(report, label, "duckdb", rows, checksum, &stats);
      bench_check_match(report, label, "cql", cql_rows, cql_checksum, "duckdb", rows, checksum);
    }
    fflush(stdout);
  }
  
  if (run_sqlite)
  {
    sqlite3_close(sqlite_db);
  }
  if (run_duckdb)
  {
    duckdb_disconnect(&duckdb_conn);
    duckdb_close(&duckdb_db);
  }
  
  if (!os_file_path_exists(str8_lit("bench_reports/")))
  {
    os_make_directory(str8_lit("bench_reports/"));
  }
  if (g_xl_cache_flush.flush_count > 0)
  {
    printf("cache flush: ran %llu times\n", g_xl_cache_flush.flush_count);
  }
  xl_cache_flush_release();
  g_bench_cql_before_timed_run = 0;
  bench_report_write(report, str8_lit("bench_reports/xlarge_report.md"));
  
  arena_release(arena);
  
  log_release();
  
  ProfEnd();
  ProfEndCapture();
}
