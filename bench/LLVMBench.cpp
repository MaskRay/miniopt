//===- LLVMBench.cpp - Run an LLVM pass pipeline and measure it -----------===//
// Prints one JSON line. The pass counters exclude reading and writing bitcode.
#include "Counters.h"

#include "llvm/Analysis/CGSCCPassManager.h"
#include "llvm/Analysis/LoopAnalysisManager.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Option/LibraryOptions.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/LibraryOptionsContext.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Target/TargetMachine.h"

#include <optional>

using namespace llvm;

#define OPTIONS_STRUCT_DECL
#define OPTIONS_STRUCT_DEFS
#include "LLVMBenchOptions.inc"

static uint64_t countInstructions(const Module &m) {
  uint64_t n = 0;
  for (const Function &f : m)
    n += f.getInstructionCount();
  return n;
}

int main(int argc, char **argv) {
  InitLLVM x(argc, argv);
  ExitOnError exit_on_err("llvm-bench: ");
  InitializeAllTargets();
  InitializeAllTargetMCs();
  InitializeAllAsmPrinters();
  InitializeAllAsmParsers();
  // Only cl::opt can be positional.
  cl::opt<std::string> input_file(cl::Positional, cl::Required, cl::desc("<bitcode>"));
  static constexpr opt::LibraryOptionsParser parser(std::in_place_type<LLVMBenchOptions>);
  cl::LibraryOptionsContext library_options;
  cl::parseCommandLineOptions(library_options, {&parser}, ArrayRef(argv, argc), "measure an LLVM pass pipeline\n");
  const LLVMBenchOptions &options = library_options.get<LLVMBenchOptions>();

  std::string passes = options.pipeline.str();
  if (StringRef(passes).starts_with("@")) {
    auto buf = exit_on_err(errorOrToExpected(MemoryBuffer::getFile(passes.substr(1))));
    passes = buf->getBuffer().trim().str();
  }

  bench::Counters c;
  LLVMContext ctx(&library_options);
  SMDiagnostic err;
  c.start();
  std::unique_ptr<Module> m = parseIRFile(input_file, err, ctx);
  bench::Sample read = c.stop();
  if (!m) {
    err.print("llvm-bench", errs());
    return 1;
  }

  std::string error;
  const Triple &tt = m->getTargetTriple();
  const Target *t = TargetRegistry::lookupTarget(tt, error);
  if (!t) {
    errs() << "llvm-bench: " << error << '\n';
    return 1;
  }
  std::unique_ptr<TargetMachine> tm(
      t->createTargetMachine(tt, "", "", TargetOptions(), Reloc::PIC_, std::nullopt, CodeGenOptLevel::Default));

  uint64_t insts_before = countInstructions(*m);
  uint64_t rss_before = bench::rssAnonKiB(), rss_peak = 0;
  bench::Sample run;
  {
    LoopAnalysisManager lam;
    FunctionAnalysisManager fam;
    CGSCCAnalysisManager cgam;
    ModuleAnalysisManager mam;
    PassBuilder pb(ctx, tm.get());
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    ModulePassManager mpm;
    if (!passes.empty())
      exit_on_err(pb.parsePassPipeline(mpm, passes));
    bench::PeakRss rss;
    if (options.sample_rss)
      rss.start();
    c.start();
    mpm.run(*m, mam);
    run = c.stop();
    if (options.sample_rss)
      rss_peak = rss.stop();
  }

  bench::Sample write;
  if (!options.output_file.empty()) {
    std::error_code ec;
    ToolOutputFile out(options.output_file, ec, sys::fs::OF_None);
    if (ec) {
      errs() << "llvm-bench: " << ec.message() << '\n';
      return 1;
    }
    c.start();
    WriteBitcodeToFile(*m, out.os());
    out.os().flush();
    write = c.stop();
    out.keep();
  }
  outs() << "{\"valid\": " << (c.valid() ? "true" : "false") << ", \"insts_before\": " << insts_before
         << ", \"insts_after\": " << countInstructions(*m) << ", \"rss_before_kib\": " << rss_before
         << ", \"rss_peak_kib\": " << rss_peak << ", \"read\": " << bench::toJSON(read)
         << ", \"run\": " << bench::toJSON(run) << ", \"write\": " << bench::toJSON(write) << "}\n";
}
