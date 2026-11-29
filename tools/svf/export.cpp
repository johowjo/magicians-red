#include "Graphs/ConsG.h"
#include "Graphs/PAG.h"
#include "SVF-LLVM/LLVMModule.h"
#include "SVF-LLVM/PAGBuilder.h"
#include "Util/CommandLine.h"
#include "Util/Options.h"

#include "llvm/IR/Function.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using Edge = std::pair<unsigned, unsigned>;

static void check_constant(const llvm::Value *value) {
    const auto *constant = llvm::dyn_cast<llvm::Constant>(value);
    if (!constant)
        return;
    // Global initializers are checked separately; following global references
    // here could recurse forever through a self-referential initializer.
    if (llvm::isa<llvm::GlobalValue>(constant))
        return;
    if (const auto *expression = llvm::dyn_cast<llvm::ConstantExpr>(constant)) {
        switch (expression->getOpcode()) {
        case llvm::Instruction::IntToPtr:
        case llvm::Instruction::PtrToInt:
        case llvm::Instruction::AddrSpaceCast:
        case llvm::Instruction::BitCast: {
            std::string detail;
            llvm::raw_string_ostream out(detail);
            expression->print(out);
            throw std::runtime_error(
                "unsupported pointer cast constant expression: " + out.str());
        }
        default:
            break;
        }
    }
    for (const auto &operand : constant->operands())
        check_constant(operand.get());
}

static void check_printf(const llvm::CallBase &call, unsigned format_index) {
    llvm::StringRef format;
    if (call.arg_size() <= format_index ||
        !llvm::getConstantStringInfo(call.getArgOperand(format_index), format))
        throw std::runtime_error("unsupported nonliteral printf format");
    // printf only reads caller memory unless the %n conversion is used.
    // Require a literal and reject %n even with flags, width, or length.
    for (size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%')
            continue;
        if (++i == format.size())
            throw std::runtime_error("unsupported incomplete printf format");
        if (format[i] == '%')
            continue;
        for (; i < format.size(); ++i) {
            const char c = format[i];
            if (c == 'n')
                throw std::runtime_error("unsupported printf %n write");
            if (c == 'd' || c == 'i' || c == 'u' || c == 'o' || c == 'x' ||
                c == 'X' || c == 'f' || c == 'F' || c == 'e' || c == 'E' ||
                c == 'g' || c == 'G' || c == 'a' || c == 'A' || c == 'c' ||
                c == 's' || c == 'p')
                break;
            if (c == '$' || c == '.' || c == '-' || c == '+' || c == ' ' ||
                c == '#' || c == '0' || c == '*' || c == 'h' || c == 'l' ||
                c == 'j' || c == 'z' || c == 't' || c == 'L' ||
                (c >= '1' && c <= '9'))
                continue;
            throw std::runtime_error("unsupported printf conversion");
        }
        if (i == format.size())
            throw std::runtime_error("unsupported incomplete printf format");
    }
}

static bool pointer_free_type(const llvm::Type *type) {
    if (type->isPointerTy())
        return false;
    if (const auto *array = llvm::dyn_cast<llvm::ArrayType>(type))
        return pointer_free_type(array->getElementType());
    if (const auto *structure = llvm::dyn_cast<llvm::StructType>(type)) {
        if (structure->isOpaque())
            return false;
        for (const auto *field : structure->elements())
            if (!pointer_free_type(field))
                return false;
        return true;
    }
    if (const auto *vector = llvm::dyn_cast<llvm::VectorType>(type))
        return pointer_free_type(vector->getElementType());
    return type->isIntegerTy() || type->isFloatingPointTy();
}

static llvm::Type *storage_type(const llvm::Value *value,
                                std::set<const llvm::Value *> seen = {}) {
    if (!seen.insert(value).second)
        return nullptr;
    if (const auto *alloca = llvm::dyn_cast<llvm::AllocaInst>(value))
        return alloca->getAllocatedType();
    if (const auto *global = llvm::dyn_cast<llvm::GlobalVariable>(value))
        return global->getValueType();
    if (const auto *load = llvm::dyn_cast<llvm::LoadInst>(value)) {
        const auto *slot = llvm::dyn_cast<llvm::AllocaInst>(load->getPointerOperand());
        if (!slot || !slot->getAllocatedType()->isPointerTy())
            return nullptr;
        llvm::Type *type = nullptr;
        bool stored = false;
        for (const llvm::User *user : slot->users()) {
            if (const auto *store = llvm::dyn_cast<llvm::StoreInst>(user)) {
                if (store->getPointerOperand() != slot)
                    return nullptr;
                llvm::Type *candidate = storage_type(store->getValueOperand(), seen);
                if (!candidate || (type && type != candidate))
                    return nullptr;
                type = candidate;
                stored = true;
            } else if (const auto *reader = llvm::dyn_cast<llvm::LoadInst>(user)) {
                if (reader->getPointerOperand() != slot)
                    return nullptr;
            } else {
                return nullptr;
            }
        }
        return stored ? type : nullptr;
    }
    if (const auto *argument = llvm::dyn_cast<llvm::Argument>(value)) {
        const llvm::Function *function = argument->getParent();
        if (!function->hasLocalLinkage())
            return nullptr;
        llvm::Type *type = nullptr;
        bool called = false;
        for (const llvm::User *user : function->users()) {
            const auto *call = llvm::dyn_cast<llvm::CallBase>(user);
            if (!call || call->getCalledFunction() != function ||
                argument->getArgNo() >= call->arg_size())
                return nullptr;
            llvm::Type *candidate = storage_type(
                call->getArgOperand(argument->getArgNo()), seen);
            if (!candidate || (type && type != candidate))
                return nullptr;
            type = candidate;
            called = true;
        }
        return called ? type : nullptr;
    }
    return nullptr;
}

static bool full_typed_aggregate_copy(const llvm::CallBase &call,
                                      const llvm::ConstantInt &length) {
    const llvm::DataLayout &layout = call.getModule()->getDataLayout();
    const auto *destination = llvm::dyn_cast<llvm::GetElementPtrInst>(
        call.getArgOperand(0));
    const auto *source = llvm::dyn_cast<llvm::GetElementPtrInst>(
        call.getArgOperand(1));
    if (destination && source && destination->getNumIndices() == 1 &&
        source->getNumIndices() == 1 &&
        destination->getResultElementType() == source->getResultElementType()) {
        llvm::Type *type = destination->getResultElementType();
        if ((type->isStructTy() || type->isArrayTy()) && type->isSized()) {
            const auto size = layout.getTypeAllocSize(type);
            if (!size.isScalable() &&
                length.getValue().getActiveBits() <= 64 &&
                length.getZExtValue() == size.getFixedValue())
                return true;
        }
    }
    for (unsigned operand : {0u, 1u}) {
        llvm::Type *type = storage_type(call.getArgOperand(operand));
        if (!type || !type->isSized() ||
            (!type->isStructTy() && !type->isArrayTy()))
            continue;
        const auto size = layout.getTypeAllocSize(type);
        if (!size.isScalable() && length.getValue().getActiveBits() <= 64 &&
            length.getZExtValue() == size.getFixedValue())
            return true;
    }
    return false;
}

static const llvm::Value *unique_slot_value(const llvm::Value *value) {
    const auto *load = llvm::dyn_cast<llvm::LoadInst>(value);
    const auto *slot = load ? llvm::dyn_cast<llvm::AllocaInst>(load->getPointerOperand()) : nullptr;
    if (!slot)
        return nullptr;
    const llvm::Value *stored = nullptr;
    for (const llvm::User *user : slot->users()) {
        if (const auto *write = llvm::dyn_cast<llvm::StoreInst>(user)) {
            if (write->getPointerOperand() != slot ||
                (stored && stored != write->getValueOperand()))
                return nullptr;
            stored = write->getValueOperand();
        } else if (const auto *read = llvm::dyn_cast<llvm::LoadInst>(user)) {
            if (read->getPointerOperand() != slot)
                return nullptr;
        } else {
            return nullptr;
        }
    }
    return stored;
}

static std::optional<uint64_t> fixed_integer(const llvm::Value *value,
                                             std::set<const llvm::Value *> seen = {}) {
    if (!seen.insert(value).second)
        return std::nullopt;
    if (const auto *integer = llvm::dyn_cast<llvm::ConstantInt>(value)) {
        if (integer->getValue().getActiveBits() <= 64)
            return integer->getZExtValue();
        return std::nullopt;
    }
    if (const llvm::Value *stored = unique_slot_value(value))
        return fixed_integer(stored, seen);
    if (const auto *argument = llvm::dyn_cast<llvm::Argument>(value)) {
        const llvm::Function *function = argument->getParent();
        if (!function->hasLocalLinkage())
            return std::nullopt;
        std::optional<uint64_t> result;
        for (const llvm::User *user : function->users()) {
            const auto *call = llvm::dyn_cast<llvm::CallBase>(user);
            if (!call || call->getCalledFunction() != function ||
                argument->getArgNo() >= call->arg_size())
                return std::nullopt;
            auto candidate = fixed_integer(call->getArgOperand(argument->getArgNo()), seen);
            if (!candidate || (result && result != candidate))
                return std::nullopt;
            result = candidate;
        }
        return result;
    }
    return std::nullopt;
}

static bool collect_slot_writes(const llvm::Value *pointer,
                                std::vector<const llvm::Value *> &writes,
                                std::set<const llvm::Value *> &seen) {
    if (!seen.insert(pointer).second)
        return true;
    for (const llvm::User *user : pointer->users()) {
        if (const auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(user)) {
            if (gep->getPointerOperand() != pointer ||
                !collect_slot_writes(gep, writes, seen))
                return false;
        } else if (const auto *store = llvm::dyn_cast<llvm::StoreInst>(user)) {
            if (store->getPointerOperand() != pointer)
                return false;
            writes.push_back(store->getValueOperand());
        } else if (const auto *load = llvm::dyn_cast<llvm::LoadInst>(user)) {
            if (load->getPointerOperand() != pointer)
                return false;
        } else {
            return false;
        }
    }
    return true;
}

static bool field_pointer_at_offset(const llvm::Value *value, uint64_t offset,
                                    const llvm::DataLayout &layout,
                                    std::set<const llvm::Value *> seen = {}) {
    if (!seen.insert(value).second)
        return false;
    if (llvm::isa<llvm::ConstantPointerNull>(value))
        return true;
    if (const auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(value)) {
        const llvm::Value *base = gep->getPointerOperand();
        llvm::Type *type = storage_type(base);
        if (!type || !type->isStructTy() || !type->isSized())
            return false;
        const auto size = layout.getTypeAllocSize(type);
        if (size.isScalable() ||
            layout.getIndexTypeSizeInBits(gep->getType()) > 64)
            return false;
        llvm::APInt displacement(layout.getIndexTypeSizeInBits(gep->getType()), 0);
        return gep->accumulateConstantOffset(layout, displacement) &&
               displacement.getZExtValue() == offset &&
               offset < size.getFixedValue();
    }
    if (const auto *load = llvm::dyn_cast<llvm::LoadInst>(value)) {
        const llvm::Value *base = llvm::getUnderlyingObject(load->getPointerOperand());
        const auto *slot = llvm::dyn_cast<llvm::AllocaInst>(base);
        if (!slot || !slot->getAllocatedType()->isArrayTy())
            return false;
        std::vector<const llvm::Value *> writes;
        std::set<const llvm::Value *> visited;
        if (!collect_slot_writes(slot, writes, visited) || writes.empty())
            return false;
        for (const llvm::Value *stored : writes)
            if (!field_pointer_at_offset(stored, offset, layout, seen))
                return false;
        return true;
    }
    if (const auto *argument = llvm::dyn_cast<llvm::Argument>(value)) {
        const llvm::Function *function = argument->getParent();
        if (!function->hasLocalLinkage())
            return false;
        bool called = false;
        for (const llvm::User *user : function->users()) {
            const auto *call = llvm::dyn_cast<llvm::CallBase>(user);
            if (!call || call->getCalledFunction() != function ||
                argument->getArgNo() >= call->arg_size() ||
                !field_pointer_at_offset(call->getArgOperand(argument->getArgNo()),
                                         offset, layout, seen))
                return false;
            called = true;
        }
        return called;
    }
    return false;
}

static const llvm::Value *container_offset_source(const llvm::IntToPtrInst &cast) {
    const auto *sub = llvm::dyn_cast<llvm::BinaryOperator>(cast.getOperand(0));
    if (!sub || sub->getOpcode() != llvm::Instruction::Sub || !sub->hasOneUse())
        return nullptr;
    const auto *ptrtoint = llvm::dyn_cast<llvm::PtrToIntInst>(sub->getOperand(0));
    if (!ptrtoint || !ptrtoint->hasOneUse())
        return nullptr;
    const llvm::DataLayout &layout = cast.getModule()->getDataLayout();
    const auto *source_pointer = llvm::cast<llvm::PointerType>(
        ptrtoint->getPointerOperand()->getType());
    const auto *result_pointer = llvm::cast<llvm::PointerType>(cast.getType());
    if (source_pointer->getAddressSpace() != result_pointer->getAddressSpace() ||
        ptrtoint->getType()->getIntegerBitWidth() !=
            layout.getPointerSizeInBits(source_pointer->getAddressSpace()))
        return nullptr;
    const auto offset = fixed_integer(sub->getOperand(1));
    if (!offset || *offset == 0)
        return nullptr;
    const llvm::Value *source = ptrtoint->getPointerOperand();
    const llvm::Value *origin = unique_slot_value(source);
    if (!origin || !field_pointer_at_offset(origin, *offset, layout))
        return nullptr;
    return source;
}

static void check_byte_destination(const llvm::Value *destination,
                                   llvm::StringRef operation) {
    // Only permit these byte writes into storage whose LLVM type contains no
    // pointer fields. Memset may overwrite pointers in ways the monotone
    // pta-v1 solver cannot express. Typed LLVM memcpy is checked separately.
    const llvm::Type *storage = nullptr;
    if (const auto *gep = llvm::dyn_cast<llvm::GetElementPtrInst>(destination))
        storage = gep->getSourceElementType();
    else if (const auto *alloca = llvm::dyn_cast<llvm::AllocaInst>(destination))
        storage = alloca->getAllocatedType();
    else if (const auto *global = llvm::dyn_cast<llvm::GlobalVariable>(destination))
        storage = global->getValueType();
    if (!storage || !pointer_free_type(storage))
        throw std::runtime_error(
            "unsupported " + operation.str() +
            " into pointer-bearing or unproven storage");
}

static bool supported_external(const llvm::CallBase &call,
                               const llvm::Function &callee) {
    const auto name = callee.getName();
    if (name.starts_with("llvm.lifetime.") || name.starts_with("llvm.dbg.") ||
        name == "malloc" || name == "free")
        return true;
    if (name == "calloc") {
        if (call.arg_size() != 2 || !call.getType()->isPointerTy() ||
            !call.getArgOperand(0)->getType()->isIntegerTy() ||
            !call.getArgOperand(1)->getType()->isIntegerTy())
            throw std::runtime_error("unsupported signature for calloc");
        // SVF models calloc as a distinct heap allocation site.
        return true;
    }
    // These library calls only inspect pointer arguments (if any) and return
    // scalars. Their hidden C library state is outside the analyzed program.
    if (name == "srand" || name == "rand" || name == "strcmp" ||
        name == "strncmp" || name == "strcasecmp" ||
        name == "strncasecmp" || name == "strlen") {
        const bool valid =
            (name == "srand" && call.arg_size() == 1 &&
             call.getArgOperand(0)->getType()->isIntegerTy() &&
             call.getType()->isVoidTy()) ||
            (name == "rand" && call.arg_size() == 0 &&
             call.getType()->isIntegerTy()) ||
            ((name == "strcmp" || name == "strcasecmp") &&
             call.arg_size() == 2 &&
             call.getArgOperand(0)->getType()->isPointerTy() &&
             call.getArgOperand(1)->getType()->isPointerTy() &&
             call.getType()->isIntegerTy()) ||
            ((name == "strncmp" || name == "strncasecmp") &&
             call.arg_size() == 3 &&
             call.getArgOperand(0)->getType()->isPointerTy() &&
             call.getArgOperand(1)->getType()->isPointerTy() &&
             call.getArgOperand(2)->getType()->isIntegerTy() &&
             call.getType()->isIntegerTy()) ||
            (name == "strlen" && call.arg_size() == 1 &&
             call.getArgOperand(0)->getType()->isPointerTy() &&
             call.getType()->isIntegerTy());
        if (!valid)
            throw std::runtime_error("unsupported signature for " + name.str());
        return true;
    }
    if (name == "memcpy" || name == "memmove" || name == "memcmp") {
        if (call.arg_size() != 3 || !call.getArgOperand(0)->getType()->isPointerTy() ||
            !call.getArgOperand(1)->getType()->isPointerTy() ||
            !call.getArgOperand(2)->getType()->isIntegerTy() ||
            ((name == "memcpy" || name == "memmove") &&
             !call.getType()->isPointerTy()) ||
            (name == "memcmp" && !call.getType()->isIntegerTy()))
            throw std::runtime_error("unsupported signature for " + name.str());
        if (name == "memcpy" || name == "memmove") {
            check_byte_destination(call.getArgOperand(0), name);
            if (!call.use_empty())
                throw std::runtime_error("unsupported used return from " +
                                         name.str());
        }
        return true;
    }
    if (name == "memset") {
        if (call.arg_size() != 3 ||
            !call.getArgOperand(0)->getType()->isPointerTy() ||
            !call.getArgOperand(1)->getType()->isIntegerTy() ||
            !call.getArgOperand(2)->getType()->isIntegerTy() ||
            !call.getType()->isPointerTy())
            throw std::runtime_error("unsupported signature for memset");
        check_byte_destination(call.getArgOperand(0), name);
        if (!call.use_empty())
            throw std::runtime_error("unsupported used return from memset");
        return true;
    }
    if (name.starts_with("llvm.memcpy.")) {
        if (call.arg_size() != 4 ||
            !call.getArgOperand(0)->getType()->isPointerTy() ||
            !call.getArgOperand(1)->getType()->isPointerTy() ||
            !call.getArgOperand(2)->getType()->isIntegerTy() ||
            !call.getArgOperand(3)->getType()->isIntegerTy(1) ||
            !call.getType()->isVoidTy())
            throw std::runtime_error("unsupported LLVM memcpy signature");
        // SVF's field-insensitive external-call summary emits a representative
        // load/store pair. Require a full typed aggregate copy so partial
        // pointer-byte writes cannot create unmodelled pointer values.
        const auto *length = llvm::dyn_cast<llvm::ConstantInt>(call.getArgOperand(2));
        if (!length || length->isZero() ||
            !full_typed_aggregate_copy(call, *length))
            throw std::runtime_error("unsupported LLVM memcpy aggregate copy in " +
                                     call.getFunction()->getName().str());
        return true;
    }
    if (name.starts_with("llvm.memset.")) {
        if (call.arg_size() != 4 ||
            !call.getArgOperand(0)->getType()->isPointerTy() ||
            !call.getArgOperand(1)->getType()->isIntegerTy(8) ||
            !call.getArgOperand(2)->getType()->isIntegerTy() ||
            !call.getArgOperand(3)->getType()->isIntegerTy(1) ||
            !call.getType()->isVoidTy())
            throw std::runtime_error("unsupported LLVM memset signature");
        check_byte_destination(call.getArgOperand(0), "memset");
        return true;
    }
    if (name == "printf" || name == "fprintf") {
        if (!call.getType()->isIntegerTy() ||
            (name == "fprintf" &&
             (call.arg_size() < 2 ||
              !call.getArgOperand(0)->getType()->isPointerTy())))
            throw std::runtime_error("unsupported " + name.str() + " signature");
        // The FILE object belongs to the C library. A literal format without
        // %n reads caller values but does not write caller pointer storage.
        check_printf(call, name == "fprintf" ? 1 : 0);
        return true;
    }
    if (name == "exit" || name == "_Exit") {
        if (call.arg_size() != 1 || !call.getType()->isVoidTy() ||
            !call.getArgOperand(0)->getType()->isIntegerTy() ||
            !callee.hasFnAttribute(llvm::Attribute::NoReturn))
            throw std::runtime_error("unsupported " + name.str() + " signature");
        // Termination has no returned pointer or caller-storage write. Any
        // separately registered callbacks must be accounted for elsewhere.
        return true;
    }
    if (name == "__assert_fail") {
        if (call.arg_size() != 4 || !call.getType()->isVoidTy() ||
            !callee.hasFnAttribute(llvm::Attribute::NoReturn) ||
            !call.getArgOperand(0)->getType()->isPointerTy() ||
            !call.getArgOperand(1)->getType()->isPointerTy() ||
            !call.getArgOperand(2)->getType()->isIntegerTy() ||
            !call.getArgOperand(3)->getType()->isPointerTy())
            throw std::runtime_error("unsupported __assert_fail signature");
        // A failing assertion only reads diagnostic strings, then exits.
        return true;
    }
    return false;
}

static std::vector<std::pair<const llvm::Value *, const llvm::Value *>>
check_ir(const SVF::LLVMModuleSet &modules,
         std::vector<std::pair<std::string, std::string>> *audit = nullptr) {
    std::set<const llvm::Instruction *> allowed_casts;
    std::vector<std::pair<const llvm::Value *, const llvm::Value *>>
        container_copies;
    for (const auto &module_ref : modules.getLLVMModules())
        for (const llvm::Function &function : module_ref.get())
            for (const llvm::Instruction &instruction : llvm::instructions(function))
                if (const auto *sub = llvm::dyn_cast<llvm::BinaryOperator>(&instruction)) {
                    if (sub->getOpcode() != llvm::Instruction::Sub)
                        continue;
                    const auto *left = llvm::dyn_cast<llvm::PtrToIntInst>(sub->getOperand(0));
                    const auto *right = llvm::dyn_cast<llvm::PtrToIntInst>(sub->getOperand(1));
                    if (left && right && left->hasOneUse() && right->hasOneUse() &&
                        left->getType() == right->getType()) {
                        // A C pointer difference produces a scalar offset.
                        // Reject any separate cast or later inttoptr as before.
                        allowed_casts.insert(left);
                        allowed_casts.insert(right);
                    }
                }
    for (const auto &module_ref : modules.getLLVMModules())
        for (const llvm::Function &function : module_ref.get())
            for (const llvm::Instruction &instruction : llvm::instructions(function))
                if (const auto *cast = llvm::dyn_cast<llvm::IntToPtrInst>(&instruction))
                    if (const llvm::Value *source = container_offset_source(*cast)) {
                        const auto *sub = llvm::cast<llvm::Instruction>(cast->getOperand(0));
                        allowed_casts.insert(
                            llvm::cast<llvm::Instruction>(sub->getOperand(0)));
                        allowed_casts.insert(cast);
                        container_copies.emplace_back(source, cast);
                    }
    for (const auto &module_ref : modules.getLLVMModules()) {
        const auto inspect = [audit](const std::string &scope, auto operation) {
            try {
                operation();
            } catch (const std::runtime_error &error) {
                if (!audit)
                    throw;
                audit->emplace_back(scope, error.what());
            }
        };
        for (const llvm::GlobalVariable &global : module_ref.get().globals())
            if (global.hasInitializer())
                inspect("global " + global.getName().str(), [&] {
                    check_constant(global.getInitializer());
                });
        for (const llvm::Function &function : module_ref.get()) {
            for (const llvm::Instruction &instruction :
                 llvm::instructions(function)) {
                for (const auto &operand : instruction.operands())
                    inspect(function.getName().str(), [&] {
                        check_constant(operand.get());
                    });
                if (llvm::isa<llvm::IntToPtrInst, llvm::PtrToIntInst,
                              llvm::AddrSpaceCastInst>(
                        instruction) && !allowed_casts.count(&instruction))
                    inspect(function.getName().str(), [&] {
                        throw std::runtime_error(
                            "unsupported pointer arithmetic or cast");
                    });
                if (const auto *cast =
                        llvm::dyn_cast<llvm::BitCastInst>(&instruction))
                    if (cast->getType()->isPointerTy() ||
                        cast->getOperand(0)->getType()->isPointerTy())
                        inspect(function.getName().str(), [&] {
                            throw std::runtime_error("unsupported pointer bitcast");
                        });
                if (const auto *call =
                        llvm::dyn_cast<llvm::CallBase>(&instruction)) {
                    const llvm::Function *callee = call->getCalledFunction();
                    if (!callee)
                        inspect(function.getName().str(), [&] {
                            throw std::runtime_error("unsupported indirect call");
                        });
                    if (callee && callee->isDeclaration()) {
                        const auto name = callee->getName();
                        inspect(function.getName().str(), [&] {
                            if (!supported_external(*call, *callee))
                                throw std::runtime_error(
                                    "unsupported external or intrinsic call to " +
                                    name.str());
                        });
                    }
                }
            }
        }
    }
    return container_copies;
}

static void write_edges(std::ostream &out, const char *kind,
                        std::vector<Edge> edges) {
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    for (auto [a, b] : edges)
        out << kind << ' ' << a << ' ' << b << '\n';
}

int main(int argc, char **argv) {
    try {
        const bool audit = argc == 4 && std::string(argv[1]) == "--audit";
        if (argc != 3 && !audit)
            throw std::runtime_error(
                "usage: pta_svf_export INPUT.bc OUTPUT.pta | --audit INPUT.bc OUTPUT.tsv");

        char field_insensitive[] = "-field-limit=0";
        char *svf_argv[] = {argv[0], field_insensitive, argv[audit ? 2 : 1]};
        auto inputs = OptionBase::parseOptions(
            3, svf_argv, "Export supported SVF constraints", "<input-bitcode>");
        SVF::LLVMModuleSet::preProcessBCs(inputs);
        SVF::LLVMModuleSet::buildSVFModule(inputs);
        auto *modules = SVF::LLVMModuleSet::getLLVMModuleSet();
        std::vector<std::pair<std::string, std::string>> issues;
        const auto container_copies = check_ir(*modules, audit ? &issues : nullptr);
        if (audit) {
            std::ofstream out(argv[3]);
            if (!out)
                throw std::runtime_error("cannot open audit output file");
            for (const auto &[scope, reason] : issues)
                out << scope << '\t' << reason << '\n';
            out.flush();
            if (!out)
                throw std::runtime_error("failed to write audit output file");
            std::cerr << "audited " << issues.size() << " unsupported sites\n";
            // SVF owns process-global module state, including modules whose
            // teardown may fail after unsupported input. Output is flushed.
            std::_Exit(0);
        }

        SVF::PAGBuilder builder;
        SVF::PAG *pag = builder.build();
        if (!pag->getIndirectCallsites().empty())
            throw std::runtime_error("SVF reports unresolved indirect calls");
        SVF::ConstraintGraph graph(pag);

        // pta-v1 has no field offsets. All field objects share their base
        // allocation, and every GEP value is an ordinary copy of its base.
        const auto base_node = [pag](unsigned id) {
            return static_cast<unsigned>(pag->isGepObjVar(id)
                                             ? pag->getBaseObjVarID(id)
                                             : id);
        };
        std::map<unsigned, unsigned> objects;
        std::map<unsigned, std::string> names;
        unsigned vars = 0;
        for (const auto &[id, node] : pag->getSVFVarMap()) {
            vars = std::max(vars, static_cast<unsigned>(id + 1));
            if (!node->getValueName().empty())
                names.emplace(id, node->getValueName());
            if (SVF::SVFUtil::isa<SVF::ObjVar>(node))
                objects.emplace(base_node(id), 0);
        }
        unsigned object_index = 0;
        for (auto &[node, object] : objects)
            object = object_index++;

        std::vector<Edge> addr, copy, load, store;
        for (const auto *edge : graph.getAddrCGEdges()) {
            if (!pag->getSVFVar(edge->getDstID())->isPointer())
                continue;
            auto found = objects.find(base_node(edge->getSrcID()));
            if (found == objects.end())
                throw std::runtime_error(
                    "address edge source is not an object");
            if (pag->isBlkObj(edge->getSrcID()))
                throw std::runtime_error(
                    "unsupported unknown object " +
                    std::to_string(edge->getSrcID()) + " in addr to " +
                    std::to_string(edge->getDstID()) + ": " +
                    pag->getSVFVar(edge->getSrcID())->toString() + " -> " +
                    pag->getSVFVar(edge->getDstID())->toString());
            addr.emplace_back(base_node(edge->getDstID()), found->second);
        }
        for (const auto *edge : graph.getDirectCGEdges()) {
            if (!SVF::SVFUtil::isa<SVF::CopyCGEdge>(edge) &&
                !SVF::SVFUtil::isa<SVF::NormalGepCGEdge>(edge) &&
                !SVF::SVFUtil::isa<SVF::VariantGepCGEdge>(edge))
                throw std::runtime_error("unsupported direct constraint");
            copy.emplace_back(base_node(edge->getSrcID()),
                              base_node(edge->getDstID()));
        }
        for (const auto *edge : graph.getLoadCGEdges())
            load.emplace_back(base_node(edge->getSrcID()),
                              base_node(edge->getDstID()));
        for (const auto *edge : graph.getStoreCGEdges())
            store.emplace_back(base_node(edge->getDstID()),
                               base_node(edge->getSrcID()));
        for (const auto &[source, result] : container_copies) {
            if (!modules->hasValueNode(source) || !modules->hasValueNode(result))
                throw std::runtime_error("container offset cast has no SVF node");
            copy.emplace_back(base_node(modules->getValueNode(source)),
                              base_node(modules->getValueNode(result)));
        }

        std::ofstream out(argv[2]);
        if (!out)
            throw std::runtime_error("cannot open output file");
        out << "pta-v1\nvars " << vars << "\nobjects " << objects.size()
            << '\n';
        for (const auto &[node, object] : objects)
            out << "location " << object << ' ' << node << '\n';
        for (const auto &[node, name] : names)
            if (name.find_first_of("\r\n") == std::string::npos)
                out << "# node " << node << ' ' << name << '\n';
        for (const auto &[node, object] : objects) {
            auto name = names.find(node);
            if (name != names.end() &&
                name->second.find_first_of("\r\n") == std::string::npos)
                out << "# object " << object << ' ' << name->second << '\n';
        }
        write_edges(out, "addr", addr);
        write_edges(out, "copy", copy);
        write_edges(out, "load", load);
        write_edges(out, "store", store);
        if (!out)
            throw std::runtime_error("failed to write output file");
        std::cerr << "exported " << vars << " nodes, " << objects.size()
                  << " objects, " << addr.size() << " addr, " << copy.size()
                  << " copy, " << load.size() << " load, " << store.size()
                  << " store constraints\n";
        return 0;
    } catch (const std::exception &error) {
        // SVF owns process-global module state; its static teardown can
        // fault after rejecting malformed or unsupported bitcode. Flush the
        // diagnostic and exit without running those global destructors.
        std::cerr << "pta_svf_export: " << error.what() << std::endl;
        std::_Exit(1);
    }
}
