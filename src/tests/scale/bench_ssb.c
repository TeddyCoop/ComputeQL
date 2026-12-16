#define BUILD_ENTRY_DEFINING_UNIT 1
#define BUILD_CONSOLE_INTERFACE 1
#define PROFILE_CUSTOM 1
#define ARENA_FREE_LIST 1
#define GPU_MAX_BUFFER_SIZE GB(2)
#define BENCH_TIMED_RUNS 10
#define BENCH_WARMUP_RUNS 3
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

//~ tec: star schema benchmark (O'Neil et al.), 13 queries against duckdb. --sf=N is the scale factor, --only=<part of a label> picks queries
//
// without --data the data is generated here from the row number, with the key ranges and value domains of the specification. it is not dbgen output,
// so results do not compare row for row with published numbers. --data=<dir> reads the .tbl files dbgen wrote there, which must be of the same scale factor.
// the first run parses lineorder.tbl and saves its columns to lineorder.bin next to it, later runs read that. only the columns the queries read are loaded
//
// the engine has no arithmetic in expressions, so two columns are stored precomputed, in both engines
//
//   lo_discprice = lo_extendedprice * lo_discount     read by Q1.x
//   lo_profit    = lo_revenue - lo_supplycost         read by Q4.x
//
// for those queries duckdb also runs the text of the specification, as a separate "duckdb spec" row and a check of the rewrite
// BETWEEN is written as >= and <=. the date table is named dates because date is a keyword

#define SSB_LINEORDER_PER_SF 6000000ULL
#define SSB_CUSTOMER_PER_SF  30000ULL
#define SSB_SUPPLIER_PER_SF  2000ULL
#define SSB_PART_BASE        200000ULL
#define SSB_MAX_SF           100ULL
#define SSB_MAX_COLS         11
#define SSB_TABLE_COUNT      5
#define SSB_FIRST_YEAR       1992
#define SSB_YEAR_COUNT       7
#define SSB_DATE_CAPACITY    (SSB_YEAR_COUNT * 366)
// tec: order dates of the specification end on 2 August 1998
#define SSB_LAST_ORDER_DATEKEY 19980802
#define SSB_NATION_COUNT     25
#define SSB_MAX_FIELDS       24

typedef struct SSB_Column SSB_Column;
struct SSB_Column
{
  char* name;
  U32* numbers;
  String8* strings;
};

typedef struct SSB_Table SSB_Table;
struct SSB_Table
{
  char* name;
  U64 row_count;
  U32 column_count;
  SSB_Column columns[SSB_MAX_COLS];
};

typedef struct SSB_Nation SSB_Nation;
struct SSB_Nation
{
  char* name;
  char* region;
};

typedef struct SSB_Field SSB_Field;
struct SSB_Field
{
  char* name;
  U32 index;
  B32 is_string;
};

typedef struct SSB_Query SSB_Query;
struct SSB_Query
{
  char* label;
  char* sql;
  char* spec_sql;
};

internal U64 ssb_random(U64 stream, U64 row);
internal SSB_Table ssb_table(char* name, U64 row_count);
internal U32* ssb_add_numbers(Arena* arena, SSB_Table* table, char* name);
internal String8* ssb_add_strings(Arena* arena, SSB_Table* table, char* name);
internal SSB_Table ssb_gen_dates(Arena* arena);
internal SSB_Table ssb_gen_customer_or_supplier(Arena* arena, char* table_name, char prefix, U64 rows, U64 stream);
internal SSB_Table ssb_gen_part(Arena* arena, U64 rows);
internal SSB_Table ssb_gen_lineorder(Arena* arena, U64 rows, SSB_Table* dates, U64 customers, U64 suppliers, U64 parts);
internal B32 ssb_read_tbl(Arena* arena, String8 dir, char* file_name, SSB_Table* table, SSB_Field* fields, U32 field_count, U64 capacity);
internal B32 ssb_read_lineorder_bin(Arena* arena, String8 path, SSB_Table* table);
internal void ssb_write_lineorder_bin(String8 path, SSB_Table* table);
internal B32 ssb_read_data(Arena* arena, String8 dir, SSB_Table* tables, U64 lineorder_rows, U64 customers, U64 suppliers, U64 parts);
internal B32 ssb_load_cql(CQL_Database* database, SSB_Table* source);
internal B32 ssb_load_duckdb(duckdb_connection conn, SSB_Table* source);
internal U64 ssb_ordered_hash_cql(CQL_Database* database, String8 sql_text);
internal U64 ssb_ordered_hash_duckdb(duckdb_connection conn, String8 sql_text);

global SSB_Nation g_ssb_nations[SSB_NATION_COUNT] =
{
  { "ALGERIA", "AFRICA" },        { "ARGENTINA", "AMERICA" },   { "BRAZIL", "AMERICA" },      { "CANADA", "AMERICA" },
  { "EGYPT", "MIDDLE EAST" },     { "ETHIOPIA", "AFRICA" },     { "FRANCE", "EUROPE" },       { "GERMANY", "EUROPE" },
  { "INDIA", "ASIA" },            { "INDONESIA", "ASIA" },      { "IRAN", "MIDDLE EAST" },    { "IRAQ", "MIDDLE EAST" },
  { "JAPAN", "ASIA" },            { "JORDAN", "MIDDLE EAST" },  { "KENYA", "AFRICA" },        { "MOROCCO", "AFRICA" },
  { "MOZAMBIQUE", "AFRICA" },     { "PERU", "AMERICA" },        { "CHINA", "ASIA" },          { "ROMANIA", "EUROPE" },
  { "SAUDI ARABIA", "MIDDLE EAST" }, { "VIETNAM", "ASIA" },     { "RUSSIA", "EUROPE" },       { "UNITED KINGDOM", "EUROPE" },
  { "UNITED STATES", "AMERICA" },
};

global char* g_ssb_month_names[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

#define SSB_FROM_DATE "FROM lineorder JOIN dates ON lineorder.lo_orderdate = dates.d_datekey "
#define SSB_JOIN_PART "JOIN part ON lineorder.lo_partkey = part.p_partkey "
#define SSB_JOIN_SUPPLIER "JOIN supplier ON lineorder.lo_suppkey = supplier.s_suppkey "
#define SSB_JOIN_CUSTOMER "JOIN customer ON lineorder.lo_custkey = customer.c_custkey "

#define SSB_Q1(select, where) "SELECT " select " AS revenue " SSB_FROM_DATE "WHERE " where ";"
#define SSB_Q1_1_WHERE "dates.d_year = 1993 AND lineorder.lo_discount >= 1 AND lineorder.lo_discount <= 3 AND lineorder.lo_quantity < 25"
#define SSB_Q1_2_WHERE "dates.d_yearmonthnum = 199401 AND lineorder.lo_discount >= 4 AND lineorder.lo_discount <= 6 AND lineorder.lo_quantity >= 26 AND lineorder.lo_quantity <= 35"
#define SSB_Q1_3_WHERE "dates.d_weeknuminyear = 6 AND dates.d_year = 1994 AND lineorder.lo_discount >= 5 AND lineorder.lo_discount <= 7 AND lineorder.lo_quantity >= 26 AND lineorder.lo_quantity <= 35"
#define SSB_Q1_STORED "SUM(lineorder.lo_discprice)"
#define SSB_Q1_SPEC "SUM(lineorder.lo_extendedprice * lineorder.lo_discount)"

#define SSB_Q2(where) \
  "SELECT SUM(lineorder.lo_revenue) AS revenue, dates.d_year, part.p_brand1 " SSB_FROM_DATE SSB_JOIN_PART SSB_JOIN_SUPPLIER \
  "WHERE " where " GROUP BY dates.d_year, part.p_brand1 ORDER BY dates.d_year, part.p_brand1;"

#define SSB_Q3(customer_column, supplier_column, where) \
  "SELECT " customer_column ", " supplier_column ", dates.d_year, SUM(lineorder.lo_revenue) AS revenue " SSB_FROM_DATE SSB_JOIN_CUSTOMER SSB_JOIN_SUPPLIER \
  "WHERE " where " GROUP BY " customer_column ", " supplier_column ", dates.d_year ORDER BY dates.d_year ASC, revenue DESC;"
#define SSB_Q3_CITIES "customer.c_city IN ('UNITED KI1', 'UNITED KI5') AND supplier.s_city IN ('UNITED KI1', 'UNITED KI5')"

#define SSB_Q4(columns, sum, where) \
  "SELECT " columns ", " sum " AS profit " SSB_FROM_DATE SSB_JOIN_CUSTOMER SSB_JOIN_SUPPLIER SSB_JOIN_PART \
  "WHERE " where " GROUP BY " columns " ORDER BY " columns ";"
#define SSB_Q4_1(sum) SSB_Q4("dates.d_year, customer.c_nation", sum, \
  "customer.c_region = 'AMERICA' AND supplier.s_region = 'AMERICA' AND part.p_mfgr IN ('MFGR#1', 'MFGR#2')")
#define SSB_Q4_2(sum) SSB_Q4("dates.d_year, supplier.s_nation, part.p_category", sum, \
  "customer.c_region = 'AMERICA' AND supplier.s_region = 'AMERICA' AND dates.d_year IN (1997, 1998) AND part.p_mfgr IN ('MFGR#1', 'MFGR#2')")
#define SSB_Q4_3(sum) SSB_Q4("dates.d_year, supplier.s_city, part.p_brand1", sum, \
  "customer.c_region = 'AMERICA' AND supplier.s_nation = 'UNITED STATES' AND dates.d_year IN (1997, 1998) AND part.p_category = 'MFGR#14'")
#define SSB_Q4_STORED "SUM(lineorder.lo_profit)"
#define SSB_Q4_SPEC "SUM(lineorder.lo_revenue - lineorder.lo_supplycost)"

global SSB_Query g_ssb_queries[] =
{
  { "Q1.1", SSB_Q1(SSB_Q1_STORED, SSB_Q1_1_WHERE), SSB_Q1(SSB_Q1_SPEC, SSB_Q1_1_WHERE) },
  { "Q1.2", SSB_Q1(SSB_Q1_STORED, SSB_Q1_2_WHERE), SSB_Q1(SSB_Q1_SPEC, SSB_Q1_2_WHERE) },
  { "Q1.3", SSB_Q1(SSB_Q1_STORED, SSB_Q1_3_WHERE), SSB_Q1(SSB_Q1_SPEC, SSB_Q1_3_WHERE) },
  { "Q2.1", SSB_Q2("part.p_category = 'MFGR#12' AND supplier.s_region = 'AMERICA'"), 0 },
  { "Q2.2", SSB_Q2("part.p_brand1 >= 'MFGR#2221' AND part.p_brand1 <= 'MFGR#2228' AND supplier.s_region = 'ASIA'"), 0 },
  { "Q2.3", SSB_Q2("part.p_brand1 = 'MFGR#2239' AND supplier.s_region = 'EUROPE'"), 0 },
  { "Q3.1", SSB_Q3("customer.c_nation", "supplier.s_nation", "customer.c_region = 'ASIA' AND supplier.s_region = 'ASIA' AND dates.d_year >= 1992 AND dates.d_year <= 1997"), 0 },
  { "Q3.2", SSB_Q3("customer.c_city", "supplier.s_city", "customer.c_nation = 'UNITED STATES' AND supplier.s_nation = 'UNITED STATES' AND dates.d_year >= 1992 AND dates.d_year <= 1997"), 0 },
  { "Q3.3", SSB_Q3("customer.c_city", "supplier.s_city", SSB_Q3_CITIES " AND dates.d_year >= 1992 AND dates.d_year <= 1997"), 0 },
  { "Q3.4", SSB_Q3("customer.c_city", "supplier.s_city", SSB_Q3_CITIES " AND dates.d_yearmonth = 'Dec1997'"), 0 },
  { "Q4.1", SSB_Q4_1(SSB_Q4_STORED), SSB_Q4_1(SSB_Q4_SPEC) },
  { "Q4.2", SSB_Q4_2(SSB_Q4_STORED), SSB_Q4_2(SSB_Q4_SPEC) },
  { "Q4.3", SSB_Q4_3(SSB_Q4_STORED), SSB_Q4_3(SSB_Q4_SPEC) },
};

//~ tec: generator
// every value is a hash of its column's stream and its row, so a process that loads one engine gets the same data as one that loads both

internal U64
ssb_random(U64 stream, U64 row)
{
  U64 x = (row + 1) * 0x9E3779B97F4A7C15ULL + stream * 0xC2B2AE3D27D4EB4FULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

internal SSB_Table
ssb_table(char* name, U64 row_count)
{
  SSB_Table table = {0};
  table.name = name;
  table.row_count = row_count;
  return table;
}

internal U32*
ssb_add_numbers(Arena* arena, SSB_Table* table, char* name)
{
  SSB_Column* column = &table->columns[table->column_count++];
  column->name = name;
  column->numbers = push_array_no_zero(arena, U32, table->row_count);
  return column->numbers;
}

internal String8*
ssb_add_strings(Arena* arena, SSB_Table* table, char* name)
{
  SSB_Column* column = &table->columns[table->column_count++];
  column->name = name;
  column->strings = push_array(arena, String8, table->row_count);
  return column->strings;
}

internal SSB_Table
ssb_gen_dates(Arena* arena)
{
  SSB_Table table = ssb_table("dates", SSB_DATE_CAPACITY);
  U32* datekey = ssb_add_numbers(arena, &table, "d_datekey");
  U32* year = ssb_add_numbers(arena, &table, "d_year");
  U32* yearmonthnum = ssb_add_numbers(arena, &table, "d_yearmonthnum");
  String8* yearmonth = ssb_add_strings(arena, &table, "d_yearmonth");
  U32* week = ssb_add_numbers(arena, &table, "d_weeknuminyear");

  U64 row = 0;
  for (U32 y = SSB_FIRST_YEAR; y < SSB_FIRST_YEAR + SSB_YEAR_COUNT; y++)
  {
    U32 month_days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (y % 4 == 0)
    {
      month_days[1] = 29;
    }
    U32 day_of_year = 0;
    for (U32 m = 0; m < 12; m++)
    {
      String8 month_text = push_str8f(arena, "%s%u", g_ssb_month_names[m], y);
      for (U32 d = 1; d <= month_days[m]; d++)
      {
        datekey[row] = y * 10000 + (m + 1) * 100 + d;
        year[row] = y;
        yearmonthnum[row] = y * 100 + (m + 1);
        yearmonth[row] = month_text;
        week[row] = day_of_year / 7 + 1;
        day_of_year += 1;
        row += 1;
      }
    }
  }
  table.row_count = row;
  return table;
}

// tec: customer and supplier have the same columns under a c_ or s_ prefix. a city is the first 9 characters of its nation, padded, and a digit
internal SSB_Table
ssb_gen_customer_or_supplier(Arena* arena, char* table_name, char prefix, U64 rows, U64 stream)
{
  SSB_Table table = ssb_table(table_name, rows);
  U32* key = ssb_add_numbers(arena, &table, prefix == 'c' ? "c_custkey" : "s_suppkey");
  String8* city = ssb_add_strings(arena, &table, prefix == 'c' ? "c_city" : "s_city");
  String8* nation = ssb_add_strings(arena, &table, prefix == 'c' ? "c_nation" : "s_nation");
  String8* region = ssb_add_strings(arena, &table, prefix == 'c' ? "c_region" : "s_region");

  String8 cities[SSB_NATION_COUNT][10];
  for (U32 n = 0; n < SSB_NATION_COUNT; n++)
  {
    for (U32 d = 0; d < 10; d++)
    {
      cities[n][d] = push_str8f(arena, "%-9.9s%u", g_ssb_nations[n].name, d);
    }
  }
  for (U64 i = 0; i < rows; i++)
  {
    U64 random = ssb_random(stream, i);
    U32 n = (U32)(random % SSB_NATION_COUNT);
    key[i] = (U32)(i + 1);
    city[i] = cities[n][(random >> 32) % 10];
    nation[i] = str8_cstring(g_ssb_nations[n].name);
    region[i] = str8_cstring(g_ssb_nations[n].region);
  }
  return table;
}

internal SSB_Table
ssb_gen_part(Arena* arena, U64 rows)
{
  SSB_Table table = ssb_table("part", rows);
  U32* key = ssb_add_numbers(arena, &table, "p_partkey");
  String8* mfgr = ssb_add_strings(arena, &table, "p_mfgr");
  String8* category = ssb_add_strings(arena, &table, "p_category");
  String8* brand = ssb_add_strings(arena, &table, "p_brand1");

  String8 mfgrs[5];
  String8 categories[25];
  String8* brands = push_array(arena, String8, 1000);
  for (U32 m = 0; m < 5; m++)
  {
    mfgrs[m] = push_str8f(arena, "MFGR#%u", m + 1);
    for (U32 c = 0; c < 5; c++)
    {
      categories[m * 5 + c] = push_str8f(arena, "MFGR#%u%u", m + 1, c + 1);
      for (U32 b = 0; b < 40; b++)
      {
        brands[(m * 5 + c) * 40 + b] = push_str8f(arena, "MFGR#%u%u%u", m + 1, c + 1, b + 1);
      }
    }
  }
  for (U64 i = 0; i < rows; i++)
  {
    U32 b = (U32)(ssb_random(3, i) % 1000);
    key[i] = (U32)(i + 1);
    mfgr[i] = mfgrs[b / 200];
    category[i] = categories[b / 40];
    brand[i] = brands[b];
  }
  return table;
}

// tec: prices are in cents. a part's price follows the retail price formula of tpc-h, which the schema is derived from
internal SSB_Table
ssb_gen_lineorder(Arena* arena, U64 rows, SSB_Table* dates, U64 customers, U64 suppliers, U64 parts)
{
  SSB_Table table = ssb_table("lineorder", rows);
  U32* orderdate = ssb_add_numbers(arena, &table, "lo_orderdate");
  U32* custkey = ssb_add_numbers(arena, &table, "lo_custkey");
  U32* partkey = ssb_add_numbers(arena, &table, "lo_partkey");
  U32* suppkey = ssb_add_numbers(arena, &table, "lo_suppkey");
  U32* quantity = ssb_add_numbers(arena, &table, "lo_quantity");
  U32* extendedprice = ssb_add_numbers(arena, &table, "lo_extendedprice");
  U32* discount = ssb_add_numbers(arena, &table, "lo_discount");
  U32* revenue = ssb_add_numbers(arena, &table, "lo_revenue");
  U32* supplycost = ssb_add_numbers(arena, &table, "lo_supplycost");
  U32* discprice = ssb_add_numbers(arena, &table, "lo_discprice");
  U32* profit = ssb_add_numbers(arena, &table, "lo_profit");

  U32* datekeys = dates->columns[0].numbers;
  U64 order_days = 0;
  while (order_days < dates->row_count && datekeys[order_days] <= SSB_LAST_ORDER_DATEKEY)
  {
    order_days += 1;
  }

  for (U64 i = 0; i < rows; i++)
  {
    U64 part = ssb_random(10, i) % parts + 1;
    U32 price = (U32)(90000 + ((part / 10) % 20001) + 100 * (part % 1000));
    U32 count = (U32)(ssb_random(11, i) % 50) + 1;
    U32 percent = (U32)(ssb_random(12, i) % 11);
    U32 total = count * price;

    orderdate[i] = datekeys[ssb_random(13, i) % order_days];
    custkey[i] = (U32)(ssb_random(14, i) % customers) + 1;
    partkey[i] = (U32)part;
    suppkey[i] = (U32)(ssb_random(15, i) % suppliers) + 1;
    quantity[i] = count;
    extendedprice[i] = total;
    discount[i] = percent;
    revenue[i] = (U32)((U64)total * (100 - percent) / 100);
    supplycost[i] = 6 * price / 10;
    discprice[i] = total * percent;
    profit[i] = revenue[i] - supplycost[i];
  }
  return table;
}

//~ tec: dbgen files

global char* g_ssb_lineorder_columns[] =
{
  "lo_orderdate", "lo_custkey", "lo_partkey", "lo_suppkey", "lo_quantity", "lo_extendedprice", "lo_discount", "lo_revenue", "lo_supplycost",
  "lo_discprice", "lo_profit",
};

// tec: dbgen writes one row per line with a | after every field
internal B32
ssb_read_tbl(Arena* arena, String8 dir, char* file_name, SSB_Table* table, SSB_Field* fields, U32 field_count, U64 capacity)
{
  String8 path = push_str8f(arena, "%.*s/%s", str8_varg(dir), file_name);
  FILE* file = fopen((char*)path.str, "rb");
  if (file == 0)
  {
    log_error("could not open %.*s", str8_varg(path));
    return 0;
  }
  setvbuf(file, 0, _IOFBF, MB(4));

  table->row_count = capacity;
  for (U32 c = 0; c < field_count; c++)
  {
    if (fields[c].is_string)
    {
      ssb_add_strings(arena, table, fields[c].name);
    }
    else
    {
      ssb_add_numbers(arena, table, fields[c].name);
    }
  }

  B32 ok = 1;
  U64 row = 0;
  char line[1024];
  while (ok && fgets(line, sizeof(line), file))
  {
    char* starts[SSB_MAX_FIELDS];
    U64 sizes[SSB_MAX_FIELDS];
    U32 found = 0;
    char* at = line;
    for (char* end = strchr(at, '|'); end != 0 && found < SSB_MAX_FIELDS; end = strchr(at, '|'))
    {
      starts[found] = at;
      sizes[found] = (U64)(end - at);
      found += 1;
      at = end + 1;
    }
    ok = row < capacity;
    for (U32 c = 0; ok && c < field_count; c++)
    {
      U32 index = fields[c].index;
      ok = index < found;
      if (ok && fields[c].is_string)
      {
        table->columns[c].strings[row] = push_str8_copy(arena, str8((U8*)starts[index], sizes[index]));
      }
      else if (ok)
      {
        table->columns[c].numbers[row] = (U32)strtoul(starts[index], 0, 10);
      }
    }
    row += ok;
  }
  fclose(file);
  table->row_count = row;
  if (!ok)
  {
    log_error("%.*s: row %llu has too few fields or the file has more than %llu rows, is the scale factor right?", str8_varg(path), row + 1, capacity);
  }
  return ok;
}

internal B32
ssb_read_lineorder_bin(Arena* arena, String8 path, SSB_Table* table)
{
  FILE* file = fopen((char*)path.str, "rb");
  if (file == 0)
  {
    return 0;
  }
  U64 row_count = 0;
  B32 ok = fread(&row_count, sizeof(row_count), 1, file) == 1 && row_count > 0;
  if (ok)
  {
    table->row_count = row_count;
    for (U32 c = 0; ok && c < ArrayCount(g_ssb_lineorder_columns); c++)
    {
      U32* values = ssb_add_numbers(arena, table, g_ssb_lineorder_columns[c]);
      ok = fread(values, sizeof(U32), row_count, file) == row_count;
    }
  }
  fclose(file);
  return ok;
}

internal void
ssb_write_lineorder_bin(String8 path, SSB_Table* table)
{
  FILE* file = fopen((char*)path.str, "wb");
  if (file == 0)
  {
    log_error("could not write %.*s", str8_varg(path));
    return;
  }
  B32 ok = fwrite(&table->row_count, sizeof(table->row_count), 1, file) == 1;
  for (U32 c = 0; ok && c < table->column_count; c++)
  {
    ok = fwrite(table->columns[c].numbers, sizeof(U32), table->row_count, file) == table->row_count;
  }
  ok = fclose(file) == 0 && ok;
  if (!ok)
  {
    log_error("could not write %.*s", str8_varg(path));
    remove((char*)path.str);
  }
}

internal B32
ssb_read_data(Arena* arena, String8 dir, SSB_Table* tables, U64 lineorder_rows, U64 customers, U64 suppliers, U64 parts)
{
  SSB_Field date_fields[] = { {"d_datekey", 0, 0}, {"d_year", 4, 0}, {"d_yearmonthnum", 5, 0}, {"d_yearmonth", 6, 1}, {"d_weeknuminyear", 11, 0} };
  SSB_Field customer_fields[] = { {"c_custkey", 0, 0}, {"c_city", 3, 1}, {"c_nation", 4, 1}, {"c_region", 5, 1} };
  SSB_Field supplier_fields[] = { {"s_suppkey", 0, 0}, {"s_city", 3, 1}, {"s_nation", 4, 1}, {"s_region", 5, 1} };
  SSB_Field part_fields[] = { {"p_partkey", 0, 0}, {"p_mfgr", 2, 1}, {"p_category", 3, 1}, {"p_brand1", 4, 1} };
  // tec: the order of g_ssb_lineorder_columns, without the two computed here
  SSB_Field lineorder_fields[] =
  {
    {"lo_orderdate", 5, 0}, {"lo_custkey", 2, 0}, {"lo_partkey", 3, 0}, {"lo_suppkey", 4, 0}, {"lo_quantity", 8, 0},
    {"lo_extendedprice", 9, 0}, {"lo_discount", 11, 0}, {"lo_revenue", 12, 0}, {"lo_supplycost", 13, 0},
  };

  tables[0] = ssb_table("dates", 0);
  tables[1] = ssb_table("customer", 0);
  tables[2] = ssb_table("supplier", 0);
  tables[3] = ssb_table("part", 0);
  tables[4] = ssb_table("lineorder", 0);
  B32 ok = ssb_read_tbl(arena, dir, "date.tbl", &tables[0], date_fields, ArrayCount(date_fields), SSB_DATE_CAPACITY) &&
    ssb_read_tbl(arena, dir, "customer.tbl", &tables[1], customer_fields, ArrayCount(customer_fields), customers) &&
    ssb_read_tbl(arena, dir, "supplier.tbl", &tables[2], supplier_fields, ArrayCount(supplier_fields), suppliers) &&
    ssb_read_tbl(arena, dir, "part.tbl", &tables[3], part_fields, ArrayCount(part_fields), parts);
  if (!ok)
  {
    return 0;
  }

  String8 bin_path = push_str8f(arena, "%.*s/lineorder.bin", str8_varg(dir));
  if (ssb_read_lineorder_bin(arena, bin_path, &tables[4]))
  {
    return 1;
  }
  tables[4] = ssb_table("lineorder", 0);
  // tec: dbgen's lineorder has a little more than 6 million rows per scale factor
  U64 capacity = lineorder_rows + lineorder_rows / 50;
  if (!ssb_read_tbl(arena, dir, "lineorder.tbl", &tables[4], lineorder_fields, ArrayCount(lineorder_fields), capacity))
  {
    return 0;
  }
  SSB_Table* table = &tables[4];
  U32* extendedprice = table->columns[5].numbers;
  U32* discount = table->columns[6].numbers;
  U32* revenue = table->columns[7].numbers;
  U32* supplycost = table->columns[8].numbers;
  U32* discprice = ssb_add_numbers(arena, table, "lo_discprice");
  U32* profit = ssb_add_numbers(arena, table, "lo_profit");
  for (U64 i = 0; i < table->row_count; i++)
  {
    // tec: both columns are unsigned, so neither may overflow or go below zero
    if (revenue[i] < supplycost[i] || (U64)extendedprice[i] * discount[i] > max_U32)
    {
      log_error("lineorder row %llu does not fit the precomputed columns", i + 1);
      return 0;
    }
    discprice[i] = extendedprice[i] * discount[i];
    profit[i] = revenue[i] - supplycost[i];
  }
  ssb_write_lineorder_bin(bin_path, table);
  return 1;
}

//~ tec: loaders

internal B32
ssb_load_cql(CQL_Database* database, SSB_Table* source)
{
  CQL_Table* table = cql_table_alloc(str8_cstring(source->name));
  for (U32 c = 0; c < source->column_count; c++)
  {
    CQL_ColumnType type = source->columns[c].numbers ? CQL_ColumnType_U32 : CQL_ColumnType_String8;
    cql_table_add_column(table, cql_column_schema_create(str8_cstring(source->columns[c].name), type));
  }
  cql_database_add_table(database, table);

  for (U32 c = 0; c < source->column_count; c++)
  {
    SSB_Column* column = &source->columns[c];
    if (column->numbers)
    {
      U32* values = (U32*)cql_column_alloc_fixed_rows(table->columns[c], source->row_count);
      if (values == 0)
      {
        log_error("could not allocate %llu rows of %s.%s", source->row_count, source->name, column->name);
        return 0;
      }
      MemoryCopy(values, column->numbers, source->row_count * sizeof(U32));
    }
    else if (!cql_column_fill_from_strings(table->columns[c], column->strings, 0, source->row_count))
    {
      log_error("could not fill %s.%s", source->name, column->name);
      return 0;
    }
  }
  table->row_count = source->row_count;
  return 1;
}

internal B32
ssb_load_duckdb(duckdb_connection conn, SSB_Table* source)
{
  Temp scratch = scratch_begin(0, 0);
  String8List ddl = {0};
  str8_list_pushf(scratch.arena, &ddl, "CREATE TABLE %s (", source->name);
  for (U32 c = 0; c < source->column_count; c++)
  {
    str8_list_pushf(scratch.arena, &ddl, "%s%s %s", c ? ", " : "", source->columns[c].name, source->columns[c].numbers ? "INTEGER" : "VARCHAR");
  }
  str8_list_pushf(scratch.arena, &ddl, ");");
  String8 ddl_text = str8_list_join(scratch.arena, &ddl, 0);

  B32 ok = 1;
  duckdb_result result = {0};
  if (duckdb_query(conn, (const char*)ddl_text.str, &result) != DuckDBSuccess)
  {
    log_error("duckdb create table %s failed: %s", source->name, duckdb_result_error(&result));
    ok = 0;
  }
  duckdb_destroy_result(&result);

  duckdb_appender appender = NULL;
  if (ok && duckdb_appender_create(conn, NULL, source->name, &appender) != DuckDBSuccess)
  {
    log_error("duckdb appender for %s failed", source->name);
    ok = 0;
  }
  for (U64 i = 0; ok && i < source->row_count; i++)
  {
    for (U32 c = 0; c < source->column_count; c++)
    {
      SSB_Column* column = &source->columns[c];
      if (column->numbers)
      {
        duckdb_append_int32(appender, (S32)column->numbers[i]);
      }
      else
      {
        duckdb_append_varchar_length(appender, (const char*)column->strings[i].str, column->strings[i].size);
      }
    }
    ok = duckdb_appender_end_row(appender) == DuckDBSuccess;
  }
  if (appender && duckdb_appender_destroy(&appender) != DuckDBSuccess)
  {
    ok = 0;
  }
  if (!ok)
  {
    log_error("duckdb could not load %s", source->name);
  }
  scratch_end(scratch);
  return ok;
}

//~ tec: row order
// the checksum of the harness adds up row hashes, so it can not see a wrong ORDER BY. these chain them in the order the rows came in

internal U64
ssb_ordered_hash_cql(CQL_Database* database, String8 sql_text)
{
  Temp scratch = scratch_begin(0, 0);
  Arena* arena = scratch.arena;
  SQL_TokenizeResult tok = sql_tokenize_from_text(arena, sql_text);
  SQL_Node* ast = sql_parse(arena, tok.tokens, tok.count, sql_text);
  IR_Query* ir_query = ir_generate_from_ast(arena, ast);
  IR_Node* select_node = ir_query->execution_nodes;
  U64 temp_mark = database->temp_table_count;
  PLAN_ExecResult result = plan_run_select(arena, database, select_node, NULL);

  U64 hash = 0;
  IR_Node* column_list = ir_node_find_child(select_node, IR_NodeType_ColumnList);
  if (result.supported && result.is_materialized && column_list)
  {
    hash = BENCH_FNV_OFFSET_BASIS;
    for (U64 row = 0; row < result.materialized.count; row++)
    {
      for (IR_Node* item = column_list->first; item != NULL; item = item->next)
      {
        String8 name = qe_column_list_item_display_name(arena, item);
        for (U64 c = 0; c < result.materialized.column_count; c++)
        {
          PLAN_AggColumn* column = &result.materialized.columns[c];
          if (!str8_match(column->name, name, 0))
          {
            continue;
          }
          if (column->type == CQL_ColumnType_String8)
          {
            hash = bench_fnv_mix_string(hash, column->string_values[row]);
          }
          else
          {
            hash = bench_fnv_mix_u64(hash, (U64)column->numeric_values[row]);
          }
          break;
        }
      }
    }
  }
  cql_database_release_temp_tables_from(database, temp_mark);
  scratch_end(scratch);
  return hash;
}

internal U64
ssb_ordered_hash_duckdb(duckdb_connection conn, String8 sql_text)
{
  duckdb_result result = {0};
  U64 hash = 0;
  if (duckdb_query(conn, (const char*)sql_text.str, &result) == DuckDBSuccess)
  {
    hash = BENCH_FNV_OFFSET_BASIS;
    U64 row_count = duckdb_row_count(&result);
    U64 column_count = duckdb_column_count(&result);
    for (U64 row = 0; row < row_count; row++)
    {
      for (U64 c = 0; c < column_count; c++)
      {
        if (duckdb_column_type(&result, c) == DUCKDB_TYPE_VARCHAR)
        {
          char* text = duckdb_value_varchar(&result, c, row);
          hash = bench_fnv_mix_string(hash, str8_cstring(text));
          duckdb_free(text);
        }
        else
        {
          hash = bench_fnv_mix_u64(hash, (U64)duckdb_value_int64(&result, c, row));
        }
      }
    }
  }
  duckdb_destroy_result(&result);
  return hash;
}

//~ tec: entry

internal void
entry_point(CmdLine* cmdline)
{
  ProfBeginCapture();
  ProfBeginFunction();

  log_alloc();

  U64 scale_factor = 1;
  if (cmd_line_has_argument(cmdline, str8_lit("sf")))
  {
    scale_factor = u64_from_str8(cmd_line_string(cmdline, str8_lit("sf")), 10);
  }
  if (scale_factor == 0 || scale_factor > SSB_MAX_SF)
  {
    printf("--sf must be between 1 and %llu\n", SSB_MAX_SF);
    exit(1);
  }
  B32 run_duckdb = !cmd_line_has_flag(cmdline, str8_lit("no_duckdb"));
  // tec: --duckdb_only loads and queries duckdb without cql's tables, so the two engines never hold a copy of the data in one process
  B32 run_cql = !cmd_line_has_flag(cmdline, str8_lit("duckdb_only"));
  B32 explain = cmd_line_has_flag(cmdline, str8_lit("explain"));
  // tec: --profile prints the GPU dispatch time of every query after its timed runs
  B32 profile = cmd_line_has_flag(cmdline, str8_lit("profile"));
  String8 only = cmd_line_string(cmdline, str8_lit("only"));
  g_bench_print_samples = cmd_line_has_flag(cmdline, str8_lit("samples"));

  U64 lineorder_rows = SSB_LINEORDER_PER_SF * scale_factor;
  U64 customer_rows = SSB_CUSTOMER_PER_SF * scale_factor;
  U64 supplier_rows = SSB_SUPPLIER_PER_SF * scale_factor;
  U64 part_factor = 1;
  for (U64 s = scale_factor; s > 1; s /= 2)
  {
    part_factor += 1;
  }
  U64 part_rows = SSB_PART_BASE * part_factor;

  {
    char setting[96];
    snprintf(setting, sizeof(setting), "CQL_COLUMN_ARENA_RESERVE_SIZE:%llu", lineorder_rows * sizeof(U32) + MB(256));
    settings_load_from_string(str8_cstring(setting));
  }
  String8List setting_list = cmd_line_strings(cmdline, str8_lit("setting"));
  for (String8Node* setting_node = setting_list.first; setting_node; setting_node = setting_node->next)
  {
    settings_load_from_string(setting_node->string);
  }

  cql_init();
  gpu_init();
  qk_init();

  Arena* arena = arena_alloc(.reserve_size = GB(1), .commit_size = MB(64));
  Bench_Report* report = bench_report_alloc(arena, "compute_ql vs duckdb - star schema benchmark");
  bench_report_text(report, "scale factor %llu: lineorder %llu rows, customer %llu, supplier %llu, part %llu; %u timed runs per query",
                    scale_factor, lineorder_rows, customer_rows, supplier_rows, part_rows, (U32)BENCH_TIMED_RUNS);
  String8 data_dir = cmd_line_string(cmdline, str8_lit("data"));
  bench_report_text(report, "data %s. lo_discprice (Q1.x) and lo_profit (Q4.x) "
                    "are stored precomputed in both engines because cql has no arithmetic in expressions, 'duckdb spec' runs the specification's expression",
                    data_dir.size > 0 ? "read from dbgen's files" : "generated by this program with the value domains of the specification, not by dbgen");

  Arena* data_arena = arena_alloc(.reserve_size = GB(64), .commit_size = MB(64));
  U64 start = os_now_microseconds();
  SSB_Table tables[SSB_TABLE_COUNT];
  if (data_dir.size > 0)
  {
    if (!ssb_read_data(data_arena, data_dir, tables, lineorder_rows, customer_rows, supplier_rows, part_rows))
    {
      exit(1);
    }
  }
  else
  {
    tables[0] = ssb_gen_dates(data_arena);
    tables[1] = ssb_gen_customer_or_supplier(data_arena, "customer", 'c', customer_rows, 1);
    tables[2] = ssb_gen_customer_or_supplier(data_arena, "supplier", 's', supplier_rows, 2);
    tables[3] = ssb_gen_part(data_arena, part_rows);
    tables[4] = ssb_gen_lineorder(data_arena, lineorder_rows, &tables[0], customer_rows, supplier_rows, part_rows);
  }
  printf("rows: lineorder %llu, customer %llu, supplier %llu, part %llu, dates %llu\n",
         tables[4].row_count, tables[1].row_count, tables[2].row_count, tables[3].row_count, tables[0].row_count);
  printf("generated in %.2f s\n", (F64)(os_now_microseconds() - start) / 1000000.0);

  bench_report_section(report, "load");
  CQL_Database* database = cql_database_alloc(str8_lit("ssb_db"));
  cql_add_database(database);
  if (run_cql)
  {
    start = os_now_microseconds();
    for (U32 t = 0; t < SSB_TABLE_COUNT; t++)
    {
      if (!ssb_load_cql(database, &tables[t]))
      {
        exit(1);
      }
    }
    bench_report_text(report, "load cql: %.2f s", (F64)(os_now_microseconds() - start) / 1000000.0);
  }

  duckdb_database duckdb_db = NULL;
  duckdb_connection duckdb_conn = NULL;
  if (run_duckdb)
  {
    start = os_now_microseconds();
    duckdb_open(NULL, &duckdb_db);
    duckdb_connect(duckdb_db, &duckdb_conn);
    for (U32 t = 0; t < SSB_TABLE_COUNT && run_duckdb; t++)
    {
      run_duckdb = ssb_load_duckdb(duckdb_conn, &tables[t]);
    }
    if (!run_duckdb)
    {
      bench_report_warn(report, "duckdb could not load the data, so it is not in this report");
    }
    else
    {
      bench_report_text(report, "load duckdb: %.2f s", (F64)(os_now_microseconds() - start) / 1000000.0);
      // tec: --duckdb_threads=N, the default is one per hardware thread. --duckdb_checkpoint compresses the tables before the timed queries
      char threads_sql[64] = {0};
      if (cmd_line_has_argument(cmdline, str8_lit("duckdb_threads")))
      {
        U64 threads = u64_from_str8(cmd_line_string(cmdline, str8_lit("duckdb_threads")), 10);
        snprintf(threads_sql, sizeof(threads_sql), "SET threads = %llu;", threads);
      }
      char* setup_sql[2] = { threads_sql[0] ? threads_sql : 0, cmd_line_has_flag(cmdline, str8_lit("duckdb_checkpoint")) ? "CHECKPOINT;" : 0 };
      for (U32 i = 0; i < ArrayCount(setup_sql); i++)
      {
        if (setup_sql[i] == 0)
        {
          continue;
        }
        duckdb_result result = {0};
        if (duckdb_query(duckdb_conn, setup_sql[i], &result) != DuckDBSuccess)
        {
          log_error("duckdb '%s' failed: %s", setup_sql[i], duckdb_result_error(&result));
        }
        else
        {
          bench_report_text(report, "duckdb ran '%s' before the timed queries", setup_sql[i]);
        }
        duckdb_destroy_result(&result);
      }
    }
  }
  arena_release(data_arena);

  bench_report_section(report, "queries (scale factor %llu)", scale_factor);
  bench_print_table_header(report, "star schema benchmark");

  for (U32 q = 0; q < ArrayCount(g_ssb_queries); q++)
  {
    SSB_Query* query = &g_ssb_queries[q];
    String8 label = str8_cstring(query->label);
    if (only.size > 0 && str8_find_needle(label, 0, only, 0) >= label.size)
    {
      continue;
    }
    String8 sql = str8_cstring(query->sql);

    U64 cql_rows = 0;
    U64 cql_checksum = 0;
    Bench_ColdRun cql_cold = {0};
    U64 cql_order = 0;
    if (run_cql)
    {
      // tec: the first execution, with the resident chunks cleared, before any warm-up of this query
      cql_cold = bench_cql_cold_run(database, sql, 1);
      gpu_kernel_log_reset();
      Bench_Stats stats = bench_run_cql_query(database, sql, &cql_rows, &cql_checksum);
      if (profile)
      {
        bench_profile_cql(database, label, sql);
      }
      bench_print_table_row(report, label, "cql", cql_rows, cql_checksum, &stats);
      Temp kernel_scratch = scratch_begin(0, 0);
      String8 kernels = bench_kernel_log_string(kernel_scratch.arena);
      printf("  kernels: %.*s\n", str8_varg(kernels));
      scratch_end(kernel_scratch);
      cql_order = ssb_ordered_hash_cql(database, sql);
      printf("order hash, %s: cql %llu\n", query->label, cql_order);
      // tec: a result with no rows matches any other empty result, so the checksum says nothing about it
      if (cql_rows == 0)
      {
        bench_report_warn(report, "%s: empty result at this scale factor", query->label);
      }
      if (explain)
      {
        Arena* explain_arena = arena_alloc(.reserve_size = GB(1), .commit_size = MB(4));
        String8 explain_sql = push_str8f(explain_arena, "EXPLAIN ANALYZE %.*s", str8_varg(sql));
        APP_QueryResult explain_result = app_execute_query_capture(explain_arena, explain_sql, &database, NULL);
        printf("%.*s\n", str8_varg(explain_result.output_text));
        arena_release(explain_arena);
      }
    }
    else
    {
      printf("cql skipped for %s (--duckdb_only)\n", query->label);
    }

    if (run_duckdb)
    {
      U64 rows = 0;
      U64 checksum = 0;
      Bench_ColdRun duckdb_cold = bench_duckdb_cold_run(duckdb_conn, sql);
      Bench_Stats stats = bench_run_duckdb_query(duckdb_conn, sql, &rows, &checksum);
      if (run_cql)
      {
        bench_print_cold_pair(label, &cql_cold, &duckdb_cold);
      }
      else
      {
        printf("cold run, %s: duckdb total %.3f ms (prep %.3f exec %.3f fetch %.3f)\n",
               query->label, duckdb_cold.total_ms, duckdb_cold.prepare_ms, duckdb_cold.execute_ms, duckdb_cold.fetch_ms);
      }
      bench_print_table_row(report, label, "duckdb", rows, checksum, &stats);
      U64 duckdb_order = ssb_ordered_hash_duckdb(duckdb_conn, sql);
      printf("order hash, %s: duckdb %llu\n", query->label, duckdb_order);
      if (run_cql)
      {
        bench_check_match(report, label, "cql", cql_rows, cql_checksum, "duckdb", rows, checksum);
        B32 same_order = cql_order != 0 && cql_order == duckdb_order;
        printf("row order, %s: %s\n", query->label, same_order ? "same" : "DIFFERENT");
        if (!same_order)
        {
          bench_report_warn(report, "%s: rows are not in the same order as duckdb's", query->label);
        }
      }

      if (query->spec_sql)
      {
        U64 spec_rows = 0;
        U64 spec_checksum = 0;
        Bench_Stats spec_stats = bench_run_duckdb_query(duckdb_conn, str8_cstring(query->spec_sql), &spec_rows, &spec_checksum);
        bench_print_table_row(report, label, "duckdb spec", spec_rows, spec_checksum, &spec_stats);
        bench_check_match(report, label, "duckdb", rows, checksum, "duckdb spec", spec_rows, spec_checksum);
      }
    }
    else if (run_cql)
    {
      bench_print_cold_pair(label, &cql_cold, 0);
    }
    fflush(stdout);
  }

  if (duckdb_conn)
  {
    duckdb_disconnect(&duckdb_conn);
    duckdb_close(&duckdb_db);
  }
  if (g_bench_cql_unstable_runs > 0)
  {
    bench_report_warn(report, "%llu cql runs gave a different result from the first run of their query", g_bench_cql_unstable_runs);
  }

  if (!os_file_path_exists(str8_lit("bench_reports/")))
  {
    os_make_directory(str8_lit("bench_reports/"));
  }
  String8 path = push_str8f(arena, "bench_reports/ssb_report_sf%llu%s.md", scale_factor, run_cql ? "" : "_duckdb_only");
  bench_report_write(report, path);

  arena_release(arena);
  log_release();

  ProfEnd();
  ProfEndCapture();
}
