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

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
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
        case llvm::Instruction::BitCast:
            throw std::runtime_error("unsupported pointer cast constant expression");
        default:
            break;
        }
    }
    for (const auto &operand : constant->operands())
        check_constant(operand.get());
}

static void check_printf(const llvm::CallBase &call) {
    llvm::StringRef format;
    if (call.arg_size() < 1 ||
        !llvm::getConstantStringInfo(call.getArgOperand(0), format))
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

static llvm::Type *direct_storage_type(const llvm::Value *value) {
    if (const auto *alloca = llvm::dyn_cast<llvm::AllocaInst>(value))
        return alloca->getAllocatedType();
    if (const auto *global = llvm::dyn_cast<llvm::GlobalVariable>(value))
        return global->getValueType();
    return nullptr;
}

static bool full_typed_aggregate_copy(const llvm::CallBase &call,
                                      const llvm::ConstantInt &length) {
    const llvm::DataLayout &layout = call.getModule()->getDataLayout();
    for (unsigned operand : {0u, 1u}) {
        llvm::Type *type = direct_storage_type(call.getArgOperand(operand));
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

static void check_byte_destination(const llvm::Value *destination,
                                   llvm::StringRef operation) {
    // Only permit byte writes into storage whose LLVM type contains no pointer
    // fields. Memcpy's SVF summary can crash on pointer storage; memset may
    // overwrite pointers in ways the monotone pta-v1 solver cannot express.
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
    if (name == "printf") {
        if (!call.getType()->isIntegerTy())
            throw std::runtime_error("unsupported printf signature");
        check_printf(call);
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

static void check_ir(const SVF::LLVMModuleSet &modules) {
    for (const auto &module_ref : modules.getLLVMModules()) {
        for (const llvm::GlobalVariable &global : module_ref.get().globals())
            if (global.hasInitializer())
                check_constant(global.getInitializer());
        for (const llvm::Function &function : module_ref.get()) {
            for (const llvm::Instruction &instruction :
                 llvm::instructions(function)) {
                for (const auto &operand : instruction.operands())
                    check_constant(operand.get());
                if (llvm::isa<llvm::IntToPtrInst, llvm::PtrToIntInst,
                              llvm::AddrSpaceCastInst>(
                        instruction))
                    throw std::runtime_error(
                        "unsupported pointer arithmetic or cast in " +
                        function.getName().str());
                if (const auto *cast =
                        llvm::dyn_cast<llvm::BitCastInst>(&instruction))
                    if (cast->getType()->isPointerTy() ||
                        cast->getOperand(0)->getType()->isPointerTy())
                        throw std::runtime_error(
                            "unsupported pointer bitcast in " +
                            function.getName().str());
                if (const auto *call =
                        llvm::dyn_cast<llvm::CallBase>(&instruction)) {
                    const llvm::Function *callee = call->getCalledFunction();
                    if (!callee)
                        throw std::runtime_error(
                            "unsupported indirect call in " +
                            function.getName().str());
                    if (callee->isDeclaration()) {
                        const auto name = callee->getName();
                        if (!supported_external(*call, *callee))
                            throw std::runtime_error(
                                "unsupported external or intrinsic call to " +
                                name.str());
                    }
                }
            }
        }
    }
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
        if (argc != 3)
            throw std::runtime_error(
                "usage: pta_svf_export INPUT.bc OUTPUT.pta");

        char field_insensitive[] = "-field-limit=0";
        char *svf_argv[] = {argv[0], field_insensitive, argv[1]};
        auto inputs = OptionBase::parseOptions(
            3, svf_argv, "Export supported SVF constraints", "<input-bitcode>");
        SVF::LLVMModuleSet::preProcessBCs(inputs);
        SVF::LLVMModuleSet::buildSVFModule(inputs);
        auto *modules = SVF::LLVMModuleSet::getLLVMModuleSet();
        check_ir(*modules);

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
