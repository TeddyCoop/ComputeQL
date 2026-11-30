//~ tec: satisfiable shapes

// tec: true when the two comparisons are terms of one conjunction of the tree, written out as an OR of ANDs
internal B32
pc_shape_leaves_meet(PC_Shape* shape, U32 first, U32 second)
{
  S32 group = -1;
  for (U32 i = 0; i < shape->leaf_count; i++)
  {
    if (shape->group_open[i])
    {
      group = (S32)i;
    }
  }
  for (U32 i = first; i < second; i++)
  {
    B32 inside_group = (S32)i == group;
    if (!inside_group && shape->joiner[i])
    {
      return 0;
    }
  }
  B32 both_grouped = (S32)first == group && (S32)second == group + 1;
  if (both_grouped && shape->joiner[group])
  {
    return 0;
  }
  return 1;
}

internal PC_Shape
pc_satisfiable_candidate(Bench_Rng* rng, U32 leaf_count, B32 disjunction)
{
  PC_Shape shape = {0};
  shape.leaf_count = leaf_count;

  // tec: a side is a column and a direction, drawn without replacement
  U32 sides[PC_SIDE_COUNT] = {0};
  for (U32 i = 0; i < PC_SIDE_COUNT; i++)
  {
    sides[i] = i;
  }
  for (U32 i = 0; i < leaf_count; i++)
  {
    U64 r = bench_rng_next(rng);
    U32 pick = i + (U32)(r % (PC_SIDE_COUNT - i));
    U32 side = sides[pick];
    sides[pick] = sides[i];
    sides[i] = side;
    shape.leaves[i].column = side / 2;
    shape.leaves[i].upper = side & 1;
    shape.leaves[i].inclusive = (r >> 32) & 1;
    shape.joiner[i] = disjunction && ((r >> 33) % 4 == 0);
  }
  if (disjunction && leaf_count >= 4)
  {
    U32 start = (U32)(bench_rng_next(rng) % (leaf_count - 2));
    shape.group_open[start] = 1;
    shape.group_close[start + 1] = 1;
    shape.joiner[start] = !shape.joiner[start + 1];
  }

  // tec: two sides of a column that must hold together take literals with a range between them, otherwise each keeps its own tail of the column
  for (U32 i = 0; i < leaf_count; i++)
  {
    for (U32 j = i + 1; j < leaf_count; j++)
    {
      if (shape.leaves[i].column == shape.leaves[j].column && pc_shape_leaves_meet(&shape, i, j))
      {
        shape.leaves[i].ranged = 1;
        shape.leaves[j].ranged = 1;
      }
    }
  }
  return shape;
}

internal U32
pc_satisfiable_shapes(Arena* arena, Bench_Rng* rng, U32 per_cell, PC_Shape* shapes, U32 capacity)
{
  U32 count = 0;
  String8* texts = push_array(arena, String8, capacity);
  for (U32 leaf_count = 1; leaf_count <= 8; leaf_count++)
  {
    for (U32 disjunction = 0; disjunction < 2; disjunction++)
    {
      // tec: one comparison has no connective
      if (leaf_count == 1 && disjunction)
      {
        continue;
      }
      U32 made = 0;
      for (U32 attempt = 0; attempt < per_cell * 200 && made < per_cell && count < capacity; attempt++)
      {
        PC_Shape shape = pc_satisfiable_candidate(rng, leaf_count, disjunction);
        // tec: a tree with an OR must have one outside the group, otherwise its top level is a conjunction
        if (disjunction && pc_shape_leaves_meet(&shape, 0, leaf_count - 1))
        {
          continue;
        }
        String8 text = pc_where(arena, &shape, 0);
        B32 seen = 0;
        for (U32 i = 0; i < count && !seen; i++)
        {
          seen = str8_match(texts[i], text, 0);
        }
        if (seen)
        {
          continue;
        }
        texts[count] = text;
        shapes[count] = shape;
        count += 1;
        made += 1;
      }
    }
  }
  return count;
}

//~ tec: interleaved configurations

internal String8
pc_config_key(String8 setting)
{
  U64 colon = str8_find_needle(setting, 0, str8_lit(":"), 0);
  return str8_prefix(setting, colon);
}

internal B32
pc_config_has_key(PC_Config* config, String8 key)
{
  for (U32 i = 0; i < config->setting_count; i++)
  {
    if (str8_match(pc_config_key(config->settings[i]), key, StringMatchFlag_CaseInsensitive))
    {
      return 1;
    }
  }
  return 0;
}

// tec: returns 0 and says why when the file can not be used
internal U32
pc_load_configs(Arena* arena, String8 path, PC_Config* configs)
{
  String8 text = os_data_from_file_path(arena, path);
  if (text.size == 0)
  {
    printf("configurations: %.*s is missing or empty\n", str8_varg(path));
    return 0;
  }
  U32 count = 0;
  String8List lines = str8_split_by_string_chars(arena, text, str8_lit("\r\n"), 0);
  for (String8Node* line = lines.first; line != 0; line = line->next)
  {
    String8 trimmed = str8_skip_chop_whitespace(line->string);
    if (trimmed.size == 0 || trimmed.str[0] == '#')
    {
      continue;
    }
    if (count >= PC_CONFIG_CAP)
    {
      printf("configurations: more than %u\n", (U32)PC_CONFIG_CAP);
      return 0;
    }
    PC_Config* config = &configs[count];
    MemoryZeroStruct(config);
    String8List words = str8_split_by_string_chars(arena, trimmed, str8_lit(" \t"), 0);
    for (String8Node* word = words.first; word != 0; word = word->next)
    {
      if (config->name.size == 0)
      {
        config->name = word->string;
        continue;
      }
      if (config->setting_count >= PC_CONFIG_SETTING_CAP)
      {
        printf("configurations: %.*s sets more than %u keys\n", str8_varg(config->name), (U32)PC_CONFIG_SETTING_CAP);
        return 0;
      }
      config->settings[config->setting_count] = word->string;
      config->setting_count += 1;
    }
    count += 1;
  }
  for (U32 c = 0; c < count; c++)
  {
    for (U32 other = 0; other < count; other++)
    {
      for (U32 i = 0; i < configs[other].setting_count; i++)
      {
        String8 key = pc_config_key(configs[other].settings[i]);
        if (!pc_config_has_key(&configs[c], key))
        {
          printf("configurations: %.*s does not set %.*s, which %.*s sets\n", str8_varg(configs[c].name), str8_varg(key), str8_varg(configs[other].name));
          return 0;
        }
      }
    }
  }
  return count;
}

internal void
pc_apply_config(PC_Config* config)
{
  for (U32 i = 0; i < config->setting_count; i++)
  {
    settings_load_from_string(config->settings[i]);
  }
}

internal PC_Sample
pc_take_sample(CQL_Database* database, String8 sql)
{
  PC_Sample sample = {0};
  gpu_kernel_profile_reset();
  sample.host_ms = pc_run_once(database, sql, &sample.rows, &sample.checksum);
  sample.value = g_pc_last_value;
  U64 nanoseconds = 0;
  for (U32 i = 0; i < g_gpu_kernel_profile.count; i++)
  {
    nanoseconds += g_gpu_kernel_profile.total_ns[i];
    sample.dispatches += g_gpu_kernel_profile.dispatches[i];
  }
  sample.kernel_ms = (F64)nanoseconds / 1000000.0;
  return sample;
}

internal void
pc_log_sample(Arena* arena, String8List* csv, U64 query, String8 config, S32 round, U32 position, PC_Sample* sample)
{
  str8_list_pushf(arena, csv, "%llu,%.*s,%d,%u,%.4f,%.4f,%llu\n", query, str8_varg(config), round, position, sample->host_ms, sample->kernel_ms, sample->dispatches);
}

// tec: for every query, each configuration runs once (round -1, which builds its kernel), then the rounds take one sample of every configuration in a shuffled order.
// each round starts with a reference query on the interpreter, its kernel time follows the clock of the GPU
internal void
pc_run_interleave(Arena* arena, CQL_Database* database, Bench_Report* report, PC_Query* queries, U64 query_count, PC_Config* configs, U32 config_count, U32 rounds, U64 seed, U64* failures)
{
  String8List csv = {0};
  str8_list_push(arena, &csv, str8_lit("query,config,round,position,host_ms,kernel_ms,dispatches\n"));
  Bench_Rng order_rng = { seed ^ 0x6a09e667f3bcc908ull };
  PC_Config reference = {0};
  reference.name = str8_lit("_reference");
  reference.setting_count = 3;
  reference.settings[0] = str8_lit("QE_PERQUERY_KERNELS:0");
  reference.settings[1] = str8_lit("QE_SCAN_SIMPLE_KERNEL:0");
  reference.settings[2] = str8_lit("QE_SCAN_FILTER_SPEC:0");
  g_gpu_kernel_profile.enabled = 1;

  bench_report_section(report, "interleaved configurations, %u rounds", rounds);
  bench_report_row_begin(report);
  bench_report_cellf(report, "query");
  bench_report_cellf(report, "config");
  bench_report_cellf(report, "first run (ms)");
  bench_report_cellf(report, "median host (ms)");
  bench_report_cellf(report, "median kernel (ms)");
  bench_report_cellf(report, "kernels");
  bench_report_cellf(report, "label");
  bench_report_table_header_end(report);

  for (U64 q = 0; q < query_count; q++)
  {
    PC_Query* query = &queries[q];
    PC_Sample first[PC_CONFIG_CAP] = {0};
    String8 kernels[PC_CONFIG_CAP] = {0};
    for (U32 c = 0; c < config_count; c++)
    {
      pc_apply_config(&configs[c]);
      U64 requested = 0;
      U64 compiled = 0;
      U64 failed_before = 0;
      U64 failed_after = 0;
      U64 microseconds = 0;
      qk_stats(&requested, &compiled, &failed_before, &microseconds);
      gpu_kernel_log_reset();
      first[c] = pc_take_sample(database, query->sql);
      qk_stats(&requested, &compiled, &failed_after, &microseconds);
      String8List names = {0};
      for (U32 k = 0; k < g_gpu_kernel_log.count; k++)
      {
        str8_list_push(arena, &names, push_str8_copy(arena, g_gpu_kernel_log.names[k]));
      }
      StringJoin join = {0};
      join.sep = str8_lit(" ");
      kernels[c] = str8_list_join(arena, &names, &join);
      pc_log_sample(arena, &csv, q, configs[c].name, -1, c, &first[c]);
      if (failed_after != failed_before)
      {
        *failures += 1;
        bench_report_warn(report, "query %llu, %.*s: a kernel failed to build, the run fell back", q, str8_varg(configs[c].name));
      }
      if (first[c].rows != first[0].rows || first[c].checksum != first[0].checksum || first[c].value != first[0].value)
      {
        *failures += 1;
        bench_report_warn(report, "query %llu: %.*s differs from %.*s", q, str8_varg(configs[c].name), str8_varg(configs[0].name));
      }
    }

    if (g_pc_spinwarm)
    {
      U64 spin_start = os_now_microseconds();
      for (U32 turn = 0; (os_now_microseconds() - spin_start) < 300000; turn++)
      {
        pc_apply_config(&configs[turn % config_count]);
        pc_take_sample(database, query->sql);
      }
    }

    F64* host = push_array(arena, F64, (U64)config_count * rounds);
    F64* kernel = push_array(arena, F64, (U64)config_count * rounds);
    for (U32 round = 0; round < rounds; round++)
    {
      pc_apply_config(&reference);
      PC_Sample reference_sample = pc_take_sample(database, str8_lit(PC_REFERENCE_SQL));
      pc_log_sample(arena, &csv, q, reference.name, (S32)round, 0, &reference_sample);

      U32 order[PC_CONFIG_CAP] = {0};
      for (U32 i = 0; i < config_count; i++)
      {
        order[i] = i;
      }
      for (U32 i = config_count - 1; i > 0; i--)
      {
        U32 pick = (U32)(bench_rng_next(&order_rng) % (i + 1));
        U32 held = order[i];
        order[i] = order[pick];
        order[pick] = held;
      }
      for (U32 position = 0; position < config_count; position++)
      {
        U32 c = order[position];
        pc_apply_config(&configs[c]);
        PC_Sample sample = pc_take_sample(database, query->sql);
        pc_log_sample(arena, &csv, q, configs[c].name, (S32)round, position + 1, &sample);
        host[(U64)c * rounds + round] = sample.host_ms;
        kernel[(U64)c * rounds + round] = sample.kernel_ms;
        if (sample.rows != first[0].rows || sample.checksum != first[0].checksum || sample.value != first[0].value)
        {
          *failures += 1;
          bench_report_warn(report, "query %llu, round %u: %.*s differs from %.*s", q, round, str8_varg(configs[c].name), str8_varg(configs[0].name));
        }
      }
    }

    for (U32 c = 0; c < config_count; c++)
    {
      F64 host_median = pc_median(&host[(U64)c * rounds], rounds);
      F64 kernel_median = pc_median(&kernel[(U64)c * rounds], rounds);
      bench_report_row_begin(report);
      bench_report_cellf(report, "%llu", q);
      bench_report_cellf(report, "%.*s", str8_varg(configs[c].name));
      bench_report_cellf(report, "%.3f", first[c].host_ms);
      bench_report_cellf(report, "%.3f", host_median);
      bench_report_cellf(report, "%.3f", kernel_median);
      bench_report_cellf(report, "%.*s", str8_varg(kernels[c]));
      bench_report_cellf(report, "%.*s", str8_varg(query->label));
      bench_report_row_end(report);
      printf("query %3llu  %-16.*s first %9.3f  median host %8.3f  kernel %8.3f ms\n", q, str8_varg(configs[c].name), first[c].host_ms, host_median, kernel_median);
    }
    fflush(stdout);
  }

  g_gpu_kernel_profile.enabled = 0;
  if (!os_file_path_exists(str8_lit("bench_reports/")))
  {
    os_make_directory(str8_lit("bench_reports/"));
  }
  String8 joined = str8_list_join(arena, &csv, 0);
  os_write_data_to_file_path(str8_lit("bench_reports/perquery_samples.csv"), joined);
}
