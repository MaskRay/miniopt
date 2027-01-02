//===- miniopt.cpp - Optimize bitcode with miniopt and measure it ---------===//
// Prints one JSON line. The pass counters exclude the conversions.
#include "Bitcode/Bitcode.h"
#include "Counters.h"
#include "Passes/Passes.h"

#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Option/LibraryOptions.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/LibraryOptionsContext.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/ToolOutputFile.h"
#include <malloc.h>

using namespace llvm;
using namespace miniopt;

#define OPTIONS_STRUCT_DECL
#define OPTIONS_STRUCT_DEFS
#include "MinioptOptions.inc"

const char *const default_passes[] = {
    "lower-expect",
    "inline",
    "sroa",
    "simplifycfg",
    "tail-recursion",
    "loop-rotate",
    "loop-unroll",
    "sroa",
    "instcombine",
    "expand-strcmp",
    "jump-threading",
    "gvn",
    "licm",
    "register-promotion",
    "indvar-widen",
    "simplifycfg",
    "loop-deletion",
    "comparisons-to-switch",
    "switch-to-lookup",
    "loop-vectorize",
    "simplifycfg",
    "tail-calls",
    "memory-records",
};

static void check(const Func &f, const ModuleInfo &m, StringRef name, StringRef when) {
  std::string error = verify(f, m);
  if (error.empty())
    return;
  errs() << print(f) << "miniopt: " << name << " after " << when << ": " << error << '\n';
  exit(1);
}

// Whether `li` has the loops of `f`.
static bool isCurrent(const LoopInfo &li, const DomTree &dt, Func &f) {
  DomTree new_tree;
  LoopInfo new_loops;
  new_tree.compute(f);
  new_loops.require(f, new_tree);
  auto header_of = [](const LoopInfo &li, const DomTree &dt, uint32_t n) {
    uint32_t loop = li.loop_of[n];
    return loop == LoopInfo::none ? BlockId::None : dt.rpo[li.loops[loop].header];
  };
  for (uint32_t i = 0; i != dt.rpo.size(); ++i)
    if (header_of(li, dt, i) != header_of(new_loops, new_tree, new_tree.number[dt.rpo[i]]))
      return false;
  return true;
}

template <class T> static void run(PassContext &c, Func &f) { T(c).run(f); }

struct NamedPass {
  StringRef name;
  void (*run)(PassContext &c, Func &f);
};
constexpr NamedPass all_passes[] = {
    {"lower-expect", run<LowerExpect>},
    {"inline", run<Inliner>},
    {"sroa", run<SROA>},
    {"simplifycfg", run<SimplifyCFG>},
    {"comparisons-to-switch", run<ComparisonsToSwitch>},
    {"switch-to-lookup", run<SwitchToLookup>},
    {"tail-calls", run<TailCalls>},
    {"tail-recursion", run<TailRecursion>},
    {"loop-rotate", run<LoopRotate>},
    {"loop-unroll", run<LoopUnroll>},
    {"instcombine", run<InstCombine>},
    {"expand-strcmp", run<ExpandStrcmp>},
    {"jump-threading", run<JumpThreading>},
    {"gvn", run<GVN>},
    {"licm", run<LICM>},
    {"loop-deletion", run<LoopDeletion>},
    {"register-promotion",
     [](PassContext &c, Func &f) {
       // A branch around a store that is gone can become a select.
       if (RegisterPromotion(c).run(f))
         SimplifyCFG(c).run(f);
     }},
    {"indvar-widen", run<IndVarWiden>},
    {"loop-vectorize", run<LoopVectorize>},
    {"memory-records", run<MemoryRecords>},
};

// Lets parsers read zeros behind the end.
static void addPadding(SmallVectorImpl<char> &bytes) {
  bytes.append(sizeof(uint64_t), 0);
  bytes.truncate(bytes.size() - sizeof(uint64_t));
}

static bool readInput(StringRef path, SmallVectorImpl<char> &bytes) {
  uint64_t size = 0;
  sys::fs::file_t fd = sys::fs::getStdinHandle();
  if (path != "-") {
    Expected<sys::fs::file_t> file = sys::fs::openNativeFileForRead(path);
    if (!file || sys::fs::file_size(path, size)) {
      consumeError(file.takeError());
      return false;
    }
    fd = *file;
  }
  // One more byte tells the end.
  if (Error e = sys::fs::readNativeFileToEOF(fd, bytes, size + sizeof(uint64_t) + 1)) {
    consumeError(std::move(e));
    return false;
  }
  addPadding(bytes);
  return true;
}

// Replaces text by bitcode.
static bool assemble(StringRef path, SmallVectorImpl<char> &bytes, LLVMContext &ctx) {
  SMDiagnostic err;
  std::unique_ptr<Module> m = parseIR(MemoryBufferRef({bytes.data(), bytes.size()}, path), err, ctx);
  if (!m) {
    err.print("miniopt", errs());
    return false;
  }
  if (verifyModule(*m, &errs())) {
    errs() << "miniopt: " << path << ": the module is broken\n";
    return false;
  }
  bytes.clear();
  raw_svector_ostream os(bytes);
  WriteBitcodeToFile(*m, os);
  addPadding(bytes);
  return true;
}

static void printCounts(const Statistics &s) {
  static const char *const fold_names[] = {
#define FOLD(Name) #Name,
#include "Passes/Folds.def"
  };
  errs() << "instcombine:";
  for (unsigned i = 0; i != InstCombine::NumFolds; ++i)
    errs() << ' ' << fold_names[i] << ' ' << s.folds[i];
  errs() << "\ngvn: simplified " << s.gvn.simplified << ", equal " << s.gvn.equal << ", loads " << s.gvn.loads
         << ", merged loads " << s.gvn.merged_loads << ", stores " << s.gvn.stores << "\nlicm: hoisted "
         << s.licm.hoisted << ", loads " << s.licm.loads << "\nloop-rotate: rotated " << s.loop_rotate.rotated
         << ", copied " << s.loop_rotate.copied << ", hoisted " << s.loop_rotate.hoisted << "\nloop-unroll: unrolled "
         << s.loop_unroll.unrolled << ", iterations " << s.loop_unroll.iterations << ", copied " << s.loop_unroll.copied
         << "\njump-threading: threaded " << s.threaded << ", copied " << s.threading_copied
         << "\ntail-recursion: " << s.tail_recursions << "\ntail-calls: marked " << s.tail_calls
         << "\nregister-promotion: " << s.promoted << "\nloop-deletion: " << s.deleted_loops
         << "\nindvar-widen: widened " << s.widened << ", removed " << s.extensions << "\nloop-vectorize: vectorized "
         << s.vectorized << "\nswitch-to-lookup: " << s.lookups << '\n';
}

int main(int argc, char **argv) {
  InitLLVM x(argc, argv);
  // Only cl::opt can be positional.
  cl::opt<std::string> input_file(cl::Positional, cl::Required, cl::desc("<bitcode>"));
  static constexpr opt::LibraryOptionsParser parser(std::in_place_type<MinioptOptions>);
  cl::LibraryOptionsContext library_options;
  cl::parseCommandLineOptions(library_options, {&parser}, ArrayRef(argv, argc), "optimize bitcode with miniopt\n");
  const MinioptOptions &options = library_options.get<MinioptOptions>();
  SmallVector<StringRef> names(options.passes);
  if (names.size() == 1 && names[0] == "default")
    names.assign(std::begin(default_passes), std::end(default_passes));
  SmallVector<NamedPass> passes;
  for (StringRef name : names) {
    const NamedPass *pass = find_if(all_passes, [&](const NamedPass &p) { return p.name == name; });
    if (pass == std::end(all_passes)) {
      errs() << "miniopt: unknown pass " << name << '\n';
      return 1;
    }
    passes.push_back(*pass);
  }
  // Passes from this one on run when no function will be inlined any more:
  // loop-vectorize and what prepares for it.
  size_t num_early = find(names, "loop-vectorize") - names.begin();
  if (num_early != names.size())
    while (num_early && (names[num_early - 1] == "simplifycfg" || names[num_early - 1] == "loop-deletion" ||
                         names[num_early - 1] == "comparisons-to-switch" || names[num_early - 1] == "switch-to-lookup"))
      --num_early;
  for (size_t i = num_early; i != names.size(); ++i)
    if (names[i] == "inline")
      num_early = i + 1;
  if (options.num_threads > 1 &&
      (options.bisect_limit != ~0u || options.print_bisect || options.print_counts || !is_contained(names, "inline"))) {
    errs() << "miniopt: -threads needs the inline pass and excludes -bisect-limit, -print-bisect and -print-counts\n";
    return 1;
  }

  bench::Counters c;
  bench::Sample read, import;
  uint64_t bytes = 0, ops = 0, rss_read = 0;
  SmallVector<char, 0> input;
  LLVMContext ctx(&library_options);

  c.start();
  ThreadPool pool(options.num_threads);
  std::vector<Func> cores;
  if (!readInput(input_file, input)) {
    errs() << "miniopt: cannot read " << input_file << '\n';
    return 1;
  }
  // Only LLVM reads text.
  if (!isBitcode(reinterpret_cast<const uint8_t *>(input.begin()), reinterpret_cast<const uint8_t *>(input.end())) &&
      !assemble(input_file, input, ctx))
    return 1;
  Bitcode bitcode;
  // Why the module is not understood, or null. Then no function is imported, and
  // the output is the input.
  const char *reason =
      bitcode.read({reinterpret_cast<const uint8_t *>(input.data()), input.size()}, "LLVM" LLVM_VERSION_STRING);
  read = c.stop();
  malloc_trim(0);
  rss_read = bench::rssAnonKiB();
  if (!reason) {
    c.start();
    cores = std::vector<Func>(bitcode.numFunctions());
    reason = bitcode.import(cores, pool);
    import = c.stop();
  }
  if (reason) {
    errs() << "miniopt: " << input_file << ": not optimized: " << reason << '\n';
    cores.clear();
  }
  ModuleInfo &info = bitcode.info;
  auto name_of = [&](uint32_t i) -> StringRef { return bitcode.name(i); };
  malloc_trim(0);
  uint64_t rss_core = bench::rssAnonKiB();
  for (unsigned i = 0; i != cores.size(); ++i) {
    bytes += cores[i].bytes();
    ops += cores[i].numOps();
    if (options.print)
      errs() << name_of(i) << ":\n" << print(cores[i]);
    if (options.verify)
      check(cores[i], info, name_of(i), "the import");
  }

  bench::PeakRss rss;
  uint64_t rss_peak = 0;
  if (options.sample_rss)
    rss.start();
  OwnedVec<bool> is_dead;
  is_dead.assign(cores.size(), false);
  c.start();
  std::unique_ptr<CallGraph> graph;
  if (!reason && is_contained(names, "inline"))
    graph = std::make_unique<CallGraph>(info, cores);
  std::vector<PassContext> contexts;
  for (unsigned i = 0; i != pool.size(); ++i)
    contexts.push_back({info, pool.arena(i), graph.get(), {}, {}, {}, {}});
  unsigned bisect = 0;
  // Runs passes [begin, end) on function i. After the early ones, records what
  // its callers and the call graph need to know about it.
  auto run_on = [&](PassContext &pc, uint32_t i, size_t begin, size_t end) {
    Func &core = cores[i];
    StringRef name = name_of(i);
    for (size_t p = begin; p != end; ++p) {
      if (options.print_bisect)
        errs() << "bisect " << bisect + 1 << ": " << names[p] << " on " << name << '\n';
      if (options.bisect_limit != ~0u && bisect++ >= options.bisect_limit)
        break;
      passes[p].run(pc, core);
      pc.arena.temp.reset();
      if (options.verify) {
        check(core, info, name, names[p]);
        if (pc.dt.of == &core && !pc.dt.isCurrent(core)) {
          errs() << "miniopt: " << name << " after " << names[p] << ": the dominator tree is out of date\n";
          exit(1);
        }
        if (pc.dt.of == &core && pc.dt.has_loops && !isCurrent(pc.li, pc.dt, core)) {
          errs() << "miniopt: " << name << " after " << names[p] << ": the loops are out of date\n";
          exit(1);
        }
      }
    }
    if (graph && !begin) {
      Inliner(pc).summarize(core);
      CallEffects(pc).run(core);
      pc.arena.temp.reset();
      graph->recordReferences(core);
    }
  };
  // Callees before their callers, which then inline optimized code.
  if (!graph || pool.size() == 1) {
    for (uint32_t i = 0; i != cores.size(); ++i)
      run_on(contexts[0], graph ? graph->order[i] : i, 0, num_early);
  } else {
    Scheduler scheduler(*graph, cores);
    pool.parallelFor(pool.size(), [&](unsigned thread, uint32_t) {
      for (uint32_t i = scheduler.none; (i = scheduler.next(i)) != scheduler.none;) {
        cores[i].setArena(pool.arena(thread));
        run_on(contexts[thread], i, 0, num_early);
      }
    });
  }
  if (graph) {
    graph->findDead(is_dead);
    graph->removeUnreadStores(cores, is_dead);
  }
  // The late passes do not look at other functions.
  if (num_early < passes.size())
    pool.parallelFor(cores.size(), [&](unsigned thread, uint32_t i) {
      if (is_dead[i])
        return;
      cores[i].setArena(pool.arena(thread));
      run_on(contexts[thread], i, num_early, passes.size());
    });
  if (!reason)
    pool.parallelFor(cores.size(), [&](unsigned thread, uint32_t i) {
      if (is_dead[i])
        return;
      cores[i].setArena(pool.arena(thread));
      expandMinMax(cores[i], info);
    });
  bench::Sample run = c.stop();
  if (options.sample_rss)
    rss_peak = rss.stop();

  OwnedVec<CallGraph::Call> inlined;
  for (const PassContext &pc : contexts)
    inlined.append(pc.inlined);
  // A callee has all its attributes before it is merged into a caller.
  if (pool.size() > 1)
    stable_sort(inlined, [&](auto x, auto y) { return graph->position[x.caller] < graph->position[y.caller]; });
  c.start();
  BitWriter bits;
  for (auto [caller, callee] : inlined)
    bitcode.mergeAttributes(caller, callee);
  StringRef output(input.data(), input.size());
  if (!reason) {
    bitcode.write(bits, cores, is_dead, pool);
    output = StringRef(reinterpret_cast<const char *>(bits.contents().data()), bits.contents().size_bytes());
  }
  bench::Sample exported = c.stop();

  bench::Sample write;
  if (!options.output_file.empty()) {
    std::error_code ec;
    ToolOutputFile out(options.output_file, ec, sys::fs::OF_None);
    if (ec) {
      errs() << "miniopt: " << ec.message() << '\n';
      return 1;
    }
    c.start();
    if (options.emit_text)
      ExitOnError("miniopt: ")(parseBitcodeFile({output, input_file}, ctx))->print(out.os(), nullptr);
    else
      out.os() << output;
    out.os().flush();
    write = c.stop();
    out.keep();
  }
  if (options.print_counts) {
    const Statistics &s = contexts[0].stats;
    printCounts(s);
    if (graph)
      errs() << "inline: inlined " << s.inlined << ", copied " << s.inline_copied << ", deleted "
             << std::ranges::count(is_dead, true) << '\n';
  }
  if (options.print_stats)
    outs() << "{\"valid\": " << (c.valid() ? "true" : "false") << ", \"insts\": " << bitcode.num_insts
           << ", \"ops\": " << ops << ", \"bytes\": " << bytes << ", \"rss_llvm_kib\": " << rss_read
           << ", \"rss_core_kib\": " << rss_core << ", \"rss_peak_kib\": " << rss_peak
           << ", \"read\": " << bench::toJSON(read) << ", \"import\": " << bench::toJSON(import)
           << ", \"run\": " << bench::toJSON(run) << ", \"export\": " << bench::toJSON(exported)
           << ", \"write\": " << bench::toJSON(write) << "}\n";
}
