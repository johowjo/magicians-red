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
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"

#include <algorithm>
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
                        if (!name.starts_with("llvm.lifetime.") &&
                            !name.starts_with("llvm.dbg.") &&
                            name != "malloc" && name != "free")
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

        char *svf_argv[] = {argv[0], argv[1]};
        auto inputs = OptionBase::parseOptions(
            2, svf_argv, "Export supported SVF constraints", "<input-bitcode>");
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
        std::cerr << "pta_svf_export: " << error.what() << '\n';
        return 1;
    }
}
