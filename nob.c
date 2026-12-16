#define NOB_IMPLEMENTATION
#define NOB_EXPERIMENTAL_DELETE_OLD
#include "nob.h"

#define SRC_FOLDER "src"
#define BUILD_FOLDER "build"
#define OBJ_FOLDER BUILD_FOLDER "/obj"
#define BIN_OUTPUT BUILD_FOLDER "/noll"

static Nob_File_Paths sources = {0};
static Nob_File_Paths core_sources = {0};
static Nob_File_Paths headers = {0};

static bool is_main_source(const char *path) {
  return strcmp(nob_path_name(path), "main.c") == 0;
}

static bool collect_source(Nob_Walk_Entry entry) {
  if (entry.type == NOB_FILE_REGULAR) {
    Nob_String_View path = nob_sv_from_cstr(entry.path);
    if (nob_sv_ends_with_cstr(path, ".c")) {
      char *copy = strdup(entry.path);
      nob_da_append(&sources, copy);
      if (!is_main_source(entry.path)) {
        nob_da_append(&core_sources, copy);
      }
    }
  }
  return true;
}

static bool collect_header(Nob_Walk_Entry entry) {
  if (entry.type == NOB_FILE_REGULAR) {
    Nob_String_View path = nob_sv_from_cstr(entry.path);
    if (nob_sv_ends_with_cstr(path, ".h")) {
      nob_da_append(&headers, strdup(entry.path));
    }
  }
  return true;
}

static const char *get_obj_path(const char *src) {
  return nob_temp_sprintf(OBJ_FOLDER "/%s.o", nob_path_name(src));
}

static void print_usage(const char *prog) {
  nob_log(NOB_INFO, "Usage: %s [options]", prog);
  nob_log(NOB_INFO, "  -r, --run           Build and run");
  nob_log(NOB_INFO, "  -t, --test          Build and run tests");
  nob_log(NOB_INFO, "  -h, --help          Show this help");
}

int main(int argc, char **argv) {
  NOB_GO_REBUILD_URSELF(argc, argv);
  bool do_run = false;
  bool do_test = false;
  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    if (strcmp("-r", arg) == 0 || strcmp("--run", arg) == 0)
      do_run = true;
    else if (strcmp("-t", arg) == 0 || strcmp("--test", arg) == 0)
      do_test = true;
    else if (strcmp("-h", arg) == 0 || strcmp("--help", arg) == 0) {
      print_usage(argv[0]);
      return 0;
    } else {
      nob_log(NOB_ERROR, "Unknown argument: %s", arg);
      print_usage(argv[0]);
      return 1;
    }
  }

  if (!nob_mkdir_if_not_exists(BUILD_FOLDER))
    return 1;
  if (!nob_mkdir_if_not_exists(OBJ_FOLDER))
    return 1;

  sources.count = 0;
  core_sources.count = 0;
  if (!nob_walk_dir(SRC_FOLDER, collect_source)) {
    nob_log(NOB_ERROR, "Failed to walk source directory: %s", SRC_FOLDER);
    return 1;
  }

  headers.count = 0;
  if (!nob_walk_dir("include", collect_header)) {
    nob_log(NOB_ERROR, "Failed to walk include directory");
    return 1;
  }

  if (sources.count == 0) {
    nob_log(NOB_ERROR, "No .c files found in %s/", SRC_FOLDER);
    return 1;
  }

  bool any_compiled = false;
  Nob_Procs procs = {0};
  size_t max_procs = nob_nprocs() ? nob_nprocs() : 4;

  for (size_t i = 0; i < sources.count; ++i) {
    const char *src = sources.items[i];
    const char *obj = get_obj_path(src);

    Nob_File_Paths inputs = {0};
    nob_da_append(&inputs, src);
    for (size_t h = 0; h < headers.count; h++) {
      nob_da_append(&inputs, headers.items[h]);
    }

    if (nob_needs_rebuild(obj, inputs.items, inputs.count)) {
      Nob_Cmd cmd = {0};
      nob_cc(&cmd);
      nob_cmd_append(&cmd, "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-g");
      nob_cmd_append(&cmd, "-Iinclude");
      nob_cmd_append(&cmd, "-c", src);
      nob_cmd_append(&cmd, "-o", obj);

      if (!nob_cmd_run(&cmd, .async = &procs, .max_procs = max_procs)) {
        return 1;
      }
      any_compiled = true;
    }
  }

  if (!nob_procs_wait_and_reset(&procs)) {
    return 1;
  }

  Nob_File_Paths objs = {0};
  Nob_File_Paths core_objs = {0};
  for (size_t i = 0; i < sources.count; ++i) {
    const char *src = sources.items[i];
    char *obj = strdup(get_obj_path(src));
    nob_da_append(&objs, obj);
    if (!is_main_source(src)) {
      nob_da_append(&core_objs, obj);
    }
  }

  bool needs_link =
      any_compiled || !nob_file_exists(BIN_OUTPUT) ||
      nob_needs_rebuild(BIN_OUTPUT, (const char **)objs.items, objs.count) != 0;

  if (needs_link) {
    nob_log(NOB_INFO, "Linking %s...", BIN_OUTPUT);
    Nob_Cmd cmd = {0};
    nob_cc(&cmd);
    nob_cmd_append(&cmd, "-g", "-o", BIN_OUTPUT);
    for (size_t i = 0; i < objs.count; ++i) {
      nob_cmd_append(&cmd, objs.items[i]);
    }
    nob_cmd_append(&cmd, "-lm");

    if (!nob_cmd_run(&cmd)) {
      return 1;
    }
    nob_log(NOB_INFO, "Build successful!");
  } else {
    nob_log(NOB_INFO, "Binaries are up to date.");
  }

  {
    const char *runtime_src = "runtime/noll_runtime.c";
    const char *runtime_obj = OBJ_FOLDER "/noll_runtime.o";
    const char *runtime_free_obj = OBJ_FOLDER "/noll_runtime_free.o";
    const char *runtime_deps[] = {runtime_src, "include/noll_runtime.h"};
    int runtime_rebuild = nob_needs_rebuild(runtime_obj, runtime_deps, 2);
    int runtime_free_rebuild = nob_needs_rebuild(runtime_free_obj, runtime_deps, 2);
    if (runtime_rebuild || runtime_free_rebuild) {
      Nob_Cmd cmd = {0};
      nob_cc(&cmd);
      nob_cmd_append(&cmd, "-std=c11", "-O2", "-fPIC", "-Iinclude", "-c", runtime_src, "-o", runtime_obj);
      if (!nob_cmd_run(&cmd)) {
        return 1;
      }
      Nob_Cmd free_cmd = {0};
      nob_cc(&free_cmd);
      nob_cmd_append(&free_cmd, "-std=c11", "-O2", "-fPIC", "-Iinclude", "-DNOLL_FREESTANDING", "-fno-stack-protector", "-fno-builtin", "-nostdlib", "-c", runtime_src, "-o", runtime_free_obj);
      if (!nob_cmd_run(&free_cmd)) {
        return 1;
      }
      Nob_Cmd ar_cmd = {0};
      nob_cmd_append(&ar_cmd, "ar", "rcs", BUILD_FOLDER "/libnollruntime.a", runtime_obj);
      if (!nob_cmd_run(&ar_cmd)) {
        return 1;
      }
      Nob_Cmd free_ar_cmd = {0};
      nob_cmd_append(&free_ar_cmd, "ar", "rcs", BUILD_FOLDER "/libnollruntime_free.a", runtime_free_obj);
      if (!nob_cmd_run(&free_ar_cmd)) {
        return 1;
      }
    }
    /* BIN_OUTPUT is already build/noll. */
  }

  if (do_test) {
    Nob_File_Paths test_srcs = {0};
    if (!nob_mkdir_if_not_exists("build/tests"))
      return 1;
    Nob_File_Paths children = {0};
    if (nob_read_entire_dir("tests", &children)) {
      for (size_t c = 0; c < children.count; c++) {
        const char *p = children.items[c];
        if (nob_sv_ends_with_cstr(nob_sv_from_cstr(p), ".c"))
          nob_da_append(&test_srcs, strdup(nob_temp_sprintf("tests/%s", p)));
      }
    }

    Nob_File_Paths test_deps = {0};
    for (size_t h = 0; h < headers.count; h++)
      nob_da_append(&test_deps, headers.items[h]);
    for (size_t j = 0; j < core_sources.count; j++)
      nob_da_append(&test_deps, core_sources.items[j]);
    for (size_t j = 0; j < core_objs.count; j++)
      nob_da_append(&test_deps, core_objs.items[j]);

    Nob_Procs test_procs = {0};
    size_t test_max_procs = nob_nprocs() ? nob_nprocs() : 4;
    for (size_t i = 0; i < test_srcs.count; i++) {
      const char *src = test_srcs.items[i];
      Nob_String_View name = nob_sv_from_cstr(nob_path_name(src));
      name.count -= 2;
      const char *bin =
          nob_temp_sprintf("build/tests/%.*s", (int)name.count, name.data);

      Nob_File_Paths deps = {0};
      for (size_t d = 0; d < test_deps.count; d++)
        nob_da_append(&deps, test_deps.items[d]);
      nob_da_append(&deps, src);

      int rebuild = nob_needs_rebuild(bin, deps.items, deps.count);
      if (rebuild == 0) {
        nob_log(NOB_INFO, "Test up to date: %s", bin);
        continue;
      }
      if (rebuild < 0)
        return 1;

      Nob_Cmd cmd = {0};
      nob_cc(&cmd);
      nob_cmd_append(&cmd, "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-g",
                     "-Iinclude");
      nob_cmd_append(&cmd, "-o", bin, src);
      for (size_t j = 0; j < core_sources.count; j++) {
        nob_cmd_append(&cmd, core_sources.items[j]);
      }
      nob_cmd_append(&cmd, "-lm");
      if (!nob_cmd_run(&cmd, .async = &test_procs, .max_procs = test_max_procs))
        return 1;
    }
    if (!nob_procs_wait_and_reset(&test_procs))
      return 1;

    for (size_t i = 0; i < test_srcs.count; i++) {
      const char *src = test_srcs.items[i];
      Nob_String_View name = nob_sv_from_cstr(nob_path_name(src));
      name.count -= 2;
      const char *bin =
          nob_temp_sprintf("build/tests/%.*s", (int)name.count, name.data);
      nob_log(NOB_INFO, "Running %s", bin);
      Nob_Cmd run = {0};
      nob_cmd_append(&run, bin);
      if (!nob_cmd_run(&run, .async = &test_procs, .max_procs = test_max_procs))
        return 1;
    }
    if (!nob_procs_wait_and_reset(&test_procs))
      return 1;
    nob_log(NOB_INFO, "Tests passed.");
  }

  if (do_run) {
    Nob_Cmd run_cmd = {0};
    nob_cmd_append(&run_cmd, BIN_OUTPUT);
    if (!nob_cmd_run(&run_cmd)) {
      return 1;
    }
  }

  return 0;
}
