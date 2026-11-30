// compute_ql: comparisons of an F32 column with literals that a 32 bit float can and can not hold, on every scan path, against DuckDB
// DuckDB runs each predicate three ways: the literal as written, cast to DOUBLE and cast to FLOAT. a path fails when it disagrees with the CPU scan of the engine,
// the difference from DuckDB is reported and is not a failure. the second table also holds NaN and the infinities
// --rows=N sets the table size
#define BUILD_ENTRY_DEFINING_UNIT 1
#define BUILD_CONSOLE_INTERFACE 1
#define PROFILE_CUSTOM 1
#define ARENA_FREE_LIST 1
#define GPU_MAX_BUFFER_SIZE GB(2)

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

#define FE_DUCK_FORMS 3
#define FE_SETTING_COUNT 7

typedef struct FE_Path FE_Path;
struct FE_Path
{
  char* name;
  char* settings[FE_SETTING_COUNT];
};

// tec: the first path is the CPU scan, the others are checked against it
global FE_Path g_fe_paths[] =
{
  { "cpu",         { "QE_PERQUERY_KERNELS:0", "QE_SCAN_SIMPLE_KERNEL:0", "QE_SCAN_INTERPRETER:0", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:0", "QE_FUSE_COUNT_SPEC:0" } },
  { "interpreter", { "QE_PERQUERY_KERNELS:0", "QE_SCAN_SIMPLE_KERNEL:0", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:0", "QE_FUSE_COUNT_SPEC:0" } },
  { "typed",       { "QE_PERQUERY_KERNELS:0", "QE_SCAN_SIMPLE_KERNEL:0", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:1", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:0", "QE_FUSE_COUNT_SPEC:0" } },
  { "scan_simple", { "QE_PERQUERY_KERNELS:0", "QE_SCAN_SIMPLE_KERNEL:1", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:0", "QE_FUSE_COUNT_SPEC:0" } },
  { "filter_spec", { "QE_PERQUERY_KERNELS:0", "QE_SCAN_SIMPLE_KERNEL:0", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:6", "QE_FUSE_AGGREGATE:0", "QE_FUSE_COUNT_SPEC:0" } },
  { "generated",   { "QE_PERQUERY_KERNELS:2", "QE_SCAN_SIMPLE_KERNEL:1", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:0", "QE_FUSE_COUNT_SPEC:0" } },
  { "fused",       { "QE_PERQUERY_KERNELS:2", "QE_SCAN_SIMPLE_KERNEL:1", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:1", "QE_FUSE_COUNT_SPEC:0" } },
  { "count_spec",  { "QE_PERQUERY_KERNELS:2", "QE_SCAN_SIMPLE_KERNEL:1", "QE_SCAN_INTERPRETER:1", "QE_SCAN_TYPED_INTERP:0", "QE_SCAN_FILTER_SPEC:0", "QE_FUSE_AGGREGATE:1", "QE_FUSE_COUNT_SPEC:1" } },
};

typedef struct FE_Predicate FE_Predicate;
struct FE_Predicate
{
  char* op;
  char* literal;
};

global char* g_fe_literals[] =
{
  "0.1",
  "0.100000001490116119384765625",
  "0.5",
  "0.3333333333333333",
  "0.3333333432674408",
  "0.7",
  "16777216",
  "16777217",
  "0",
  "100.25",
  "340282346638528859811704183484516925440",
  "1000000000000000000000000000000000000000",
  "0.000000000000000000000000000000000000000000001401298464324817",
  "-1.5",
};

global char* g_fe_ops[] = { "=", "!=", "<", "<=", ">", ">=" };

// tec: values on both sides of the literals, the second group only goes into the table with the special values
global F32 g_fe_values[] =
{
  0.1f, 0.5f, 1.0f / 3.0f, 0.7f, 0.0f, -0.0f, 16777216.0f, 16777218.0f, 100.25f, -1.5f, 1.0f, 3.402823466e38f, -3.402823466e38f, 1.401298464324817e-45f, 0.0999999940395355224609375f, 0.10000000894069671630859375f,
};

#define FE_SPECIAL_COUNT 3

internal U64
fe_run_cql(CQL_Database* database, String8 sql)
{
  Temp scratch = scratch_begin(0, 0);
  Arena* arena = scratch.arena;
  SQL_TokenizeResult tok = sql_tokenize_from_text(arena, sql);
  SQL_Node* ast = sql_parse(arena, tok.tokens, tok.count, sql);
  IR_Query* ir_query = ir_generate_from_ast(arena, ast);
  IR_Node* select_node = ir_query->execution_nodes;
  U64 temp_mark = database->temp_table_count;
  PLAN_ExecResult result = plan_run_select(arena, database, select_node, NULL);
  U64 count = max_U64;
  if (result.is_materialized && result.materialized.count > 0 && result.materialized.column_count > 0)
  {
    count = (U64)result.materialized.columns[0].numeric_values[0];
  }
  cql_database_release_temp_tables_from(database, temp_mark);
  scratch_end(scratch);
  return count;
}

internal U64
fe_run_duckdb(duckdb_connection conn, String8 sql)
{
  U64 count = max_U64;
  duckdb_result result = {0};
  if (duckdb_query(conn, (const char*)sql.str, &result) == DuckDBSuccess)
  {
    count = (U64)duckdb_value_int64(&result, 0, 0);
  }
  duckdb_destroy_result(&result);
  return count;
}

internal void
fe_load(CQL_Database* database, duckdb_connection conn, String8 name, U64 row_count, B32 specials)
{
  CQL_Table* table = cql_table_alloc(name);
  cql_table_add_column(table, cql_column_schema_create(str8_lit("x"), CQL_ColumnType_F32));
  cql_database_add_table(database, table);
  F32* x = (F32*)cql_column_alloc_fixed_rows(table->columns[0], row_count);

  F32 infinity = (F32)HUGE_VAL;
  F32 special_values[FE_SPECIAL_COUNT] = { infinity - infinity, infinity, -infinity };
  U64 value_count = ArrayCount(g_fe_values);
  U64 total = value_count + (specials ? FE_SPECIAL_COUNT : 0);
  for (U64 row = 0; row < row_count; row++)
  {
    U64 pick = row % total;
    x[row] = pick < value_count ? g_fe_values[pick] : special_values[pick - value_count];
  }
  table->row_count = row_count;

  Temp scratch = scratch_begin(0, 0);
  String8 create = push_str8f(scratch.arena, "CREATE TABLE %.*s (x FLOAT);", str8_varg(name));
  duckdb_result result = {0};
  duckdb_query(conn, (const char*)create.str, &result);
  duckdb_destroy_result(&result);
  String8 name_copy = push_str8_copy(scratch.arena, name);
  duckdb_appender appender = NULL;
  if (duckdb_appender_create(conn, NULL, (const char*)name_copy.str, &appender) == DuckDBSuccess)
  {
    for (U64 row = 0; row < row_count; row++)
    {
      duckdb_append_float(appender, x[row]);
      duckdb_appender_end_row(appender);
    }
  }
  duckdb_appender_destroy(&appender);
  scratch_end(scratch);
}

internal void
entry_point(CmdLine* cmdline)
{
  ProfBeginCapture();
  ProfBeginFunction();
  log_alloc();

  U64 row_count = 1 << 20;
  if (cmd_line_has_argument(cmdline, str8_lit("rows")))
  {
    row_count = u64_from_str8(cmd_line_string(cmdline, str8_lit("rows")), 10);
  }
  cql_init();
  gpu_init();
  qk_init();

  Arena* arena = arena_alloc(.reserve_size = GB(1), .commit_size = MB(64));
  CQL_Database* database = cql_database_alloc(str8_lit("fe_db"));
  cql_add_database(database);
  duckdb_database duck_db = NULL;
  duckdb_connection conn = NULL;
  duckdb_open(NULL, &duck_db);
  duckdb_connect(duck_db, &conn);

  char* tables[] = { "finite", "special" };
  fe_load(database, conn, str8_lit("finite"), row_count, 0);
  fe_load(database, conn, str8_lit("special"), row_count, 1);

  Bench_Report* report = bench_report_alloc(arena, "compute_ql F32 comparisons against DuckDB");
  bench_report_text(report, "%llu rows per table, one F32 column. counts of matching rows; the engine paths are checked against the CPU scan", row_count);
  bench_report_section(report, "counts");
  bench_report_row_begin(report);
  bench_report_cellf(report, "table");
  bench_report_cellf(report, "predicate");
  bench_report_cellf(report, "duckdb as written");
  bench_report_cellf(report, "duckdb double");
  bench_report_cellf(report, "duckdb float");
  for (U32 p = 0; p < ArrayCount(g_fe_paths); p++)
  {
    bench_report_cellf(report, "%s", g_fe_paths[p].name);
  }
  bench_report_table_header_end(report);

  char* casts[FE_DUCK_FORMS] = { "", "::DOUBLE", "::FLOAT" };
  char* form_names[FE_DUCK_FORMS] = { "as written", "double", "float" };
  U64 path_failures = 0;
  String8List path_kernels[ArrayCount(g_fe_paths)] = {0};
  for (U32 t = 0; t < ArrayCount(tables); t++)
  {
    U64 total = 0;
    U64 differs[FE_DUCK_FORMS] = {0};
    for (U32 l = 0; l < ArrayCount(g_fe_literals); l++)
    {
      for (U32 o = 0; o < ArrayCount(g_fe_ops); o++)
      {
        String8 predicate = push_str8f(arena, "x %s %s", g_fe_ops[o], g_fe_literals[l]);
        String8 sql = push_str8f(arena, "SELECT COUNT(*) FROM %s WHERE %.*s;", tables[t], str8_varg(predicate));
        U64 counts[ArrayCount(g_fe_paths)] = {0};
        for (U32 p = 0; p < ArrayCount(g_fe_paths); p++)
        {
          for (U32 s = 0; s < FE_SETTING_COUNT; s++)
          {
            settings_load_from_string(str8_cstring(g_fe_paths[p].settings[s]));
          }
          gpu_kernel_log_reset();
          counts[p] = fe_run_cql(database, sql);
          // tec: the kernels of a less than comparison show which path each configuration took
          if (t == 0 && l == 0 && o == 2)
          {
            str8_list_push(arena, &path_kernels[p], bench_kernel_log_string(arena));
          }
          if (counts[p] != counts[0])
          {
            path_failures += 1;
            printf("PATH DIFFERS %s, %.*s: %s %llu, cpu %llu\n", tables[t], str8_varg(predicate), g_fe_paths[p].name, counts[p], counts[0]);
          }
        }

        U64 duck[FE_DUCK_FORMS] = {0};
        for (U32 f = 0; f < FE_DUCK_FORMS; f++)
        {
          String8 duck_sql = push_str8f(arena, "SELECT COUNT(*) FROM %s WHERE x %s '%s'%s;", tables[t], g_fe_ops[o], g_fe_literals[l], casts[f]);
          if (f == 0)
          {
            duck_sql = sql;
          }
          duck[f] = fe_run_duckdb(conn, duck_sql);
          differs[f] += duck[f] != counts[0];
        }
        total += 1;
        if (duck[0] != counts[0])
        {
          printf("duckdb differs, %-8s %-40.*s engine %8llu  as written %8llu  double %8llu  float %8llu\n", tables[t], str8_varg(predicate), counts[0], duck[0], duck[1], duck[2]);
        }

        bench_report_row_begin(report);
        bench_report_cellf(report, "%s", tables[t]);
        bench_report_cellf(report, "%.*s", str8_varg(predicate));
        for (U32 f = 0; f < FE_DUCK_FORMS; f++)
        {
          bench_report_cellf(report, "%llu", duck[f]);
        }
        for (U32 p = 0; p < ArrayCount(g_fe_paths); p++)
        {
          bench_report_cellf(report, "%llu", counts[p]);
        }
        bench_report_row_end(report);
      }
    }
    for (U32 f = 0; f < FE_DUCK_FORMS; f++)
    {
      printf("table %s: the engine differs from DuckDB (%s) on %llu of %llu predicates\n", tables[t], form_names[f], differs[f], total);
      bench_report_text(report, "table %s: the engine differs from DuckDB (%s) on %llu of %llu predicates", tables[t], form_names[f], differs[f], total);
    }
  }

  for (U32 p = 0; p < ArrayCount(g_fe_paths); p++)
  {
    String8 kernels = str8_list_join(arena, &path_kernels[p], 0);
    printf("kernels of path %-12s [%.*s]\n", g_fe_paths[p].name, str8_varg(kernels));
    bench_report_text(report, "kernels of path %s for x < 0.1: %.*s", g_fe_paths[p].name, str8_varg(kernels));
  }
  printf("%llu path disagreements\n", path_failures);
  if (!os_file_path_exists(str8_lit("bench_reports/")))
  {
    os_make_directory(str8_lit("bench_reports/"));
  }
  bench_report_write(report, str8_lit("bench_reports/f32_equality_report.md"));

  duckdb_disconnect(&conn);
  duckdb_close(&duck_db);
  arena_release(arena);
  log_release();
  ProfEnd();
  ProfEndCapture();
  if (path_failures > 0)
  {
    exit(1);
  }
}
