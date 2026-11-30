#ifndef PERQUERY_STUDY_H
#define PERQUERY_STUDY_H

//~ tec: shapes that are satisfiable whatever the data and compare no column twice from the same side

#define PC_SIDE_COUNT (PC_COLUMN_COUNT * 2)

internal B32 pc_shape_leaves_meet(PC_Shape* shape, U32 first, U32 second);
internal PC_Shape pc_satisfiable_candidate(Bench_Rng* rng, U32 leaf_count, B32 disjunction);
// tec: up to per_cell different shapes for every number of comparisons, as a conjunction and as a tree with a top level OR. returns how many were made
internal U32 pc_satisfiable_shapes(Arena* arena, Bench_Rng* rng, U32 per_cell, PC_Shape* shapes, U32 capacity);

//~ tec: configurations timed in turn in one process
// a configuration file has one configuration per line, "name KEY:VALUE KEY:VALUE ...", lines that start with # are skipped.
// every configuration must set the same keys, so that none of them runs with what the one before it left behind

#define PC_CONFIG_CAP 16
#define PC_CONFIG_SETTING_CAP 16
#define PC_ROUND_CAP 256
#define PC_REFERENCE_SQL "SELECT COUNT(*) FROM pq WHERE a < 1000000;"

typedef struct PC_Config PC_Config;
struct PC_Config
{
  String8 name;
  U32 setting_count;
  String8 settings[PC_CONFIG_SETTING_CAP];
};

typedef struct PC_Query PC_Query;
struct PC_Query
{
  String8 label;
  String8 sql;
};

typedef struct PC_Sample PC_Sample;
struct PC_Sample
{
  F64 host_ms;
  // tec: the sum of the GPU timestamps of the dispatches of the run, streamed scans have none
  F64 kernel_ms;
  U64 dispatches;
  U64 rows;
  U64 checksum;
  U64 value;
};

internal String8 pc_config_key(String8 setting);
internal B32 pc_config_has_key(PC_Config* config, String8 key);
internal U32 pc_load_configs(Arena* arena, String8 path, PC_Config* configs);
internal void pc_apply_config(PC_Config* config);
internal PC_Sample pc_take_sample(CQL_Database* database, String8 sql);
internal void pc_log_sample(Arena* arena, String8List* csv, U64 query, String8 config, S32 round, U32 position, PC_Sample* sample);
internal void pc_run_interleave(Arena* arena, CQL_Database* database, Bench_Report* report, PC_Query* queries, U64 query_count, PC_Config* configs, U32 config_count, U32 rounds, U64 seed, U64* failures);

#endif //PERQUERY_STUDY_H
