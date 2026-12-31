//===- LoadSpeculation.h - Loads of selected addresses ---------*- C++ -*-===//
#pragma once

#include "Passes/Memory.h"

namespace miniopt {
// load (select C, A, B) -> select C, (load A), (load B), as in std::max. The
// slots of arguments no longer need an address then.
class LoadSpeculation {
  const ModuleInfo &m;
  Temp &temp;
  AliasAnalysis aa;
  bool is_ready = false;
  // Of the addresses that are loaded.
  Vec<unsigned> alignments;

  bool canLoad(const Func &f, OpId ptr, OpId load, unsigned &budget);
  OpId insertLoads(Func &f, OpId ptr, OpId load, uint32_t &num_loads);

public:
  LoadSpeculation(const ModuleInfo &m, Temp &temp) : m(m), temp(temp), aa(m, temp) {}
  // The value of `load`, or none if its address is no select or an address may
  // be invalid.
  OpId run(Func &f, OpId load);
};
} // namespace miniopt
