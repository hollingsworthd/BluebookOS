#pragma once

#include "core/json.hpp"
#include "core/types.hpp"

namespace js_runtime {

// Recompile the stored source when this identifier changes.
std::string abi();
Result<ByteVec> compile(const std::string& source);

// Only pass trusted bytecode produced by compile() with the current ABI.
// Never load bytecode supplied by a plugin, a model or the virtual filesystem.
Result<void> validate(const ByteVec& bytecode);
Result<json> run(const ByteVec& bytecode, const std::vector<std::string>& argv,
                 const std::string& cwd, const std::string& input = {});

}  // namespace js_runtime
