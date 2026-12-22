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
// Static data is emitted as big-endian bytes. Pointers inside it are written by the linker in
// little-endian order, so port/tools/postlink.py swaps those and reverses the guest segments.
// See port/README.md#memory.

#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar/ADCE.h"
#include "llvm/Transforms/Scalar/EarlyCSE.h"
#include "llvm/Transforms/Scalar/GVN.h"
#include "llvm/Transforms/Scalar/LICM.h"
#include "llvm/Transforms/Scalar/LoopPassManager.h"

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

const char GUEST_FEATURES[] = "+bulk-memory,+mutable-globals,+nontrapping-fptoint,+sign-ext,+simd128";

cl::opt<std::string> moduleName("guest-module", cl::init("main"),
                                cl::desc("Program module that owns this file's static data"));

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
                    x = b.CreateFreeze(x);
                    Value *bad = b.CreateICmpEQ(y, zero);
                    Value *safe = b.CreateSelect(bad, b.getInt32(1), y);
                    bool isSigned = i->getOpcode() == Instruction::SDiv || i->getOpcode() == Instruction::SRem;
                    if (isSigned) {
                        // INT_MIN / -1 overflows on both machines.
                        Value *overflow = b.CreateAnd(b.CreateICmpEQ(x, b.getInt32(0x80000000)),
                                                      b.CreateICmpEQ(y, b.getInt32(-1)));
                        bad = b.CreateOr(bad, overflow);
                        safe = b.CreateSelect(overflow, b.getInt32(1), safe);
                    }
                    Value *quotient = isSigned ? b.CreateSDiv(x, safe) : b.CreateUDiv(x, safe);
                    Value *onError = isSigned ? b.CreateAShr(x, 31) : zero;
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
        }
        variadicFunctions(m);
        for (Function &f : m) {
            if (!f.isDeclaration()) {
                variadicCalls(f, layout);
                byValue(f, layout);
            }
            for (Argument &a : f.args()) {
                a.removeAttr(Attribute::ByVal);
            }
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
// Part 2: reversed memory
// ---------------------------------------------------------------------------------------

struct ReverseMemory : PassInfoMixin<ReverseMemory> {
    static bool isRequired() { return true; }

    IntegerType *word = nullptr;
    const DataLayout *layout = nullptr;

    // The reversed address of a guest pointer, and the constant distance to subtract from it.
    //
    // Reversal is linear below GUEST_SPACE: (p + n) ^ MASK == (p ^ MASK) - n. An address is
    // split into a root pointer, variable terms and a constant, so that the fields of a
    // structure and the elements of an array share the root's XOR.
    std::pair<Value *, int64_t> reverse(IRBuilder<> &b, Value *pointer) const {
        SmallVector<MapVector<Value *, APInt>, 4> terms;
        APInt distance(32, 0);
        while (auto *step = dyn_cast<GEPOperator>(pointer)) {
            MapVector<Value *, APInt> variable;
            if (step->getType()->isVectorTy() || !step->collectOffset(*layout, 32, variable, distance)) {
                break;
            }
            terms.push_back(std::move(variable));
            pointer = step->getPointerOperand();
        }
        Value *reversed = b.CreateXor(b.CreatePtrToInt(pointer, word), b.getInt32(GUEST_MASK));
        // Terms nearest the root change least often, so subtract them first.
        for (auto &level : llvm::reverse(terms)) {
            for (auto &[index, scale] : level) {
                Value *amount = b.CreateSExtOrTrunc(index, word);
                reversed = b.CreateSub(reversed, b.CreateMul(amount, b.getInt32(scale.getZExtValue())));
            }
        }
        return {reversed, distance.getSExtValue()};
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

    void run(Function &f) {
        mergeLocals(f);
        SmallVector<Instruction *, 64> work;
        for (Instruction &i : instructions(f)) {
            if (isa<LoadInst>(i) || isa<StoreInst>(i) || isa<MemIntrinsic>(i) || isa<BitCastInst>(i)) {
                work.push_back(&i);
            }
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
            pointers.push_back({start, value});
            bytes.append(4, 0);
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

    // Rewrite initializers as bytes and group them by module. The linker writes one segment per
    // section name, and a REL module's segments are restored each time the game loads it.
    static void staticData(Module &m, const DataLayout &layout) {
        SmallVector<GlobalVariable *, 64> work;
        for (GlobalVariable &g : m.globals()) {
            if (g.isThreadLocal()) {
                fail("thread-local data in guest code", &g);
            }
            if (g.hasInitializer() && !g.getName().starts_with("llvm.")) {
                work.push_back(&g);
            }
        }
        for (GlobalVariable *g : work) {
            Align align = g->getAlign().value_or(layout.getPreferredAlign(g));
            Constant *initial = g->getInitializer();
            bool empty = initial->isNullValue() || isa<UndefValue>(initial);
            if (!empty && !isBytes(g->getValueType())) {
                Constant *flat = packed(initial, layout);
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
            g->setSection("guest_" + moduleName + (empty ? "_bss" : "_data"));
        }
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
        staticData(m, *layout);
        for (Function &f : m) {
            if (!f.isDeclaration()) {
                run(f);
            }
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
        });
        builder.registerOptimizerLastEPCallback([](ModulePassManager &passes, OptimizationLevel) {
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
