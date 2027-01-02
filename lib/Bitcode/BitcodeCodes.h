//===- BitcodeCodes.h - Numbers and fields of records -----------*- C++ -*-===//
// The numbers have LLVM's names, but for the prefixes.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <span>

namespace miniopt::bitcode {
// A record has the sign of an integer in bit 0.
inline uint64_t encodeSigned(int64_t x) { return x >= 0 ? uint64_t(x) << 1 : -uint64_t(x) << 1 | 1; }
inline int64_t decodeSigned(uint64_t x) { return x == 1 ? INT64_MIN : x & 1 ? -int64_t(x >> 1) : int64_t(x >> 1); }

enum BlockCode : unsigned {
  BlockInfoBlock = 0,
  ModuleBlock = 8,
  ParamAttrBlock,
  ParamAttrGroupBlock,
  ConstantsBlock,
  FunctionBlock,
  IdentificationBlock,
  ValueSymtabBlock,
  MetadataBlock,
  MetadataAttachmentBlock,
  TypeBlock,
  UseListBlock,
  SummaryBlock = 20,
  OperandBundleTagsBlock,
  MetadataKindBlock,
  StrtabBlock,
  SymtabBlock = 25,
  SyncScopeNamesBlock,
};

enum ModuleCode : unsigned {
  Version = 1,
  Triple,
  DataLayout,
  Asm,
  SectionName,
  GlobalVar = 7,
  Function,
  GCName = 11,
  Comdat,
  VSTOffset,
  Alias,
  SourceFilename = 16,
  Hash,
  IFunc,
  AsmProperty,
  GUIDList,
};

// Where the record of a global value has a slice of the string table that names
// its partition.
inline unsigned partitionField(unsigned code) {
  return code == GlobalVar ? 16 : code == ModuleCode::Function ? 19 : code == ModuleCode::Alias ? 11 : 8;
}

enum TypeCode : unsigned {
  NumEntry = 1,
  Void,
  Float,
  Double,
  Label,
  Opaque,
  Integer,
  Half = 10,
  ArrayType,
  Vector,
  X86FP80,
  FP128,
  PPCFP128,
  Metadata,
  StructAnon = 18,
  StructName,
  StructNamed,
  FunctionType,
  Token,
  BFloat,
  X86AMX,
  OpaquePointer,
  TargetType,
  Byte,
};

enum ConstantCode : unsigned {
  SetType = 1,
  Null,
  Undef,
  ConstInteger,
  WideInteger,
  ConstFloat,
  Aggregate,
  String,
  CString,
  CEBinop,
  CECast,
  CEExtractElt = 14,
  CEInsertElt,
  CEShuffleVec,
  CEShuffleVecEx = 19,
  Data = 22,
  Poison = 26,
  DSOLocalEquivalent,
  NoCFI = 29,
  InlineAsm,
  CEGEPWithInRange,
  CEGEP,
};

enum MetadataCode : unsigned {
  MDValue = 2,
  MDNode,
  MDName,
  MDDistinctNode,
  MDKind,
  MDLocation,
  MDNamedNode = 10,
  MDAttachment,
  MDSubrange = 13,
  MDEnumerator,
  MDBasicType,
  MDFile,
  MDDerivedType,
  MDCompositeType,
  MDSubroutineType,
  MDCompileUnit,
  MDSubprogram,
  MDLexicalBlock,
  MDLexicalBlockFile,
  MDNamespace,
  MDTemplateType,
  MDTemplateValue,
  MDGlobalVar,
  MDLocalVar,
  MDExpression,
  MDImportedEntity = 31,
  MDMacro = 33,
  MDMacroFile,
  MDStrings = 35,
  MDGlobalDeclAttachment,
  MDGlobalVarExpr,
  MDIndexOffset,
  MDIndex,
  MDLabel,
  MDStringType,
  MDCommonBlock = 44,
  MDGenericSubrange,
  MDArgList,
  MDAssignID,
  MDSubrangeType,
  MDFixedPointType,
};

// The first kinds of metadata always have these numbers.
enum MetadataKind : unsigned {
  KindDbg = 0,
  KindTBAA = 1,
  KindProf = 2,
  KindAliasScope = 7,
  KindNoAlias = 8,
  KindLoop = 18,
  KindAbsoluteSymbol = 21,
  KindInlineHistory = 49
};

// The operations of a DIExpression.
enum DwarfOp : unsigned {
  DwDeref = 0x06,
  DwConstu = 0x10,
  DwConsts,
  DwMinus = 0x1c,
  DwPlusUconst = 0x23,
  DwBreg0 = 0x70,
  DwBreg31 = 0x8f,
  DwRegx = 0x90,
  DwBregx = 0x92,
  DwDerefSize = 0x94,
  DwXDerefSize,
  DwStackValue = 0x9f,
  DwFragment = 0x1000,
  DwConvert,
  DwTagOffset,
  DwEntryValue,
  DwArg = 0x1005,
  DwExtractBitsSExt,
  DwExtractBitsZExt
};

enum FunctionCode : unsigned {
  DeclareBlocks = 1,
  InstBinop,
  InstCast,
  InstExtractElt = 6,
  InstInsertElt,
  InstShuffleVec,
  InstRet = 10,
  InstBr,
  InstSwitch,
  InstInvoke,
  InstUnreachable = 15,
  InstPhi,
  InstAlloca = 19,
  InstLoad,
  InstExtractVal = 26,
  InstInsertVal,
  InstCmp2,
  InstVSelect,
  DebugLocAgain = 33,
  InstCall,
  DebugLoc,
  InstFence,
  InstResume = 39,
  InstLoadAtomic = 41,
  InstGEP = 43,
  InstStore,
  InstStoreAtomic,
  InstCmpXchg,
  InstLandingPad,
  OperandBundle = 55,
  InstUnop,
  InstFreeze = 58,
  InstAtomicRMW,
  RecordValue = 61,
  RecordDeclare,
  RecordAssign,
  RecordValueSimple,
  RecordLabel,
  RecordDeclareValue,
};

// Bits of the convention field of a call.
enum : unsigned { CallTail = 0, CallConv = 1, CallMustTail = 14, CallExplicitType = 15, CallNoTail = 16, CallFMF = 17 };
enum : unsigned { InvokeExplicitType = 13 };

enum AttributeKind : unsigned {
  AttrAlignment = 1,
  AttrAlwaysInline = 2,
  AttrByVal = 3,
  AttrReadNone = 20,
  AttrReadOnly = 21,
  AttrInlineHint = 4,
  AttrMinSize = 6,
  AttrNaked = 7,
  AttrNoAlias = 9,
  AttrNoBuiltin = 10,
  AttrNoDuplicate = 12,
  AttrNoImplicitFloat = 13,
  AttrNoInline = 14,
  AttrNoUnwind = 18,
  AttrOptimizeForSize = 19,
  AttrReturnsTwice = 23,
  AttrStackProtect = 26,
  AttrStackProtectReq = 27,
  AttrStackProtectStrong = 28,
  AttrStructRet = 29,
  AttrBuiltin = 35,
  AttrCold = 36,
  AttrOptimizeNone = 37,
  AttrDereferenceable = 41,
  AttrDereferenceableOrNull = 42,
  AttrConvergent = 43,
  AttrSafeStack = 44,
  AttrSpeculatable = 53,
  AttrStrictFP = 54,
  AttrShadowCallStack = 58,
  AttrSpeculativeLoadHardening = 59,
  AttrWillReturn = 61,
  AttrNoFree = 62,
  AttrNullPointerIsValid = 67,
  AttrNoUndef = 68,
  AttrMustProgress = 70,
  AttrNoProfile = 73,
  AttrPresplitCoroutine = 83,
  AttrMemory = 86,
  AttrCaptures = 102,
  AttrDenormalFPEnv = 106,
  AttrNoIPA = 109,
  AttrLikelyModuleLocal = 112,
};
// The kinds that say which sanitizers a function has.
inline constexpr unsigned sanitizer_attributes[] = {30, 31, 32, 55, 64, 93, 96, 97, 101, 104, 111};

// Calls `fn` for the fields of a constant that are values. Returns false if
// they are not known.
template <class T, class Fn> bool forEachValue(unsigned code, std::span<T> fields, Fn fn) {
  auto visit = [&](std::initializer_list<unsigned> positions, size_t size) {
    if (fields.size() < size)
      return false;
    for (unsigned i : positions)
      fn(fields[i]);
    return true;
  };
  switch (code) {
  case Null:
  case Undef:
  case Poison:
  case String:
  case CString:
  case Data:
  case InlineAsm:
    return true;
  case ConstInteger:
  case WideInteger:
  case ConstFloat:
    return !fields.empty();
  case Aggregate:
    for (T &x : fields)
      fn(x);
    return true;
  case CEBinop:
    return visit({1, 2}, 3);
  case CECast:
    return visit({2}, 3);
  case CEExtractElt:
    return visit({1, 3}, 4);
  case CEInsertElt:
    return visit({0, 1, 3}, 4);
  case CEShuffleVec:
    return visit({0, 1, 2}, 3);
  case CEShuffleVecEx:
    return visit({1, 2, 3}, 4);
  case DSOLocalEquivalent:
  case NoCFI:
    return visit({1}, 2);
  case CEGEP:
  case CEGEPWithInRange: {
    // The type, the flags, the range (its width, begin and end), and then pairs
    // of a type and a value.
    size_t first = code == CEGEP ? 2 : 5;
    if (fields.size() < first + 2 || (fields.size() - first) % 2 || (code == CEGEPWithInRange && fields[2] > 64))
      return false;
    for (size_t i = first + 1; i < fields.size(); i += 2)
      fn(fields[i]);
    return true;
  }
  default:
    return false;
  }
}

// Calls `fn` for the fields of a node that are other nodes, with 1 if the field
// is a node + 1 or 0 for none, and else with 0. Returns false if they are not
// known.
template <class T, class Fn> bool forEachNode(unsigned code, std::span<T> fields, Fn fn) {
  auto visit = [&](std::initializer_list<unsigned> positions) {
    for (unsigned i : positions)
      if (i < fields.size())
        fn(fields[i], 1);
    return true;
  };
  // Bit 1 of the first field: the size is a node.
  bool is_size_node = !fields.empty() && fields[0] & 2;
  switch (code) {
  case MDValue:
  case MDExpression:
  case MDAssignID:
    return true;
  case MDNode:
  case MDDistinctNode:
    for (T &x : fields)
      fn(x, 1);
    return true;
  case MDLocation:
    if (fields.size() < 6)
      return false;
    fn(fields[3], 0);
    return visit({4, 8});
  case MDArgList:
    for (T &x : fields)
      fn(x, 0);
    return true;
  case MDSubrange:
  case MDGenericSubrange:
  case MDCommonBlock:
    return visit({1, 2, 3, 4});
  case MDEnumerator:
  case MDSubroutineType:
    return visit({2});
  case MDBasicType:
    return is_size_node && visit({2, 3, 9, 11});
  case MDFile:
    return visit({1, 2, 4, 5});
  case MDDerivedType:
    return is_size_node && visit({2, 3, 5, 6, 7, 9, 11, 13});
  case MDCompositeType:
    return is_size_node && visit({2, 3, 5, 6, 7, 9, 11, 13, 14, 15, 16, 17, 18, 19, 20, 21, 23, 25});
  case MDCompileUnit:
    return visit({2, 3, 5, 7, 9, 10, 11, 12, 13, 15, 20, 21});
  case MDSubprogram:
    return visit({1, 2, 3, 4, 6, 8, 12, 13, 14, 15, 17, 18, 19});
  case MDLexicalBlock:
  case MDLexicalBlockFile:
  case MDNamespace:
  case MDTemplateType:
  case MDGlobalVarExpr:
    return visit({1, 2});
  case MDTemplateValue:
    return visit({2, 3, 5});
  case MDGlobalVar:
    return visit({1, 2, 3, 4, 6, 9, 10, 12});
  case MDLocalVar:
    return visit({1, 2, 3, 5, 9});
  case MDImportedEntity:
    return visit({2, 3, 5, 6, 7});
  case MDMacro:
  case MDMacroFile:
    return visit({3, 4});
  case MDLabel:
    return visit({1, 2, 3});
  case MDStringType:
    return is_size_node && visit({2, 3, 4, 5, 6, 9});
  case MDSubrangeType:
    return is_size_node && visit({1, 2, 4, 5, 8, 9, 10, 11, 12});
  case MDFixedPointType: {
    // Two wide integers, each after its number of words, come before the file,
    // the line and the scope.
    size_t n = 9;
    for (int i = 0; i != 2; ++i) {
      if (n >= fields.size())
        return false;
      n += 1 + (fields[n] >> 32);
    }
    if (n + 3 != fields.size())
      return false;
    return is_size_node && visit({2, 3, unsigned(n), unsigned(n + 2)});
  }
  default:
    return false;
  }
}
} // namespace miniopt::bitcode
