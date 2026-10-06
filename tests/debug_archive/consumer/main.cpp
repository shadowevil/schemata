// Can this program be debugged into Schemata?
//
// It links a vendored copy of sch_cored.lib and then asks its own PDB, through
// DbgHelp, what a debugger would: where schemata::quote_identifier is, which
// source file and line that address belongs to, and what its parameters are.
// A link that did not find the archive's PDB (LNK4099) drops the archive's
// debug information, and none of the three can be answered.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <dbghelp.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/identifier.h>

namespace {

bool ends_with_path(std::string path, std::string_view tail) {
    for (char& c : path) {
        if (c == '/') {
            c = '\\';
        } else if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return path.size() >= tail.size() &&
           path.compare(path.size() - tail.size(), tail.size(), tail) == 0;
}

BOOL CALLBACK collect_name(PSYMBOL_INFO symbol, ULONG, PVOID names) {
    static_cast<std::vector<std::string>*>(names)->emplace_back(symbol->Name, symbol->NameLen);
    return TRUE;
}

} // namespace

int main() {
    // Called, so the linker keeps it.
    const std::string quoted = schemata::quote_identifier("level", schemata::Dialect::sqlite);
    std::printf("called: schemata::quote_identifier(\"level\") = %s\n", quoted.c_str());

    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
    if (!SymInitialize(process, nullptr, TRUE)) {
        std::printf("FAIL: SymInitialize, error %lu\n", GetLastError());
        return 1;
    }

    int failures = 0;

    // The function, by name.
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME] = {};
    auto* symbol         = reinterpret_cast<PSYMBOL_INFO>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen   = MAX_SYM_NAME;
    if (!SymFromName(process, "schemata::quote_identifier", symbol)) {
        std::printf("FAIL: schemata::quote_identifier is not in this program's PDB "
                    "(error %lu)\n",
                    GetLastError());
        SymCleanup(process);
        return 1;
    }
    std::printf("symbol: %s at 0x%llx\n", symbol->Name, symbol->Address);

    // The PDB it came from is this program's own.
    IMAGEHLP_MODULE64 module = {};
    module.SizeOfStruct      = sizeof(module);
    if (SymGetModuleInfo64(process, symbol->ModBase, &module)) {
        std::printf("pdb: %s (%s)\n", module.LoadedPdbName,
                    module.SymType == SymPdb ? "SymPdb" : "not a PDB");
        if (module.SymType != SymPdb || !module.LineNumbers) {
            std::printf("FAIL: the module's symbols are not a PDB with line numbers\n");
            ++failures;
        }
    }

    // Its source file and line, which is what a breakpoint is set by.
    IMAGEHLP_LINE64 line = {};
    line.SizeOfStruct    = sizeof(line);
    DWORD displacement   = 0;
    if (SymGetLineFromAddr64(process, symbol->Address, &displacement, &line)) {
        std::printf("line: %s:%lu\n", line.FileName, line.LineNumber);
        if (!ends_with_path(line.FileName, "\\src\\core\\identifier.cpp") ||
            line.LineNumber == 0) {
            std::printf("FAIL: expected a line of src/core/identifier.cpp\n");
            ++failures;
        }
    } else {
        std::printf("FAIL: no source line for schemata::quote_identifier (error %lu)\n",
                    GetLastError());
        ++failures;
    }

    // And its parameters, which a debugger shows in the frame.
    IMAGEHLP_STACK_FRAME frame = {};
    frame.InstructionOffset    = symbol->Address;
    std::vector<std::string> names;
    SymSetContext(process, &frame, nullptr);
    SymEnumSymbols(process, 0, nullptr, collect_name, &names);
    const auto has = [&](std::string_view n) {
        for (const auto& held : names) {
            if (held == n) {
                return true;
            }
        }
        return false;
    };
    std::printf("locals:");
    for (const auto& n : names) {
        std::printf(" %s", n.c_str());
    }
    std::printf("\n");
    if (!has("name") || !has("d")) {
        std::printf("FAIL: expected the parameters name and d\n");
        ++failures;
    }

    SymCleanup(process);
    if (failures == 0) {
        std::printf("Schemata resolves from this program's PDB: symbol, source line and "
                    "parameters\n");
    }
    return failures == 0 ? 0 : 1;
}
