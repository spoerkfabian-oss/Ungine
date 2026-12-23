#pragma once
#include "Commands.h"

#include <cstdio>
#include <iosfwd>
#include <optional>

namespace Cli {

// The answer to one JSON-RPC message of the Model Context Protocol, nothing for notifications.
[[nodiscard]] std::optional<json> AnswerMcp(const Context& context, const std::string& message);

// Serves until `in` ends: one message per line. `out` must carry nothing else.
void ServeMcp(const Context& context, std::istream& in, std::FILE* out);

} // namespace Cli
