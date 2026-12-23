// Compile C written for a big-endian PowerPC so it runs correctly on WebAssembly.
//
// The game's data files, its unions and its pointer casts all assume the GameCube's byte
// order. Converting each file format would mean finding and testing every one of them.
// This pass gives the compiled code big-endian memory instead, so the original files and
// the original structure layouts work unchanged.
//
// 1. Clang's PowerPC front end parses the code, which settles bitfield order, enumeration and
//    structure layout. The optimizer runs for WebAssembly but keeps a big-endian data layout,
//    so it reasons about console memory. Division, shifts and float conversions get their
//    PowerPC results here, because the WebAssembly instructions trap or differ on inputs the
//    console tolerated.
// 2. After optimization the addresses are reversed. Guest address A lives at host address
//    (A ^ GUEST_MASK) + GUEST_REACH. A big-endian value read through a reversed address is
//    already in little-endian order, so nothing is ever byte-swapped. One XOR per base
//    pointer remains, and the fields of a structure share it.
//
// The game's variables keep their console addresses, because some of its code reads past the end
// of one variable into the next. To the optimizer they are ordinary variables; afterwards numbers
// take their place, which also makes the code smaller.
//
// Static data is emitted as big-endian bytes. Function pointers inside it are written by the
// linker in little-endian order, so port/tools/postlink.py swaps those. It also moves the data to
// its reversed address. See port/README.md#memory.

#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/LineIterator.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar/ADCE.h"
#include "llvm/Transforms/Scalar/EarlyCSE.h"
#include "llvm/Transforms/Scalar/GVN.h"
#include "llvm/Transforms/Scalar/LICM.h"
#include "llvm/Transforms/Scalar/LoopPassManager.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

#include <map>

#include "../include/guest_layout.h"

using namespace llvm;

namespace {

[[noreturn]] void fail(const Twine &message, const Value *value = nullptr) {
    errs() << "guest-memory: " << message << '\n';
    if (value) {
        errs() << "    " << *value << '\n';
        if (auto *i = dyn_cast<Instruction>(value)) {
            errs() << "    in " << i->getFunction()->getName() << '\n';
        }
    }
    report_fatal_error("guest-memory pass failed", false);
}

// The size of a page in port/src/host/states.c.
const unsigned PAGE_BITS = WRITTEN_PAGE_BITS;

// The console's graphics pipe. Every store to this address appends to the command stream.
const uint32_t COMMAND_PIPE = 0xCC008000;

const char GUEST_FEATURES[] = "+bulk-memory,+mutable-globals,+nontrapping-fptoint,+sign-ext,+simd128";

cl::opt<std::string> addressFile("guest-addresses",
                                 cl::desc("Where the console kept each variable, from port/tools/addresses.py"));
cl::opt<std::string> includedUnit("guest-unit", cl::desc("Original source file that this file includes"));
cl::list<std::string> looseCalls("guest-loose-call", cl::CommaSeparated,
                                 cl::desc("Functions that some callers declare with the wrong signature"));
cl::opt<bool> replaceable("guest-replaceable",
                          cl::desc("Let port code define its own version of any function in this file"));
cl::opt<std::string> comparisonFile("guest-compare",
                                    cl::desc("Let the functions in this list, from port/tools/original.py, also run the "
                                             "original compiler's code"));
cl::opt<bool> markWrites("guest-mark-writes",
                         cl::desc("Mark every page of memory that is written to, for port/src/host/states.c"));
cl::opt<std::string> signatureFile("guest-signatures",
                                   cl::desc("Write the types of shared functions and the shared variables to this file"));

// For port/tools/check_calls.py, which compares them with the other files.
void writeSignatures(Module &m, StringRef variables) {
    std::error_code error;
    raw_fd_ostream out(signatureFile, error);
    if (error) {
        fail("cannot write " + signatureFile + ": " + error.message());
    }
    out << variables;
    for (Function &f : m) {
        if (!f.hasLocalLinkage() && !f.isIntrinsic()) {
            out << (f.isDeclaration() ? "uses " : "defines ") << f.getName() << ' ' << *f.getFunctionType() << '\n';
        }
        for (Instruction &i : instructions(f)) {
            auto *call = dyn_cast<CallInst>(&i);
            auto *callee = call ? dyn_cast<Function>(call->getCalledOperand()) : nullptr;
            if (callee && callee->getFunctionType() != call->getFunctionType()) {
                out << "uses " << callee->getName() << ' ' << *call->getFunctionType() << '\n';
            }
        }
    }
}

// Pass parameters and results of the chosen types as 32-bit integers. Whoever receives one turns
// it back into the type that it knows, so the two sides may disagree.
void passAsWords(Module &m, function_ref<bool(Type *)> chosen) {
    Type *word = Type::getInt32Ty(m.getContext());
    auto signature = [&](FunctionType *type) {
        SmallVector<Type *, 8> params;
        for (Type *param : type->params()) {
            params.push_back(chosen(param) ? word : param);
        }
        Type *result = type->getReturnType();
        return FunctionType::get(chosen(result) ? word : result, params, type->isVarArg());
    };
    auto pack = [&](IRBuilder<> &b, Value *value, bool isSigned) {
        Type *type = value->getType();
        return !chosen(type)            ? value
               : type->isPointerTy()    ? b.CreatePtrToInt(value, word)
               : isSigned               ? b.CreateSExt(value, word)
                                        : b.CreateZExt(value, word);
    };
    auto unpack = [&](IRBuilder<> &b, Value *value, Type *type) {
        return !chosen(type) ? value : type->isPointerTy() ? b.CreateIntToPtr(value, type) : b.CreateTrunc(value, type);
    };
    // What was promised about a value no longer fits its new type.
    auto attributes = [&](AttributeList list, FunctionType *type) {
        if (chosen(type->getReturnType())) {
            list = list.removeAttributesAtIndex(m.getContext(), AttributeList::ReturnIndex);
        }
        for (unsigned n = 0; n < type->getNumParams(); n++) {
            if (chosen(type->getParamType(n))) {
                list = list.removeParamAttributes(m.getContext(), n);
            }
        }
        return list;
    };
    for (Function &f : make_early_inc_range(m)) {
        if (f.isIntrinsic()) {
            continue;
        }
        for (Instruction &i : make_early_inc_range(instructions(f))) {
            auto *call = dyn_cast<CallInst>(&i);
            if (!call || isa<IntrinsicInst>(call) || call->isInlineAsm()) {
                continue;
            }
            FunctionType *type = signature(call->getFunctionType());
            if (type == call->getFunctionType()) {
                continue;
            }
            IRBuilder<> b(call);
            SmallVector<Value *, 8> args;
            for (unsigned n = 0; n < call->arg_size(); n++) {
                args.push_back(pack(b, call->getArgOperand(n), call->paramHasAttr(n, Attribute::SExt)));
            }
            CallInst *plain = b.CreateCall(type, call->getCalledOperand(), args);
            plain->setAttributes(attributes(call->getAttributes(), call->getFunctionType()));
            plain->setCallingConv(call->getCallingConv());
            plain->setTailCallKind(call->getTailCallKind());
            if (!call->getType()->isVoidTy()) {
                call->replaceAllUsesWith(unpack(b, plain, call->getType()));
            }
            call->eraseFromParent();
        }
        FunctionType *type = signature(f.getFunctionType());
        if (type == f.getFunctionType()) {
            continue;
        }
        auto *plain = Function::Create(type, f.getLinkage(), f.getAddressSpace());
        m.getFunctionList().insert(f.getIterator(), plain);
        plain->copyAttributesFrom(&f);
        plain->setAttributes(attributes(f.getAttributes(), f.getFunctionType()));
        plain->takeName(&f);
        if (!f.isDeclaration()) {
            plain->splice(plain->begin(), &f);
            IRBuilder<> b(&*plain->getEntryBlock().getFirstInsertionPt());
            for (unsigned n = 0; n < f.arg_size(); n++) {
                f.getArg(n)->replaceAllUsesWith(unpack(b, plain->getArg(n), f.getArg(n)->getType()));
            }
            for (BasicBlock &block : *plain) {
                if (auto *end = dyn_cast<ReturnInst>(block.getTerminator()); end && end->getReturnValue()) {
                    b.SetInsertPoint(end);
                    end->setOperand(0, pack(b, end->getReturnValue(), f.hasRetAttribute(Attribute::SExt)));
                }
            }
        }
        f.replaceAllUsesWith(plain);
        f.eraseFromParent();
    }
}

// ---------------------------------------------------------------------------------------
// Part 1: console semantics
// ---------------------------------------------------------------------------------------

struct ConsoleSemantics : PassInfoMixin<ConsoleSemantics> {
    static bool isRequired() { return true; }

    static void retarget(Function &f) {
        for (StringRef name : {"target-cpu", "tune-cpu", "target-features"}) {
            f.removeFnAttr(name);
        }
        f.addFnAttr("target-cpu", "generic");
        f.addFnAttr("target-features", GUEST_FEATURES);
    }

    // The game leaves some variables unset. Often that never matters, and LLVM would take it as a
    // promise and simplify the code around them. But some structs start with flags that nobody has
    // set, and only work because of what the console had on its stack. Let all variables start with
    // zero. Like a register, they also keep their value from one round of a loop to the next. This
    // costs nothing where the function sets them. No function depends on unset parts of the few
    // large arrays, see compare.mjs.
    static void unsetVariables(Function &f, const DataLayout &layout) {
        constexpr uint64_t LARGE = 2048;
        for (Instruction &i : make_early_inc_range(instructions(f))) {
            if (auto *marker = dyn_cast<IntrinsicInst>(&i); marker && marker->isLifetimeStartOrEnd()) {
                marker->eraseFromParent();
            }
        }
        SmallVector<AllocaInst *, 16> locals;
        for (Instruction &i : f.getEntryBlock()) {
            if (auto *local = dyn_cast<AllocaInst>(&i); local && local->isStaticAlloca()) {
                locals.push_back(local);
            }
        }
        for (AllocaInst *local : locals) {
            Type *type = local->getAllocatedType();
            uint64_t size = layout.getTypeAllocSize(type);
            IRBuilder<> b(&*f.getEntryBlock().getFirstNonPHIOrDbgOrAlloca());
            if (type->isSingleValueType()) {
                b.CreateStore(Constant::getNullValue(type), local);
            } else if (size <= LARGE || comparing()) {
                b.CreateMemSet(local, b.getInt8(0), size, local->getAlign());
            }
        }
    }

    // The console returned a value for every input. WebAssembly traps on a zero divisor and
    // takes shift amounts modulo 32, and LLVM treats both as undefined.
    static void arithmetic(Function &f) {
        SmallVector<Instruction *, 32> work;
        for (Instruction &i : instructions(f)) {
            switch (i.getOpcode()) {
            case Instruction::SDiv:
            case Instruction::UDiv:
            case Instruction::SRem:
            case Instruction::URem:
                // The console divided 64-bit numbers with a library function, which does not trap either.
                if (i.getType()->isIntegerTy(64) && !isa<ConstantInt>(i.getOperand(1))) {
                    work.push_back(&i);
                }
                [[fallthrough]];
            case Instruction::Shl:
            case Instruction::LShr:
            case Instruction::AShr:
                if (i.getType()->isIntegerTy(32) && !isa<ConstantInt>(i.getOperand(1))) {
                    work.push_back(&i);
                }
                break;
            case Instruction::FPToSI:
            case Instruction::FPToUI:
                work.push_back(&i);
                break;
            }
        }
        for (Instruction *i : work) {
            IRBuilder<> b(i);
            Value *x = i->getOperand(0);
            Type *type = i->getType();
            Value *result;
            if (i->getOpcode() == Instruction::FPToSI || i->getOpcode() == Instruction::FPToUI) {
                unsigned width = type->getScalarSizeInBits();
                bool isSigned = i->getOpcode() == Instruction::FPToSI;
                if (type->isVectorTy()) {
                    continue;
                }
                if (width < 32) {
                    // Narrow conversions went through a signed word and kept its low bits.
                    Value *word = b.CreateIntrinsic(Intrinsic::fptosi_sat, {b.getInt32Ty(), x->getType()}, {x});
                    result = b.CreateTrunc(word, type);
                } else {
                    Intrinsic::ID id = isSigned ? Intrinsic::fptosi_sat : Intrinsic::fptoui_sat;
                    result = b.CreateIntrinsic(id, {type, x->getType()}, {x});
                    // What the console made of a result that does not exist, like 0.0 / 0.0.
                    if (width == 32) {
                        Constant *none = ConstantInt::get(type, isSigned ? 0x80000000u : 0xFFFFFFFFu);
                        result = b.CreateSelect(b.CreateFCmpUNO(x, x), none, result);
                    }
                }
            } else {
                Value *y = b.CreateFreeze(i->getOperand(1));
                Value *zero = b.getInt32(0);
                switch (i->getOpcode()) {
                case Instruction::Shl:
                case Instruction::LShr: {
                    // slw and srw use six bits of the amount and clear the word from 32 up.
                    Value *amount = b.CreateAnd(y, 63);
                    Value *shifted = b.CreateBinOp(cast<BinaryOperator>(i)->getOpcode(), x, b.CreateAnd(y, 31));
                    result = b.CreateSelect(b.CreateICmpULT(amount, b.getInt32(32)), shifted, zero);
                    break;
                }
                case Instruction::AShr: {
                    Value *amount = b.CreateAnd(y, 63);
                    Value *capped = b.CreateSelect(b.CreateICmpULT(amount, b.getInt32(32)), amount, b.getInt32(31));
                    result = b.CreateAShr(x, capped);
                    break;
                }
                default: {
                    unsigned width = type->getIntegerBitWidth();
                    Value *one = ConstantInt::get(type, 1);
                    zero = ConstantInt::get(type, 0);
                    x = b.CreateFreeze(x);
                    Value *bad = b.CreateICmpEQ(y, zero);
                    Value *safe = b.CreateSelect(bad, one, y);
                    bool isSigned = i->getOpcode() == Instruction::SDiv || i->getOpcode() == Instruction::SRem;
                    if (isSigned) {
                        // INT_MIN / -1 overflows on both machines.
                        Value *minimum = ConstantInt::get(type, APInt::getSignedMinValue(width));
                        Value *overflow = b.CreateAnd(b.CreateICmpEQ(x, minimum),
                                                      b.CreateICmpEQ(y, Constant::getAllOnesValue(type)));
                        bad = b.CreateOr(bad, overflow);
                        safe = b.CreateSelect(overflow, one, safe);
                    }
                    Value *quotient = isSigned ? b.CreateSDiv(x, safe) : b.CreateUDiv(x, safe);
                    Value *onError = isSigned ? b.CreateAShr(x, width - 1) : zero;
                    quotient = b.CreateSelect(bad, onError, quotient);
                    if (i->getOpcode() == Instruction::SDiv || i->getOpcode() == Instruction::UDiv) {
                        result = quotient;
                    } else {
                        result = b.CreateSub(x, b.CreateMul(quotient, y));
                    }
                }
                }
            }
            i->replaceAllUsesWith(result);
            i->eraseFromParent();
        }
    }

    // The WebAssembly backend stores variable arguments and copies by-value structures during
    // instruction selection, after this pass. Do both here so they use guest memory too.
    static void variadicCalls(Function &f, const DataLayout &layout) {
        SmallVector<CallBase *, 16> calls;
        for (Instruction &i : instructions(f)) {
            auto *call = dyn_cast<CallBase>(&i);
            if (call && !isa<IntrinsicInst>(call) && call->getFunctionType()->isVarArg()) {
                calls.push_back(call);
            }
        }
        for (CallBase *call : calls) {
            FunctionType *type = call->getFunctionType();
            unsigned fixed = type->getNumParams();
            IRBuilder<> b(call);
            IRBuilder<> entry(&*f.getEntryBlock().getFirstInsertionPt());
            uint64_t size = 0;
            SmallVector<uint64_t, 8> offsets;
            for (unsigned n = fixed; n < call->arg_size(); n++) {
                Type *value = call->getArgOperand(n)->getType();
                if (call->isByValArgument(n)) {
                    fail("by-value structure in a variable argument list", call);
                }
                uint64_t bytes = std::max<uint64_t>(layout.getTypeAllocSize(value), 4);
                size = alignTo(size, bytes);
                offsets.push_back(size);
                size += bytes;
            }
            Value *list = ConstantPointerNull::get(b.getPtrTy());
            if (size) {
                auto *area = entry.CreateAlloca(ArrayType::get(b.getInt8Ty(), size));
                area->setAlignment(Align(8));
                for (unsigned n = fixed; n < call->arg_size(); n++) {
                    Value *value = call->getArgOperand(n);
                    if (value->getType()->isIntegerTy() && value->getType()->getIntegerBitWidth() < 32) {
                        fail("unpromoted variable argument", call);
                    }
                    b.CreateAlignedStore(value, b.CreateConstInBoundsGEP1_32(b.getInt8Ty(), area, offsets[n - fixed]),
                                         Align(4));
                }
                list = area;
            }
            SmallVector<Type *, 8> params(type->params());
            params.push_back(b.getPtrTy());
            SmallVector<Value *, 8> args(call->arg_begin(), call->arg_begin() + fixed);
            args.push_back(list);
            auto *plain = b.CreateCall(FunctionType::get(type->getReturnType(), params, false), call->getCalledOperand(), args);
            call->replaceAllUsesWith(plain);
            call->eraseFromParent();
        }
    }

    static void variadicFunctions(Module &m) {
        SmallVector<Function *, 8> work;
        for (Function &f : m) {
            if (f.isVarArg() && !f.isIntrinsic()) {
                work.push_back(&f);
            }
        }
        for (Function *f : work) {
            SmallVector<Type *, 8> params(f->getFunctionType()->params());
            params.push_back(PointerType::getUnqual(m.getContext()));
            auto *type = FunctionType::get(f->getReturnType(), params, false);
            auto *plain = Function::Create(type, f->getLinkage(), f->getAddressSpace(), "", &m);
            plain->copyAttributesFrom(f);
            plain->takeName(f);
            plain->splice(plain->begin(), f);
            plain->addFnAttr("guest-variadic");
            for (unsigned n = 0; n < f->arg_size(); n++) {
                f->getArg(n)->replaceAllUsesWith(plain->getArg(n));
            }
            f->replaceAllUsesWith(plain);
            f->eraseFromParent();
            SmallVector<Instruction *, 4> dead;
            for (Instruction &i : instructions(*plain)) {
                if (auto *start = dyn_cast<VAStartInst>(&i)) {
                    // A PowerPC va_list counts the registers read so far, then falls back to a
                    // list in memory. Mark all eight of each kind as read.
                    IRBuilder<> b(start);
                    Value *list = start->getArgList();
                    b.CreateStore(b.getInt8(8), list);
                    b.CreateStore(b.getInt8(8), b.CreateConstInBoundsGEP1_32(b.getInt8Ty(), list, 1));
                    b.CreateStore(plain->getArg(plain->arg_size() - 1),
                                  b.CreateConstInBoundsGEP1_32(b.getInt8Ty(), list, 4));
                    dead.push_back(start);
                } else if (isa<VAEndInst>(i)) {
                    dead.push_back(&i);
                } else if (auto *copy = dyn_cast<VACopyInst>(&i)) {
                    IRBuilder<>(copy).CreateMemCpy(copy->getDest(), Align(4), copy->getSrc(), Align(4), 12);
                    dead.push_back(copy);
                }
            }
            for (Instruction *i : dead) {
                i->eraseFromParent();
            }
        }
    }

    // `void f();` says nothing about parameters. Clang gives such a declaration variable
    // arguments but calls it with the types it was passed, so use those.
    static void unprototyped(Module &m) {
        for (Function &f : make_early_inc_range(m)) {
            if (!f.isDeclaration() || !f.isVarArg() || f.arg_size() != 0) {
                continue;
            }
            auto *type = FunctionType::get(f.getReturnType(), false);
            for (User *user : f.users()) {
                if (auto *call = dyn_cast<CallBase>(user); call && call->getCalledOperand() == &f) {
                    type = call->getFunctionType();
                    break;
                }
            }
            auto *plain = Function::Create(type, f.getLinkage(), f.getAddressSpace(), "", &m);
            plain->takeName(&f);
            f.replaceAllUsesWith(plain);
            f.eraseFromParent();
        }
    }

    // The console left arguments in registers, so calling a function through a pointer of
    // another type worked as long as the registers agreed. The game relies on that, but
    // WebAssembly checks the exact type. Every indirect call therefore passes a fixed set of
    // values that stands for the registers, and every function has an entry that unpacks them.
    static constexpr unsigned INTEGERS = 8, FLOATS = 8;

    struct Registers {
        bool stack; // whether further words may follow behind the registers
        unsigned integers = 0, floats = 0, words = 0;

        // The slot that holds a value of this type. A double word starts at an even slot.
        unsigned slot(Type *type, const Value *where) {
            unsigned at;
            if (type->isFloatingPointTy()) {
                at = INTEGERS + floats++;
            } else if (type->isIntegerTy(64)) {
                at = alignTo(integers, 2);
                integers = at + 2;
            } else if (type->isPointerTy() || (type->isIntegerTy() && type->getIntegerBitWidth() <= 32)) {
                at = integers++;
                if (stack && at >= INTEGERS) {
                    integers = INTEGERS;
                    return INTEGERS + FLOATS + words++;
                }
            } else {
                fail("unsupported parameter type in an indirect call", where);
            }
            if (integers > INTEGERS || floats > FLOATS) {
                fail("too many parameters in an indirect call", where);
            }
            return at;
        }
    };

    // Further arguments went on the stack, which these entries do not model. If the game does
    // call such a function indirectly, linking fails because its entry is missing.
    static bool fits(const Function &f) {
        unsigned integers = 0, floats = 0;
        for (const Argument &a : f.args()) {
            a.getType()->isFloatingPointTy() ? floats++ : integers += a.getType()->isIntegerTy(64) ? 3 : 1;
        }
        return floats <= FLOATS && (integers <= INTEGERS || comparing()) && !f.getReturnType()->isVectorTy() &&
               none_of(f.args(), [](const Argument &a) { return a.getType()->isVectorTy(); });
    }

    static FunctionType *entryType(LLVMContext &context) {
        SmallVector<Type *, 16> params(INTEGERS, Type::getInt32Ty(context));
        params.append(FLOATS, Type::getDoubleTy(context));
        return FunctionType::get(Type::getInt32Ty(context), params, false);
    }

    // Results that do not fit the integer register go through guest memory.
    static Constant *wideResult(Module &m) { return m.getOrInsertGlobal("port_wide_result", Type::getInt64Ty(m.getContext())); }
    static bool isWide(Type *type) { return type->isFloatingPointTy() || type->isIntegerTy(64); }

    static Function *entryOf(Function *f) {
        Module &m = *f->getParent();
        std::string name = (f->getName() + ".entry").str();
        if (Function *existing = m.getFunction(name)) {
            return existing;
        }
        auto linkage = f->isDeclaration() ? GlobalValue::ExternalLinkage : f->getLinkage();
        Function *entry = Function::Create(entryType(m.getContext()), linkage, name, m);
        retarget(*entry);
        return entry;
    }

    static void defineEntry(Function *f) {
        Function *entry = entryOf(f);
        IRBuilder<> b(BasicBlock::Create(f->getContext(), "", entry));
        Registers registers{comparing()};
        SmallVector<Value *, 8> args;
        for (Argument &a : f->args()) {
            Type *type = a.getType();
            unsigned at = registers.slot(type, f);
            Value *value;
            if (at < entry->arg_size()) {
                value = entry->getArg(at);
            } else {
                FunctionCallee get = hostFunction(*f->getParent(), "port_original_get", 1);
                value = b.CreateCall(get, {b.getInt32(at - entry->arg_size())});
            }
            if (type->isIntegerTy(64)) {
                value = b.CreateOr(b.CreateShl(b.CreateZExt(value, type), 32), b.CreateZExt(entry->getArg(at + 1), type));
            } else if (type->isPointerTy()) {
                value = b.CreateIntToPtr(value, type);
            } else {
                value = type->isFloatTy() ? b.CreateFPTrunc(value, type) : b.CreateTruncOrBitCast(value, type);
            }
            args.push_back(value);
        }
        CallInst *call = b.CreateCall(f, args);
        call->setAttributes(f->getAttributes());
        Type *type = f->getReturnType();
        Value *result = b.getInt32(0);
        if (isWide(type)) {
            b.CreateStore(type->isFloatTy() ? b.CreateFPExt(call, b.getDoubleTy()) : call, wideResult(*f->getParent()));
        } else if (type->isPointerTy()) {
            result = b.CreatePtrToInt(call, b.getInt32Ty());
        } else if (type->isIntegerTy()) {
            bool isSigned = f->hasRetAttribute(Attribute::SExt);
            result = isSigned ? b.CreateSExt(call, b.getInt32Ty()) : b.CreateZExt(call, b.getInt32Ty());
        } else if (!type->isVoidTy()) {
            fail("unsupported result type for an indirect call", f);
        }
        b.CreateRet(result);
    }

    // The registers with the arguments of a call. In the comparison, more words may go on the stack.
    static SmallVector<Value *, 16> loadRegisters(IRBuilder<> &b, ArrayRef<Value *> values,
                                                  function_ref<bool(unsigned)> isSigned, const Value *where, bool stack) {
        Registers registers{stack};
        SmallVector<Value *, 16> args(INTEGERS, b.getInt32(0));
        args.append(FLOATS, ConstantFP::get(b.getDoubleTy(), 0.0));
        for (unsigned n = 0; n < values.size(); n++) {
            Value *value = values[n];
            Type *type = value->getType();
            unsigned at = registers.slot(type, where);
            if (type->isIntegerTy(64)) {
                args[at + 1] = b.CreateTrunc(value, b.getInt32Ty());
                value = b.CreateTrunc(b.CreateLShr(value, 32), b.getInt32Ty());
            } else if (type->isPointerTy()) {
                value = b.CreatePtrToInt(value, b.getInt32Ty());
            } else if (type->isFloatingPointTy()) {
                value = type->isFloatTy() ? b.CreateFPExt(value, b.getDoubleTy()) : value;
            } else {
                value = isSigned(n) ? b.CreateSExt(value, b.getInt32Ty()) : b.CreateZExt(value, b.getInt32Ty());
            }
            if (at < args.size()) {
                args[at] = value;
            } else {
                Module &m = *b.GetInsertBlock()->getModule();
                b.CreateCall(hostFunction(m, "port_original_put", 2), {b.getInt32(at - args.size()), value});
            }
        }
        return args;
    }

    // Turns the integer register into a result of the given type, or fetches a wide one.
    static Value *takeResult(IRBuilder<> &b, Value *result, Type *type) {
        if (isWide(type)) {
            Type *stored = type->isIntegerTy() ? type : b.getDoubleTy();
            result = b.CreateLoad(stored, wideResult(*b.GetInsertBlock()->getModule()));
            return type->isFloatTy() ? b.CreateFPTrunc(result, type) : result;
        }
        return type->isPointerTy()   ? b.CreateIntToPtr(result, type)
               : type->isIntegerTy() ? b.CreateTruncOrBitCast(result, type)
                                     : nullptr;
    }

    static void callEntry(CallBase *call, Value *target) {
        IRBuilder<> b(call);
        SmallVector<Value *, 8> values(call->args());
        auto isSigned = [&](unsigned n) { return call->paramHasAttr(n, Attribute::SExt); };
        SmallVector<Value *, 16> args = loadRegisters(b, values, isSigned, call, false);
        Value *result = takeResult(b, b.CreateCall(entryType(call->getContext()), target, args), call->getType());
        if (result) {
            call->replaceAllUsesWith(result);
        }
        call->eraseFromParent();
    }

    static void indirectCalls(Module &m) {
        StringSet<> loose;
        for (const std::string &name : looseCalls) {
            loose.insert(name);
        }
        SmallVector<Function *, 64> functions;
        SmallVector<CallBase *, 64> calls;
        for (Function &f : m) {
            if (f.isIntrinsic()) {
                continue;
            }
            functions.push_back(&f);
            for (Instruction &i : instructions(f)) {
                auto *call = dyn_cast<CallBase>(&i);
                if (!call || isa<IntrinsicInst>(call) || call->isInlineAsm()) {
                    continue;
                }
                auto *target = dyn_cast<Function>(call->getCalledOperand());
                if (!target || (target->isDeclaration() && loose.contains(target->getName()))) {
                    calls.push_back(call);
                }
            }
        }
        for (Function *f : functions) {
            SmallVector<CallBase *, 16> direct;
            bool escapes = false;
            for (User *user : f->users()) {
                auto *call = dyn_cast<CallBase>(user);
                if (call && call->getCalledOperand() == f && !is_contained(call->args(), f)) {
                    direct.push_back(call);
                } else {
                    escapes = true;
                }
            }
            if (escapes) {
                Function *entry = entryOf(f);
                f->replaceAllUsesWith(entry);
                for (CallBase *call : direct) {
                    call->setCalledOperand(f);
                }
            }
            // Another file may take the address of any function that is visible to it.
            if (!f->isDeclaration() && (escapes || !f->hasLocalLinkage() || comparing()) && fits(*f)) {
                defineEntry(f);
            }
        }
        for (CallBase *call : calls) {
            Value *target = call->getCalledOperand();
            auto *f = dyn_cast<Function>(target);
            callEntry(call, f && !f->getName().ends_with(".entry") ? entryOf(f) : target);
        }
    }

    // ---- For the comparison with the original compiler's code, see port/src/original/powerpc.c ----

    static bool comparing() { return !comparisonFile.empty(); }

    static FunctionCallee hostFunction(Module &m, StringRef name, unsigned words) {
        SmallVector<Type *, 3> params(words, Type::getInt32Ty(m.getContext()));
        return m.getOrInsertFunction(name, FunctionType::get(Type::getInt32Ty(m.getContext()), params, false));
    }

    // What the interpreter has to know about a function. It uses the same numbers.
    enum { RETURNS_WORD, RETURNS_FLOAT, RETURNS_LONG, VARIADIC = 4, REPLACES = 8 };

    static unsigned kindOf(const Function &f) {
        Type *type = f.getReturnType();
        return (type->isFloatingPointTy() ? RETURNS_FLOAT : type->isIntegerTy(64) ? RETURNS_LONG : RETURNS_WORD) |
               (f.hasFnAttribute("guest-variadic") ? VARIADIC : 0);
    }

    // For tests that call functions directly, see TYPES in port/tests/calls.mjs.
    enum { NOTHING, S8, U8, S16, U16, WORD, POINTER, FLOAT, DOUBLE, LONG };

    static unsigned typeOf(Type *type, bool isSigned) {
        if (type->isPointerTy()) {
            return POINTER;
        }
        if (type->isFloatingPointTy()) {
            return type->isFloatTy() ? FLOAT : DOUBLE;
        }
        if (!type->isIntegerTy()) {
            return NOTHING;
        }
        unsigned bits = type->getIntegerBitWidth();
        return bits <= 8 ? (isSigned ? S8 : U8) : bits <= 16 ? (isSigned ? S16 : U16) : bits <= 32 ? WORD : LONG;
    }

    // Four bits for each of up to 16 parameters, and the result.
    struct Types {
        uint64_t params = 0;
        unsigned result = NOTHING;
    };

    // Has to run before small integers become words.
    static StringMap<Types> describeTypes(Module &m) {
        StringMap<Types> types;
        for (Function &f : m) {
            Types &t = types[f.getName()];
            for (Argument &a : f.args()) {
                if (a.getArgNo() < 16) {
                    t.params |= uint64_t(typeOf(a.getType(), a.hasSExtAttr())) << a.getArgNo() * 4;
                }
            }
            t.result = typeOf(f.getReturnType(), f.hasRetAttribute(Attribute::SExt));
        }
        return types;
    }

    // Moves the body of a function into a new one and lets the old one choose between that and the
    // original compiler's version each time it is called.
    static void addSwitch(Function *f, unsigned id) {
        LLVMContext &context = f->getContext();
        Module &m = *f->getParent();
        auto *port = Function::Create(f->getFunctionType(), GlobalValue::InternalLinkage, f->getName() + ".port", m);
        port->setAttributes(f->getAttributes());
        port->splice(port->begin(), f);
        SmallVector<Value *, 8> values;
        for (unsigned n = 0; n < f->arg_size(); n++) {
            f->getArg(n)->replaceAllUsesWith(port->getArg(n));
            values.push_back(f->getArg(n));
        }
        IRBuilder<> b(BasicBlock::Create(context, "", f));
        auto *first = BasicBlock::Create(context, "original", f), *second = BasicBlock::Create(context, "port", f);
        Value *code = b.CreateCall(hostFunction(m, "port_original_code", 1), {b.getInt32(id)});
        b.CreateCondBr(b.CreateICmpNE(code, b.getInt32(0)), first, second);

        b.SetInsertPoint(first);
        auto isSigned = [&](unsigned n) { return f->hasParamAttribute(n, Attribute::SExt); };
        SmallVector<Value *, 18> args{code, b.getInt32(kindOf(*f))};
        args.append(loadRegisters(b, values, isSigned, f, true));
        SmallVector<Type *, 18> params;
        for (Value *arg : args) {
            params.push_back(arg->getType());
        }
        FunctionCallee run = m.getOrInsertFunction("port_original_run", FunctionType::get(b.getInt32Ty(), params, false));
        Value *result = takeResult(b, b.CreateCall(run, args), f->getReturnType());
        result ? b.CreateRet(result) : b.CreateRetVoid();

        b.SetInsertPoint(second);
        CallInst *call = b.CreateCall(port, values);
        call->setAttributes(f->getAttributes());
        f->getReturnType()->isVoidTy() ? b.CreateRetVoid() : b.CreateRet(call);
    }

    // Adds the switches, and code that tells the interpreter where every function is.
    static void compare(Module &m, StringMap<Types> types) {
        struct Listed {
            unsigned id;
            bool original;
        };
        std::map<std::string, Listed> own, others;
        auto file = MemoryBuffer::getFile(comparisonFile);
        if (!file) {
            fail("cannot read " + comparisonFile);
        }
        for (line_iterator line(**file); !line.is_at_eof(); ++line) {
            SmallVector<StringRef, 4> words;
            line->split(words, ' ');
            unsigned id;
            if (words.size() != 4 || words[0].getAsInteger(10, id)) {
                fail("bad line in " + comparisonFile + ": " + *line);
            }
            if (words[1] == m.getSourceFileName()) {
                own[words[3].str()] = {id, true};
            } else if (words[2] == "shared") {
                others[words[3].str()] = {id, words[1] != "-"};
            }
        }
        SmallVector<Function *, 64> functions;
        for (Function &f : m) {
            // Without the plain inline functions from headers, which may not be needed at all.
            if (!f.isDeclaration() && !f.hasLinkOnceLinkage() && !f.getName().ends_with(".entry") && fits(f)) {
                functions.push_back(&f);
            }
        }
        LLVMContext &context = m.getContext();
        auto *announce = Function::Create(FunctionType::get(Type::getVoidTy(context), false), GlobalValue::InternalLinkage,
                                          "port_original_announce", m);
        retarget(*announce);
        IRBuilder<> b(BasicBlock::Create(context, "", announce));
        for (Function *f : functions) {
            int id = -1;
            unsigned kind = kindOf(*f);
            std::string name = f->getName().str();
            if (auto found = own.find(name); found != own.end()) {
                id = found->second.id;
                if (!(kind & VARIADIC)) {
                    addSwitch(f, id);
                }
            } else if (auto found = others.find(name); found != others.end() && !f->hasLocalLinkage()) {
                id = found->second.id;
                kind |= found->second.original ? REPLACES : 0;
            }
            const Types &t = types[name];
            b.CreateCall(hostFunction(m, "port_original_register", 5),
                         {b.getInt32(id), b.CreatePtrToInt(entryOf(f), b.getInt32Ty()), b.getInt32(kind | t.result << 4),
                          b.getInt32(uint32_t(t.params)), b.getInt32(t.params >> 32)});
        }
        b.CreateRetVoid();
        appendToGlobalCtors(m, announce, 65535);
    }

    static void byValue(Function &f, const DataLayout &layout) {
        for (Instruction &i : instructions(f)) {
            auto *call = dyn_cast<CallBase>(&i);
            if (!call) {
                continue;
            }
            for (unsigned n = 0; n < call->arg_size(); n++) {
                if (!call->isByValArgument(n)) {
                    continue;
                }
                Type *type = call->getParamByValType(n);
                IRBuilder<> entry(&*f.getEntryBlock().getFirstInsertionPt());
                Align align = std::max(call->getParamAlign(n).valueOrOne(), layout.getPrefTypeAlign(type));
                auto *copy = entry.CreateAlloca(type);
                copy->setAlignment(align);
                IRBuilder<>(call).CreateMemCpy(copy, align, call->getArgOperand(n), call->getParamAlign(n),
                                               layout.getTypeAllocSize(type));
                call->setArgOperand(n, copy);
                call->removeParamAttr(n, Attribute::ByVal);
            }
        }
    }

    PreservedAnalyses run(Module &m, ModuleAnalysisManager &) {
        const DataLayout &layout = m.getDataLayout();
        if (!layout.isBigEndian()) {
            fail("expected a big-endian module");
        }
        for (Function &f : m) {
            retarget(f);
            // C leaves the body of a plain inline function to another file, which the original
            // compiler did not require.
            if (f.hasAvailableExternallyLinkage()) {
                f.setLinkage(GlobalValue::LinkOnceODRLinkage);
            }
            if (replaceable && !f.isDeclaration() && f.hasExternalLinkage()) {
                f.setLinkage(GlobalValue::WeakAnyLinkage);
            }
        }
        unprototyped(m);
        variadicFunctions(m);
        for (Function &f : m) {
            if (!f.isDeclaration()) {
                unsetVariables(f, layout);
                variadicCalls(f, layout);
                byValue(f, layout);
            }
            for (Argument &a : f.args()) {
                a.removeAttr(Attribute::ByVal);
            }
        }
        // The game's files often disagree about the size of a small parameter or result. The
        // original compiler cut such values off on both sides, while Clang trusts the other one.
        StringMap<Types> types = comparing() ? describeTypes(m) : StringMap<Types>();
        passAsWords(m, [](Type *type) { return type->isIntegerTy() && type->getIntegerBitWidth() < 32; });
        indirectCalls(m);
        if (comparing()) {
            compare(m, std::move(types));
        }
        for (Function &f : m) {
            if (!f.isDeclaration()) {
                arithmetic(f);
                for (Instruction &i : instructions(f)) {
                    if (isa<AtomicRMWInst>(i) || isa<AtomicCmpXchgInst>(i)) {
                        fail("atomic access in guest code", &i);
                    }
                }
            }
        }
        return PreservedAnalyses::none();
    }
};

// ---------------------------------------------------------------------------------------
// Addresses of the game's variables
// ---------------------------------------------------------------------------------------

const char ADDRESS[] = "guest-address"; // attribute of a variable with a known address

struct ConsoleAddresses : PassInfoMixin<ConsoleAddresses> {
    static bool isRequired() { return true; }

    struct Place {
        uint32_t address, room;
        bool here, local;
    };
    StringMap<SmallVector<Place, 1>> places;
    // The original compiler numbered the static variables of functions: name$123.
    StringMap<std::map<unsigned, Place>> numbered;

    void read(StringRef source) {
        auto text = MemoryBuffer::getFile(addressFile);
        if (!text) {
            fail("cannot read " + addressFile + ": " + text.getError().message());
        }
        for (line_iterator line(**text); !line.is_at_eof(); ++line) {
            SmallVector<StringRef, 6> fields; // address, size, room, file, scope, name
            line->split(fields, ' ');
            Place place{0, 0, fields[3] == source || fields[3] == includedUnit, fields[4] == "local"};
            fields[0].getAsInteger(16, place.address);
            fields[2].getAsInteger(16, place.room);
            places[fields[5]].push_back(place);
            auto [name, digits] = fields[5].split('$');
            if (unsigned number; place.here && !digits.getAsInteger(10, number)) {
                numbered[name][number] = place;
            }
        }
    }

    // All files have to come to the same result for a shared variable.
    const Place *find(const GlobalVariable &g) {
        if (!g.hasLocalLinkage()) {
            auto &found = places[g.getName()];
            auto shared = make_filter_range(found, [&](const Place &p) { return found.size() == 1 || !p.local; });
            return hasSingleElement(shared) ? &*shared.begin() : nullptr;
        }
        for (const Place &place : places[g.getName()]) {
            if (place.here) {
                return &place;
            }
        }
        // Clang calls the static variables of functions function.name or function.name.123. Both
        // compilers keep the order in which they appear.
        SmallVector<StringRef, 3> parts;
        g.getName().split(parts, '.');
        if (parts.size() < 2 || parts[0].empty()) {
            return nullptr;
        }
        auto &rest = numbered[parts[1]];
        if (rest.empty()) {
            return nullptr;
        }
        Place first = rest.begin()->second;
        rest.erase(rest.begin());
        return &places[g.getName()].emplace_back(first);
    }

    PreservedAnalyses run(Module &m, ModuleAnalysisManager &) {
        const DataLayout &layout = m.getDataLayout();
        read(m.getSourceFileName());
        for (GlobalVariable &g : m.globals()) {
            const Place *place = g.getName().starts_with("llvm.") ? nullptr : find(g);
            if (!place) {
                continue;
            }
            if (g.hasInitializer() && layout.getTypeAllocSize(g.getValueType()) > place->room) {
                if (g.hasLocalLinkage()) {
                    continue; // The port has its own version, which nobody else has to find.
                }
                fail("a variable is larger than the space to the next one", &g);
            }
            g.addAttribute(ADDRESS, utostr(place->address));
            g.setAlignment(Align(uint64_t(1) << std::min(countr_zero(place->address), 5)));
            // The optimizer would split or remove a variable that only this file knows, but the
            // one before it may reach into it.
            if (g.hasLocalLinkage()) {
                g.setName(g.getName() + "@" + utohexstr(place->address));
                g.setLinkage(GlobalValue::ExternalLinkage);
                g.setVisibility(GlobalValue::HiddenVisibility);
            }
        }
        return PreservedAnalyses::none();
    }
};

// ---------------------------------------------------------------------------------------
// The same results on all processors
// ---------------------------------------------------------------------------------------

// Vector instructions of 32-bit ARM round numbers below 2^-126 to zero, and browsers use them there.
// So calculate with single numbers, which costs next to nothing: the few functions that need vectors
// for their speed are in port/src/host. Memory is still copied with vectors.
struct SplitCalculations : PassInfoMixin<SplitCalculations> {
    static bool isRequired() { return true; }

    static bool calculates(const Instruction &i) {
        if (i.getNumOperands() == 0 || !isa<VectorType>(i.getOperand(0)->getType()) ||
            !i.getOperand(0)->getType()->isFPOrFPVectorTy()) {
            return false;
        }
        if (auto *call = dyn_cast<IntrinsicInst>(&i)) { // these two only change bits
            return call->getIntrinsicID() != Intrinsic::fabs && call->getIntrinsicID() != Intrinsic::copysign;
        }
        return isa<BinaryOperator>(i) || isa<FCmpInst>(i) || isa<FPExtInst>(i) || isa<FPTruncInst>(i);
    }

    static void split(Instruction &i) {
        auto *type = dyn_cast<FixedVectorType>(i.getType());
        if (!type) {
            fail("cannot split this into single numbers", &i);
        }
        IRBuilder<> b(&i);
        Value *result = PoisonValue::get(type);
        for (unsigned lane = 0; lane < type->getNumElements(); lane++) {
            SmallVector<Value *> parts;
            for (Value *operand : i.operand_values()) {
                parts.push_back(operand->getType()->isVectorTy() ? b.CreateExtractElement(operand, lane) : operand);
            }
            Value *one;
            if (auto *operation = dyn_cast<BinaryOperator>(&i)) {
                one = b.CreateBinOp(operation->getOpcode(), parts[0], parts[1]);
            } else if (auto *comparison = dyn_cast<FCmpInst>(&i)) {
                one = b.CreateFCmp(comparison->getPredicate(), parts[0], parts[1]);
            } else if (auto *conversion = dyn_cast<CastInst>(&i)) {
                one = b.CreateCast(conversion->getOpcode(), parts[0], type->getElementType());
            } else {
                parts.pop_back(); // the function itself
                one = b.CreateIntrinsic(cast<IntrinsicInst>(i).getIntrinsicID(), {type->getElementType()}, parts);
            }
            result = b.CreateInsertElement(result, one, lane);
        }
        i.replaceAllUsesWith(result);
        i.eraseFromParent();
    }

    PreservedAnalyses run(Function &f, FunctionAnalysisManager &) {
        for (Instruction &i : make_early_inc_range(instructions(f))) {
            if (calculates(i)) {
                split(i);
            }
        }
        return PreservedAnalyses::none();
    }
};

// ---------------------------------------------------------------------------------------
// Part 2: reversed memory
// ---------------------------------------------------------------------------------------

struct ReverseMemory : PassInfoMixin<ReverseMemory> {
    static bool isRequired() { return true; }

    IntegerType *word = nullptr;
    const DataLayout *layout = nullptr;

    // The number that took the place of a variable.
    static ConstantInt *knownAddress(Value *pointer) {
        auto *cast = dyn_cast<ConstantExpr>(pointer);
        return cast && cast->getOpcode() == Instruction::IntToPtr ? dyn_cast<ConstantInt>(cast->getOperand(0)) : nullptr;
    }

    // An address as a root pointer, variable terms and a constant.
    struct Place {
        Value *root;
        SmallVector<MapVector<Value *, APInt>, 4> terms; // those of the last step first
        int64_t distance;
    };

    Place split(Value *pointer) const {
        Place place;
        APInt distance(32, 0);
        while (auto *step = dyn_cast<GEPOperator>(pointer)) {
            MapVector<Value *, APInt> variable;
            if (step->getType()->isVectorTy() || !step->collectOffset(*layout, 32, variable, distance)) {
                break;
            }
            place.terms.push_back(std::move(variable));
            pointer = step->getPointerOperand();
        }
        place.root = pointer;
        place.distance = distance.getSExtValue();
        return place;
    }

    // The reversed address without the constant.
    //
    // Reversal is linear below GUEST_SPACE: (p + n) ^ MASK == (p ^ MASK) - n. So the fields of a
    // structure and the elements of an array share the root's XOR.
    Value *reversedBase(IRBuilder<> &b, const Place &place) const {
        Value *address = knownAddress(place.root);
        Value *reversed = b.CreateXor(address ? address : b.CreatePtrToInt(place.root, word), b.getInt32(GUEST_MASK));
        // Terms nearest the root change least often, so subtract them first.
        for (auto &level : llvm::reverse(place.terms)) {
            for (auto &[index, scale] : level) {
                Value *amount = b.CreateSExtOrTrunc(index, word);
                reversed = b.CreateSub(reversed, b.CreateMul(amount, b.getInt32(scale.getZExtValue())));
            }
        }
        return reversed;
    }

    // The reversed address of a guest pointer, and the constant distance to subtract from it.
    std::pair<Value *, int64_t> reverse(IRBuilder<> &b, Value *pointer) const {
        Place place = split(pointer);
        return {reversedBase(b, place), place.distance};
    }

    // Host address of `size` bytes at a guest pointer. The constant stays in a separate
    // in-bounds step so WebAssembly can encode it in the instruction.
    Value *host(IRBuilder<> &b, Value *pointer, uint64_t size) const {
        auto [reversed, distance] = reverse(b, pointer);
        int64_t offset = int64_t(GUEST_REACH) + 1 - distance - int64_t(size);
        // A WebAssembly offset cannot be negative.
        if (offset < 0) {
            reversed = b.CreateAdd(reversed, b.getInt32(offset));
            offset = 0;
        }
        return b.CreateInBoundsGEP(b.getInt8Ty(), b.CreateIntToPtr(reversed, b.getPtrTy()), b.getInt32(offset));
    }

    // Put a function's locals in one block so they share one reversed address.
    void mergeLocals(Function &f) const {
        SmallVector<AllocaInst *, 8> locals;
        for (Instruction &i : f.getEntryBlock()) {
            if (auto *local = dyn_cast<AllocaInst>(&i); local && local->isStaticAlloca()) {
                locals.push_back(local);
            }
        }
        if (locals.size() < 2) {
            return;
        }
        llvm::stable_sort(locals, [](AllocaInst *x, AllocaInst *y) { return x->getAlign() > y->getAlign(); });
        uint64_t size = 0;
        SmallVector<uint64_t, 8> offsets;
        for (AllocaInst *local : locals) {
            size = alignTo(size, local->getAlign());
            offsets.push_back(size);
            size += local->getAllocationSize(*layout)->getFixedValue();
        }
        IRBuilder<> b(&*f.getEntryBlock().begin());
        auto *frame = b.CreateAlloca(ArrayType::get(b.getInt8Ty(), size));
        frame->setAlignment(locals.front()->getAlign());
        for (auto [local, offset] : zip(locals, offsets)) {
            SmallVector<Instruction *, 4> markers;
            for (User *user : local->users()) {
                if (auto *marker = dyn_cast<IntrinsicInst>(user); marker && marker->isLifetimeStartOrEnd()) {
                    markers.push_back(marker);
                }
            }
            for (Instruction *marker : markers) {
                marker->eraseFromParent();
            }
            // The instruction after the frame can be a local that an earlier round erased.
            b.SetInsertPoint(frame->getNextNode());
            local->replaceAllUsesWith(b.CreateConstInBoundsGEP1_32(b.getInt8Ty(), frame, offset));
            local->eraseFromParent();
        }
    }

    // Element 0 of a vector has the lowest guest address, so it has the highest host address.
    static Value *reverseLanes(IRBuilder<> &b, Value *vector) {
        unsigned lanes = cast<FixedVectorType>(vector->getType())->getNumElements();
        SmallVector<int, 16> order;
        for (unsigned n = 0; n < lanes; n++) {
            order.push_back(lanes - 1 - n);
        }
        return b.CreateShuffleVector(vector, order);
    }

    static StoreInst *pipeStore(Instruction &i) {
        auto *store = dyn_cast<StoreInst>(&i);
        if (!store) {
            return nullptr;
        }
        auto *address = dyn_cast<ConstantExpr>(store->getPointerOperand());
        if (!address || address->getOpcode() != Instruction::IntToPtr) {
            return nullptr;
        }
        auto *value = dyn_cast<ConstantInt>(address->getOperand(0));
        return value && value->getZExtValue() == COMMAND_PIPE ? store : nullptr;
    }

    // Append a run of values to the command stream, which lies in guest memory. The pointer in
    // port/src/host/commands.c is the host address just above the next byte, so it moves down.
    void append(ArrayRef<StoreInst *> stores) const {
        if (stores.empty()) {
            return;
        }
        Module &m = *stores.front()->getModule();
        uint64_t size = 0;
        for (StoreInst *store : stores) {
            size += layout->getTypeStoreSize(store->getValueOperand()->getType());
        }
        IRBuilder<> b(stores.front());
        Constant *next = m.getOrInsertGlobal("gx_command_next", b.getPtrTy());
        Value *base = b.CreateInBoundsGEP(b.getInt8Ty(), b.CreateLoad(b.getPtrTy(), next), b.getInt32(-int32_t(size)));
        b.CreateStore(base, next);
        for (StoreInst *store : stores) {
            b.SetInsertPoint(store);
            Value *value = store->getValueOperand();
            size -= layout->getTypeStoreSize(value->getType());
            if (value->getType()->isVectorTy()) {
                value = reverseLanes(b, value);
            }
            b.CreateAlignedStore(value, b.CreateConstInBoundsGEP1_32(b.getInt8Ty(), base, size), Align(1));
            store->eraseFromParent();
        }
    }

    void commandPipe(Function &f) const {
        for (BasicBlock &block : f) {
            SmallVector<StoreInst *, 32> run;
            for (Instruction &i : make_early_inc_range(block)) {
                if (StoreInst *store = pipeStore(i)) {
                    run.push_back(store);
                } else if (isa<CallBase>(i) && !isa<IntrinsicInst>(i)) {
                    append(run);
                    run.clear();
                }
            }
            append(run);
        }
    }

    // Marks of written pages -------------------------------------------------------------

    // Bytes that are written at constant distances from the same address. A mark at each end is
    // enough for up to one page.
    struct Span {
        int64_t low, high;
        Instruction *first;
        int64_t anchor; // the distance with the best known alignment
        uint64_t align;
    };

    static bool covers(const Span &span, int64_t low, int64_t high) {
        return span.low <= low && high <= span.high;
    }

    void mark(const Place &place, const Span &span, MDNode *scope) const {
        IRBuilder<> b(span.first);
        Constant *pages = b.GetInsertBlock()->getModule()->getOrInsertGlobal("written_pages", b.getInt8Ty());
        Value *base = reversedBase(b, place);
        auto at = [&](int64_t distance) {
            Value *page = b.CreateLShr(b.CreateAdd(base, b.getInt32(int64_t(GUEST_REACH) - distance)), b.getInt32(PAGE_BITS));
            StoreInst *store = b.CreateAlignedStore(b.getInt8(1), b.CreateInBoundsGEP(b.getInt8Ty(), pages, page), Align(1));
            store->setMetadata(LLVMContext::MD_alias_scope, scope);
        };
        at(span.low);
        // Both ends may lie in one aligned block.
        unsigned bits = std::min(Log2_64(span.align), PAGE_BITS);
        if ((span.low - span.anchor) >> bits != (span.high - 1 - span.anchor) >> bits) {
            at(span.high - 1);
        }
    }

    // Marks come before the first write of a block. Nobody looks at them before the frame is
    // over, so a mark in an earlier block that always runs counts as well.
    void addMarks(Function &f, ArrayRef<Instruction *> work) const {
        LLVMContext &context = f.getContext();
        MDBuilder metadata(context);
        MDNode *scope = MDNode::get(context, metadata.createAliasScope("written pages", metadata.createAliasScopeDomain("guest")));
        DominatorTree tree(f);
        using Key = std::vector<uintptr_t>;
        std::map<Key, std::pair<Place, std::vector<Span>>> known;
        DenseMap<BasicBlock *, SmallVector<Instruction *, 8>> writes;
        for (Instruction *i : work) {
            if (isa<StoreInst>(i) || isa<MemIntrinsic>(i)) {
                writes[i->getParent()].push_back(i);
            }
            // The marks are apart from everything that the game itself reads and writes.
            i->setMetadata(LLVMContext::MD_noalias, scope);
        }
        for (DomTreeNode *node : depth_first(tree.getRootNode())) {
            std::map<Key, std::pair<Place, std::vector<Span>>> here;
            for (Instruction *i : writes[node->getBlock()]) {
                auto *store = dyn_cast<StoreInst>(i);
                auto *block = dyn_cast<MemIntrinsic>(i);
                Value *pointer = store ? store->getPointerOperand() : block->getRawDest();
                if (isa<AllocaInst>(getUnderlyingObject(pointer, 0))) {
                    continue; // the stack is empty between frames
                }
                auto *constant = block ? dyn_cast<ConstantInt>(block->getLength()) : nullptr;
                if (block && (!constant || constant->getZExtValue() > 1 << PAGE_BITS)) {
                    IRBuilder<> b(i);
                    FunctionCallee touch = f.getParent()->getOrInsertFunction("port_touched", b.getVoidTy(), word, word);
                    b.CreateCall(touch, {b.CreatePtrToInt(pointer, word), b.CreateZExtOrTrunc(block->getLength(), word)});
                    continue;
                }
                int64_t size = store ? layout->getTypeStoreSize(store->getValueOperand()->getType()) : constant->getZExtValue();
                if (size == 0) {
                    continue;
                }
                uint64_t align = store ? store->getAlign().value() : block->getDestAlign().valueOrOne().value();
                Place place = split(pointer);
                int64_t low = place.distance, high = low + size;
                Key key = {uintptr_t(place.root)};
                for (auto &level : place.terms) {
                    for (auto &[index, scale] : level) {
                        key.push_back(uintptr_t(index));
                        key.push_back(scale.getZExtValue());
                    }
                }
                auto before = known.find(key);
                if (before != known.end() && any_of(before->second.second, [&](const Span &span) {
                        return covers(span, low, high) && tree.dominates(span.first->getParent(), i->getParent());
                    })) {
                    continue;
                }
                auto &[_, spans] = here.try_emplace(key, place, std::vector<Span>()).first->second;
                bool joined = false;
                for (Span &span : spans) {
                    int64_t from = std::min(span.low, low), to = std::max(span.high, high);
                    if (to - from <= 1 << PAGE_BITS) {
                        span.low = from;
                        span.high = to;
                        if (align > span.align) {
                            span.align = align;
                            span.anchor = low;
                        }
                        joined = true;
                        break;
                    }
                }
                if (!joined) {
                    spans.push_back({low, high, i, low, align});
                }
            }
            for (auto &[key, value] : here) {
                auto &[place, spans] = value;
                for (const Span &span : spans) {
                    mark(place, span, scope);
                }
                auto &[_, all] = known.try_emplace(key, place, std::vector<Span>()).first->second;
                all.insert(all.end(), spans.begin(), spans.end());
            }
        }
    }

    void run(Function &f) {
        mergeLocals(f);
        SmallVector<Instruction *, 64> work;
        for (Instruction &i : instructions(f)) {
            if (isa<LoadInst>(i) || isa<StoreInst>(i) || isa<MemIntrinsic>(i) || isa<BitCastInst>(i)) {
                if (!pipeStore(i)) {
                    work.push_back(&i);
                }
            } else if (auto *call = dyn_cast<CallInst>(&i); call && !isa<IntrinsicInst>(call)) {
                // The compiler knows functions like memcmp by name. From here on it must not put
                // direct accesses in their place, because those would not be reversed.
                if (any_of(call->args(), [](Value *v) { return v->getType()->isPointerTy(); })) {
                    call->addFnAttr(Attribute::NoBuiltin);
                }
            }
        }
        if (markWrites) {
            addMarks(f, work);
        }
        for (Instruction *i : work) {
            IRBuilder<> b(i);
            if (auto *cast = dyn_cast<BitCastInst>(i)) {
                reinterpret(b, cast);
            } else if (auto *copy = dyn_cast<MemIntrinsic>(i)) {
                block(b, copy);
            } else {
                access(b, i);
            }
        }
    }

    void access(IRBuilder<> &b, Instruction *i) const {
        auto *load = dyn_cast<LoadInst>(i);
        auto *store = dyn_cast<StoreInst>(i);
        Type *type = load ? load->getType() : store->getValueOperand()->getType();
        if (type->isAggregateType() || isa<ScalableVectorType>(type)) {
            fail("aggregate access", i);
        }
        uint64_t size = layout->getTypeStoreSize(type);
        i->setOperand(load ? 0 : 1, host(b, load ? load->getPointerOperand() : store->getPointerOperand(), size));
        if (size & (size - 1)) {
            // The low end of an odd-sized access has its own alignment.
            Align align = commonAlignment(load ? load->getAlign() : store->getAlign(), size);
            load ? load->setAlignment(align) : store->setAlignment(align);
        }
        if (type->isVectorTy()) {
            if (load) {
                b.SetInsertPoint(load->getNextNode());
                Value *value = reverseLanes(b, load);
                load->replaceUsesWithIf(value, [&](Use &use) { return use.getUser() != value; });
            } else {
                store->setOperand(0, reverseLanes(b, store->getValueOperand()));
            }
        }
    }

    // Reinterpreting a vector depends on byte order when the lanes change size.
    static void reinterpret(IRBuilder<> &b, BitCastInst *cast) {
        auto *from = dyn_cast<FixedVectorType>(cast->getSrcTy());
        auto *to = dyn_cast<FixedVectorType>(cast->getDestTy());
        if ((!from && !to) || (from && to && from->getNumElements() == to->getNumElements())) {
            return;
        }
        Value *value = cast->getOperand(0);
        value = b.CreateBitCast(from ? reverseLanes(b, value) : value, cast->getDestTy());
        cast->replaceAllUsesWith(to ? reverseLanes(b, value) : value);
        cast->eraseFromParent();
    }

    // The last guest byte of a block is its first host byte.
    void block(IRBuilder<> &b, MemIntrinsic *copy) const {
        Value *length = b.CreateZExtOrTrunc(copy->getLength(), word);
        auto start = [&](Value *pointer) {
            auto [reversed, distance] = reverse(b, pointer);
            Value *end = b.CreateAdd(reversed, b.getInt32(int64_t(GUEST_REACH) + 1 - distance));
            return b.CreateIntToPtr(b.CreateSub(end, length), b.getPtrTy());
        };
        // The low end is aligned only as far as the length is.
        auto *constant = dyn_cast<ConstantInt>(length);
        uint64_t bytes = constant ? constant->getZExtValue() : 1;
        auto aligned = [&](MaybeAlign align) { return commonAlignment(align.valueOrOne(), bytes); };
        copy->setDest(start(copy->getRawDest()));
        copy->setDestAlignment(aligned(copy->getDestAlign()));
        if (auto *transfer = dyn_cast<MemTransferInst>(copy)) {
            transfer->setSource(start(transfer->getRawSource()));
            transfer->setSourceAlignment(aligned(transfer->getSourceAlign()));
        }
    }

    // Static data ------------------------------------------------------------------------

    // Append a constant to a packed list of big-endian bytes and linker-resolved pointers.
    static void flatten(Constant *value, const DataLayout &layout, SmallVectorImpl<uint8_t> &bytes,
                        SmallVectorImpl<std::pair<uint64_t, Constant *>> &pointers) {
        Type *type = value->getType();
        uint64_t start = bytes.size();
        uint64_t size = layout.getTypeAllocSize(type);
        LLVMContext &context = type->getContext();
        if (isa<ConstantAggregateZero>(value) || isa<UndefValue>(value) || isa<ConstantPointerNull>(value)) {
            bytes.append(size, 0);
            return;
        }
        if (auto *integer = dyn_cast<ConstantInt>(value)) {
            unsigned store = layout.getTypeStoreSize(type);
            APInt bits = integer->getValue().zextOrTrunc(store * 8);
            for (unsigned n = 0; n < store; n++) {
                bytes.push_back(bits.extractBitsAsZExtValue(8, (store - 1 - n) * 8));
            }
        } else if (auto *number = dyn_cast<ConstantFP>(value)) {
            flatten(ConstantInt::get(context, number->getValueAPF().bitcastToAPInt()), layout, bytes, pointers);
        } else if (auto *data = dyn_cast<ConstantDataSequential>(value)) {
            for (unsigned n = 0; n < data->getNumElements(); n++) {
                flatten(data->getElementAsConstant(n), layout, bytes, pointers);
            }
        } else if (isa<ConstantArray>(value) || isa<ConstantVector>(value)) {
            for (Value *element : value->operands()) {
                flatten(cast<Constant>(element), layout, bytes, pointers);
            }
        } else if (auto *record = dyn_cast<ConstantStruct>(value)) {
            const StructLayout *fields = layout.getStructLayout(record->getType());
            for (unsigned n = 0; n < record->getNumOperands(); n++) {
                bytes.resize(start + fields->getElementOffset(n), 0);
                flatten(record->getOperand(n), layout, bytes, pointers);
            }
        } else if (type->isPointerTy() || type->isIntegerTy(32)) {
            // An address, or an address converted to a word.
            Constant *address = type->isPointerTy() ? ConstantExpr::getPtrToInt(value, Type::getInt32Ty(context)) : value;
            if (auto *known = dyn_cast<ConstantInt>(ConstantFoldConstant(address, layout))) {
                flatten(known, layout, bytes, pointers);
            } else {
                pointers.push_back({start, value});
                bytes.append(4, 0);
            }
        } else {
            fail("unsupported initializer", value);
        }
        bytes.resize(start + size, 0);
    }

    static bool isBytes(Type *type) {
        while (auto *array = dyn_cast<ArrayType>(type)) {
            type = array->getElementType();
        }
        return type->isIntegerTy(8);
    }

    static bool isEmpty(const GlobalVariable &g) {
        return !g.hasInitializer() || g.getInitializer()->isNullValue() || isa<UndefValue>(g.getInitializer());
    }

    // Put numbers in place of the variables with a known address, and rewrite initial values as
    // bytes. port/tools/postlink.py knows from the name of a section where its bytes belong. The
    // linker places the other variables. Returns the list of shared variables.
    static std::string staticData(Module &m, const DataLayout &layout) {
        SmallVector<GlobalVariable *, 64> placed, others;
        std::string shared;
        for (GlobalVariable &g : m.globals()) {
            if (g.isThreadLocal()) {
                fail("thread-local data in guest code", &g);
            }
            if (g.hasAttribute(ADDRESS)) {
                placed.push_back(&g);
            } else if (g.hasInitializer() && !g.getName().starts_with("llvm.")) {
                others.push_back(&g);
            }
        }
        auto addressOf = [](GlobalVariable *g) {
            uint32_t address = 0;
            g->getAttribute(ADDRESS).getValueAsString().getAsInteger(10, address);
            return address;
        };
        // References first, because the initial values contain some of them.
        for (GlobalVariable *g : placed) {
            Constant *address = ConstantInt::get(Type::getInt32Ty(m.getContext()), addressOf(g));
            g->replaceAllUsesWith(ConstantExpr::getIntToPtr(address, g->getType()));
        }
        SmallVector<GlobalValue *, 64> kept;
        for (GlobalVariable *g : placed) {
            shared += (g->hasInitializer() ? "defines " : "uses ") + g->getName().str() + " variable\n";
            if (!isEmpty(*g)) {
                Constant *flat = packed(g->getInitializer(), layout);
                std::string name = "guest_at_" + utohexstr(addressOf(g));
                auto *data = new GlobalVariable(m, flat->getType(), true, GlobalValue::ExternalLinkage, flat, name);
                data->setVisibility(GlobalValue::HiddenVisibility);
                data->setAlignment(Align(1));
                data->setSection(name);
                kept.push_back(data);
            }
            g->eraseFromParent();
        }
        appendToUsed(m, kept);
        for (GlobalVariable *g : others) {
            Align align = g->getAlign().value_or(layout.getPreferredAlign(g));
            if (!isEmpty(*g) && !isBytes(g->getValueType())) {
                Constant *flat = packed(g->getInitializer(), layout);
                auto *data = new GlobalVariable(m, flat->getType(), g->isConstant(), g->getLinkage(), flat, "", g);
                data->copyAttributesFrom(g);
                data->setComdat(g->getComdat());
                data->takeName(g);
                g->replaceAllUsesWith(data);
                g->eraseFromParent();
                g = data;
            }
            if (g->hasCommonLinkage()) {
                g->setLinkage(GlobalValue::ExternalLinkage);
            }
            g->setAlignment(align);
            // The linker sorts sections by the start of their names: these follow the host's data.
            g->setSection(".data_guest");
        }
        return shared;
    }

    static Constant *packed(Constant *initial, const DataLayout &layout) {
        SmallVector<uint8_t, 0> bytes;
        SmallVector<std::pair<uint64_t, Constant *>, 0> pointers;
        flatten(initial, layout, bytes, pointers);
        SmallVector<Constant *, 16> parts;
        uint64_t at = 0;
        auto emit = [&](uint64_t end) {
            if (end > at) {
                parts.push_back(ConstantDataArray::get(initial->getContext(), ArrayRef<uint8_t>(bytes).slice(at, end - at)));
                at = end;
            }
        };
        for (auto &[offset, target] : pointers) {
            emit(offset);
            parts.push_back(target);
            at = offset + 4;
        }
        emit(bytes.size());
        return ConstantStruct::getAnon(initial->getContext(), parts, true);
    }

    PreservedAnalyses run(Module &m, ModuleAnalysisManager &) {
        layout = &m.getDataLayout();
        if (!layout->isBigEndian()) {
            fail("the module lost its big-endian layout");
        }
        word = Type::getInt32Ty(m.getContext());
        std::string variables = staticData(m, *layout);
        for (Function &f : m) {
            if (!f.isDeclaration()) {
                run(f);
                commandPipe(f);
            }
        }
        // Files also disagree about pointers, and calls across files are only optimized if the types
        // agree. A function that "only accesses memory through its pointers" has none after this.
        auto widen = [](auto &where) { where.setMemoryEffects(MemoryEffects(where.getMemoryEffects().getModRef())); };
        for (Function &f : m) {
            if (f.isIntrinsic()) {
                continue;
            }
            widen(f);
            for (Instruction &i : instructions(f)) {
                if (auto *call = dyn_cast<CallInst>(&i); call && !isa<IntrinsicInst>(call)) {
                    widen(*call);
                }
            }
        }
        passAsWords(m, [](Type *type) { return type->isPointerTy(); });
        if (!signatureFile.empty()) {
            writeSignatures(m, variables);
        }
        std::string description = layout->getStringRepresentation();
        description[0] = 'e';
        m.setDataLayout(description);
        return PreservedAnalyses::none();
    }
};

} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {LLVM_PLUGIN_API_VERSION, "GuestMemory", "0.1", [](PassBuilder &builder) {
        builder.registerPipelineStartEPCallback([](ModulePassManager &passes, OptimizationLevel) {
            passes.addPass(ConsoleSemantics());
            passes.addPass(ConsoleAddresses());
        });
        builder.registerOptimizerLastEPCallback([](ModulePassManager &passes, OptimizationLevel) {
            passes.addPass(createModuleToFunctionPassAdaptor(SplitCalculations()));
            passes.addPass(ReverseMemory());
            // Share the reversed base pointers and hoist them out of loops.
            FunctionPassManager cleanup;
            cleanup.addPass(InstCombinePass());
            cleanup.addPass(EarlyCSEPass(true));
            cleanup.addPass(GVNPass());
            cleanup.addPass(createFunctionToLoopPassAdaptor(LICMPass(LICMOptions()), true));
            cleanup.addPass(InstCombinePass());
            cleanup.addPass(ADCEPass());
            passes.addPass(createModuleToFunctionPassAdaptor(std::move(cleanup)));
        });
    }};
}
