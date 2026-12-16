// compute_ql vs duckdb: joins, IN subqueries and aggregates over numeric and string columns that hold NULLs
#define BUILD_ENTRY_DEFINING_UNIT 1
#define BUILD_CONSOLE_INTERFACE 1
#define PROFILE_CUSTOM 1
#define ARENA_FREE_LIST 1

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

#define NKEY_DIM_ROWS 2000
#define NKEY_FACT_NULL_EVERY 7
#define NKEY_DIM_NULL_EVERY 11

typedef struct NKey_Case NKey_Case;
struct NKey_Case
{
  char* label;
  char* sql;
  B32 known_gap;
};

// tec: a column marked nullable has a NULL every so many rows, key 0 stays a real key so a NULL stored as 0 would match it
global NKey_Case g_nkey_cases[] =
{
  { "join, NULL fact key",           "SELECT f.id FROM f JOIN dnn ON f.k = dnn.k;", 0 },
  { "join, NULL dim key",            "SELECT fnn.id FROM fnn JOIN d ON fnn.k = d.k;", 0 },
  { "join, NULL keys both sides",    "SELECT f.id FROM f JOIN d ON f.k = d.k;", 0 },
  { "join count, NULL fact key",     "SELECT COUNT(*) FROM f JOIN dnn ON f.k = dnn.k;", 0 },
  { "join count, NULL dim key",      "SELECT COUNT(*) FROM fnn JOIN d ON fnn.k = d.k;", 0 },
  { "join count, NULL both sides",   "SELECT COUNT(*) FROM f JOIN d ON f.k = d.k;", 0 },
  { "join sum, NULL fact key",       "SELECT COUNT(*), SUM(f.v) FROM f JOIN dnn ON f.k = dnn.k;", 0 },
  { "join sum, NULL dim key",        "SELECT COUNT(*), SUM(fnn.v) FROM fnn JOIN d ON fnn.k = d.k;", 0 },
  { "join group, NULL fact key",     "SELECT dnn.g, COUNT(*), SUM(f.v) FROM f JOIN dnn ON f.k = dnn.k GROUP BY dnn.g;", 0 },
  { "join group, NULL dim key",      "SELECT d.g, COUNT(*), SUM(fnn.v) FROM fnn JOIN d ON fnn.k = d.k GROUP BY d.g;", 0 },
  { "join, filtered dim",            "SELECT f.id FROM f JOIN d ON f.k = d.k WHERE d.w < 500;", 0 },
  { "join, filtered fact",           "SELECT f.id FROM f JOIN d ON f.k = d.k WHERE f.v < 500;", 0 },
  { "left join, NULL fact key",      "SELECT f.id FROM f LEFT JOIN dnn ON f.k = dnn.k;", 0 },
  { "left join count, NULL both",    "SELECT COUNT(*) FROM f LEFT JOIN d ON f.k = d.k;", 0 },
  { "join two keys, NULL both",      "SELECT f.id FROM f JOIN d ON f.k = d.k AND f.g = d.g;", 0 },
  { "join second key NULL",          "SELECT fnn.id FROM fnn JOIN d ON fnn.g = d.g AND fnn.k = d.k;", 0 },
  { "join string key, NULL both",    "SELECT COUNT(*) FROM f JOIN d ON f.s = d.s;", 0 },
  { "join string key, NULL fact",    "SELECT f.id FROM f JOIN dnn ON f.s = dnn.s;", 0 },
  { "IN, NULL left key",             "SELECT id FROM f WHERE k IN (SELECT k FROM dnn WHERE w < 500);", 0 },
  { "IN, NULL in subquery",          "SELECT id FROM fnn WHERE k IN (SELECT k FROM d WHERE w < 500);", 0 },
  { "NOT IN, NULL left key",         "SELECT id FROM f WHERE k NOT IN (SELECT k FROM dnn WHERE w < 500);", 0 },
  { "NOT IN, NULL in subquery",      "SELECT id FROM fnn WHERE k NOT IN (SELECT k FROM d WHERE w < 500);", 0 },
  { "filter on NULL column",         "SELECT id FROM f WHERE k < 100;", 0 },
  { "count star, filter",            "SELECT COUNT(*) FROM f WHERE v < 500;", 0 },
  { "sum of non NULL column",        "SELECT SUM(v) FROM f;", 0 },
  { "group by non NULL column",      "SELECT g, COUNT(*), SUM(v) FROM f GROUP BY g;", 0 },
  { "COUNT(col) over NULLs",         "SELECT COUNT(k) FROM f;", 1 },
  { "COUNT(col) over NULLs, filter", "SELECT COUNT(k) FROM f WHERE v < 500;", 1 },
  { "SUM over NULLs",                "SELECT SUM(k) FROM f;", 1 },
  { "GROUP BY NULL column",          "SELECT k, COUNT(*) FROM f GROUP BY k;", 1 },
  { "ORDER BY NULL column",          "SELECT id FROM f ORDER BY k, id LIMIT 100;", 0 },
  { "ORDER BY NULL descending",      "SELECT id FROM f ORDER BY k DESC, id LIMIT 100;", 0 },
  { "ORDER BY NULL, second key",     "SELECT id FROM f ORDER BY g, k DESC, id LIMIT 100;", 0 },
  { "ORDER BY NULL string",          "SELECT id FROM f ORDER BY s, id LIMIT 100;", 0 },
  { "ORDER BY NULL, tail",           "SELECT id FROM f ORDER BY k, id LIMIT 100 OFFSET 4000;", 0 },
  { "ORDER BY NULL, filtered",       "SELECT id FROM f WHERE v < 3 ORDER BY k, id;", 0 },
  { "ORDER BY left joined key",      "SELECT fnn.id FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100 ORDER BY dnn.k, fnn.id LIMIT 100;", 0 },
  { "ORDER BY left joined, desc",    "SELECT fnn.id FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100 ORDER BY dnn.k DESC, fnn.id LIMIT 100;", 0 },
  { "distinct IN, NULL both",        "SELECT id FROM f WHERE k IN (SELECT k FROM d);", 0 },
  { "IN holding key 0, NULL left",   "SELECT id FROM f WHERE k IN (SELECT k FROM dnn WHERE k < 100);", 0 },
  { "NOT IN without key 0",          "SELECT id FROM f WHERE k NOT IN (SELECT k FROM dnn WHERE k > 0 AND k < 100);", 0 },
  { "join after left join",          "SELECT fnn.id FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row JOIN d ON dnn.k = d.k;", 0 },
  { "join count after left join",    "SELECT COUNT(*) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row JOIN d ON dnn.k = d.k;", 0 },
  { "left join after left join",     "SELECT fnn.id FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row LEFT JOIN d ON dnn.k = d.k;", 0 },
  { "IN on a left joined key",       "SELECT fnn.id FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row WHERE dnn.k IN (SELECT k FROM dnn WHERE k < 100);", 0 },
  { "join key 0 only",               "SELECT f.id FROM f JOIN d ON f.k = d.k WHERE d.k < 1;", 0 },
  { "join, all dim rows filtered",   "SELECT f.id FROM f JOIN d ON f.k = d.k WHERE d.w > 100000;", 0 },
  { "left join, all dim filtered",   "SELECT f.id FROM f LEFT JOIN d ON f.k = d.k AND d.w > 100000;", 0 },
  { "COUNT of left joined column",   "SELECT COUNT(dnn.k) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row;", 0 },
  { "sum of left joined column",     "SELECT SUM(dnn.k) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row;", 0 },
  { "COUNT left joined, unmatched",  "SELECT COUNT(*), COUNT(dnn.k), COUNT(fnn.v) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100;", 0 },
  { "aggregates left joined",        "SELECT SUM(dnn.w), MIN(dnn.w), MAX(dnn.w), AVG(dnn.w) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w > 500;", 0 },
  { "group left, count right",       "SELECT fnn.g, COUNT(*), COUNT(dnn.k), SUM(dnn.w), MIN(dnn.w) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100 GROUP BY fnn.g;", 0 },
  { "group id, NULL aggregate",      "SELECT fnn.v, COUNT(dnn.k), MIN(dnn.w) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100 GROUP BY fnn.v;", 0 },
  { "count star, left join",         "SELECT COUNT(*) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100;", 0 },
  { "GROUP BY left joined column",   "SELECT dnn.g, COUNT(*) FROM fnn LEFT JOIN dnn ON fnn.v = dnn.row AND dnn.w < 100 GROUP BY dnn.g;", 1 },
  { "window order by NULL column",   "SELECT id, ROW_NUMBER() OVER (ORDER BY k, id) FROM f WHERE v < 20;", 0 },
  { "window order by NULL, desc",    "SELECT id, ROW_NUMBER() OVER (ORDER BY k DESC, id) FROM f WHERE v < 20;", 0 },
};

internal void
nkey_write_csv(String8 path, U64 row_count, U64 null_every, B32 nullable, B32 is_dim)
{
  Temp scratch = scratch_begin(0, 0);
  String8List lines = {0};
  str8_list_pushf(scratch.arena, &lines, "%s,k,g,%s,s\n", is_dim ? "row" : "id", is_dim ? "w" : "v");
  Bench_Rng rng = {0xA11CE5EEDULL + row_count + nullable};
  for (U64 i = 0; i < row_count; i++)
  {
    U64 key = is_dim ? i : bench_rng_next(&rng) % NKEY_DIM_ROWS;
    U64 group = key % 5;
    U64 value = bench_rng_next(&rng) % 1000;
    B32 is_null = nullable && (i % null_every) == 3;
    if (is_null)
    {
      // tec: an empty CSV field is a NULL
      str8_list_pushf(scratch.arena, &lines, "%llu,,%llu,%llu,\n", i + 1, group, value);
    }
    else
    {
      str8_list_pushf(scratch.arena, &lines, "%llu,%llu,%llu,%llu,name_%llu\n", i + 1, key, group, value, key);
    }
  }
  String8 content = str8_list_join(scratch.arena, &lines, 0);
  OS_Handle file = os_file_open(OS_AccessFlag_Write, path);
  if (!os_handle_match(file, os_handle_zero()))
  {
    os_file_write(file, r1u64(0, content.size), content.str);
    os_file_close(file);
  }
  scratch_end(scratch);
}

internal void
nkey_load_table(Arena* arena, CQL_Database* database, duckdb_connection duckdb_conn, char* name, U64 row_count, B32 nullable, B32 is_dim)
{
  U64 null_every = is_dim ? NKEY_DIM_NULL_EVERY : NKEY_FACT_NULL_EVERY;
  String8 path = push_str8f(arena, "bench_data/null_keys_%s_%llu.csv", name, row_count);
  nkey_write_csv(path, row_count, null_every, nullable, is_dim);

  CQL_Table* table = cql_table_import_csv_streaming(database, str8_cstring(name), path);
  cql_database_add_table(database, table);

  String8 create = push_str8f(arena, "CREATE TABLE %s (%s BIGINT, k BIGINT, g BIGINT, %s BIGINT, s VARCHAR);", name, is_dim ? "row" : "id", is_dim ? "w" : "v");
  String8 copy = push_str8f(arena, "COPY %s FROM '%.*s' (HEADER);", name, str8_varg(path));
  String8 statements[] = { create, copy };
  for (U64 i = 0; i < ArrayCount(statements); i++)
  {
    duckdb_result result = {0};
    if (duckdb_query(duckdb_conn, (char*)statements[i].str, &result) != DuckDBSuccess)
    {
      printf("duckdb failed: %s\n", duckdb_result_error(&result));
    }
    duckdb_destroy_result(&result);
  }
}

internal U64
nkey_run_suite(Arena* arena, Bench_Report* report, U64 fact_rows)
{
  printf("\n########## NULL key suite: %llu fact rows ##########\n", fact_rows);
  bench_report_section(report, "NULL key suite: %llu fact rows, %d dimension rows", fact_rows, NKEY_DIM_ROWS);

  Temp scratch = scratch_begin(&arena, 1);
  if (!os_file_path_exists(str8_lit("bench_data/")))
  {
    os_make_directory(str8_lit("bench_data/"));
  }

  CQL_Database* database = cql_database_alloc(push_str8f(scratch.arena, "null_keys_db_%llu", fact_rows));
  cql_add_database(database);

  duckdb_database duckdb_db = NULL;
  duckdb_connection duckdb_conn = NULL;
  duckdb_open(NULL, &duckdb_db);
  duckdb_connect(duckdb_db, &duckdb_conn);

  nkey_load_table(scratch.arena, database, duckdb_conn, "f", fact_rows, 1, 0);
  nkey_load_table(scratch.arena, database, duckdb_conn, "fnn", fact_rows, 0, 0);
  nkey_load_table(scratch.arena, database, duckdb_conn, "d", NKEY_DIM_ROWS, 1, 1);
  nkey_load_table(scratch.arena, database, duckdb_conn, "dnn", NKEY_DIM_ROWS, 0, 1);

  U64 failures = 0;
  String8List gap_notes = {0};
  bench_print_table_header(report, "NULL keys");
  for (U64 i = 0; i < ArrayCount(g_nkey_cases); i++)
  {
    NKey_Case* test = &g_nkey_cases[i];
    String8 label = str8_cstring(test->label);
    String8 sql = str8_cstring(test->sql);

    U64 cql_rows = 0;
    U64 cql_checksum = 0;
    Bench_Stats cql_stats = bench_run_cql_query(database, sql, &cql_rows, &cql_checksum);
    bench_print_table_row(report, label, "cql", cql_rows, cql_checksum, &cql_stats);

    U64 duckdb_rows = 0;
    U64 duckdb_checksum = 0;
    Bench_Stats duckdb_stats = bench_run_duckdb_query(duckdb_conn, sql, &duckdb_rows, &duckdb_checksum);
    bench_print_table_row(report, label, "duckdb", duckdb_rows, duckdb_checksum, &duckdb_stats);

    B32 agrees = cql_rows == duckdb_rows && cql_checksum == duckdb_checksum;
    String8 note = push_str8f(scratch.arena, "%s%s: %s (cql rows=%llu, duckdb rows=%llu)", test->known_gap ? "KNOWN GAP " : "",
                              test->label, agrees ? "agrees" : "DIFFERS", cql_rows, duckdb_rows);
    str8_list_push(scratch.arena, &gap_notes, note);
    printf("%.*s\n", str8_varg(note));
    if (!agrees && !test->known_gap)
    {
      failures += 1;
    }
  }

  for (String8Node* note = gap_notes.first; note != 0; note = note->next)
  {
    bench_report_text(report, "%.*s", str8_varg(note->string));
  }

  duckdb_disconnect(&duckdb_conn);
  duckdb_close(&duckdb_db);
  scratch_end(scratch);
  return failures;
}

internal void
entry_point(CmdLine* cmdline)
{
  ProfBeginCapture();
  ProfBeginFunction();

  log_alloc();

  cql_init();
  gpu_init();
  qk_init();

  Arena* arena = arena_alloc(.reserve_size = GB(2), .commit_size = MB(64));

  Bench_Report* report = bench_report_alloc(arena, "compute_ql vs duckdb - NULL keys");

  U64 failures = 0;
  failures += nkey_run_suite(arena, report, 5000);
  failures += nkey_run_suite(arena, report, 3000000);
  printf("\nNULL key suite: %llu mismatches outside the known gaps\n", failures);
  bench_report_text(report, "%llu mismatches outside the known gaps", failures);

  if (!os_file_path_exists(str8_lit("bench_reports/")))
  {
    os_make_directory(str8_lit("bench_reports/"));
  }
  bench_report_write(report, str8_lit("bench_reports/null_keys_report.md"));

  arena_release(arena);

  log_release();

  ProfEnd();
  ProfEndCapture();

  if (failures > 0)
  {
    exit(1);
  }
}
