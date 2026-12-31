//===- llvm-arm.cpp - Run the passes on LLVM IR and measure them ----------===//
// Prints one JSON line like miniopt. The input is what miniopt exports: each
// GEP has one index, and no block is unreachable.
#include "Counters.h"
#include "Passes.h"

#include "llvm/Bitcode/BitcodeWriter.h"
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
#include <functional>
#include <malloc.h>

using namespace llvm;

#define OPTIONS_STRUCT_DECL
#define OPTIONS_STRUCT_DEFS
#include "LLVMArmOptions.inc"

int main(int argc, char **argv) {
  InitLLVM x(argc, argv);
  // Only cl::opt can be positional.
  cl::opt<std::string> input_file(cl::Positional, cl::Required, cl::desc("<bitcode>"));
  static constexpr opt::LibraryOptionsParser parser(std::in_place_type<LLVMArmOptions>);
  cl::LibraryOptionsContext library_options;
  cl::parseCommandLineOptions(library_options, {&parser}, ArrayRef(argv, argc), "passes of miniopt on LLVM IR\n");
  const LLVMArmOptions &options = library_options.get<LLVMArmOptions>();

  bench::Counters c;
  LLVMContext ctx(&library_options);
  SMDiagnostic err;
  uint64_t rss_start = bench::rssAnonKiB(), rss_peak = 0;
  c.start();
  std::unique_ptr<Module> m = parseIRFile(input_file, err, ctx);
  bench::Sample read = c.stop();
  if (!m) {
    err.print("llvm-arm", errs());
    return 1;
  }
  miniopt::OwnedVec<Function *> funcs;
  uint64_t insts = 0;
  for (Function &f : *m)
    if (!f.isDeclaration()) {
      funcs.push(&f);
      insts += f.getInstructionCount();
    }

  malloc_trim(0);
  uint64_t rss_llvm = bench::rssAnonKiB();
  arm::CallTable calls(*m, {funcs.begin(), funcs.end()});
  arm::DomTree dt;
  arm::GVN gvn(m->getDataLayout(), calls, dt);
  arm::LICM licm(m->getDataLayout(), calls, dt);
  arm::InstCombine inst_combine(m->getDataLayout(), calls, dt);
  std::vector<std::function<bool(Function &)>> pipeline;
  for (StringRef name : options.passes) {
    if (name == "gvn")
      pipeline.push_back([&](Function &f) { return gvn.run(f); });
    else if (name == "instcombine")
      pipeline.push_back([&](Function &f) { return inst_combine.run(f); });
    else if (name == "licm")
      pipeline.push_back([&](Function &f) { return licm.run(f); });
    else {
      errs() << "llvm-arm: unknown pass " << name << '\n';
      return 1;
    }
  }
  bench::PeakRss rss;
  if (options.sample_rss)
    rss.start();
  c.start();
  for (Function *f : funcs)
    for (auto &pass : pipeline)
      pass(*f);
  bench::Sample run = c.stop();
  if (options.sample_rss)
    rss_peak = rss.stop();

  if (verifyModule(*m, &errs()))
    return 1;
  if (!options.output_file.empty()) {
    std::error_code ec;
    ToolOutputFile out(options.output_file, ec, sys::fs::OF_None);
    if (ec) {
      errs() << "llvm-arm: " << ec.message() << '\n';
      return 1;
    }
    if (options.emit_text)
      m->print(out.os(), nullptr);
    else
      WriteBitcodeToFile(*m, out.os());
    out.keep();
  }
  if (options.print_counts) {
    static const char *const fold_names[] = {
#define FOLD(Name) #Name,
#include "Passes/Folds.def"
    };
    errs() << "instcombine:";
    for (unsigned i = 0; i != miniopt::InstCombine::NumFolds; ++i)
      errs() << ' ' << fold_names[i] << ' ' << inst_combine.counts[i];
    errs() << "\ngvn: simplified " << gvn.stats.simplified << ", equal " << gvn.stats.equal << ", loads "
           << gvn.stats.loads << ", merged loads " << gvn.stats.merged_loads << ", stores " << gvn.stats.stores
           << "\nlicm: hoisted " << licm.stats.hoisted << ", loads " << licm.stats.loads << '\n';
  }
  outs() << "{\"valid\": " << (c.valid() ? "true" : "false") << ", \"insts\": " << insts
         << ", \"rss_start_kib\": " << rss_start << ", \"rss_llvm_kib\": " << rss_llvm
         << ", \"rss_peak_kib\": " << rss_peak << ", \"read\": " << bench::toJSON(read)
         << ", \"run\": " << bench::toJSON(run) << "}\n";
}
