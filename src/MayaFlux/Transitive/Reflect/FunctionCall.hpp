#pragma once

#include "Describe.hpp"

namespace MayaFlux::Reflect {

/**
 * @brief A function by name and its arguments as text, keyed by parameter name.
 *
 * What a std::function cannot say about itself, so it can be written down and
 * made again by a FunctionTable. Without arguments it is a name alone.
 */
using FunctionCall = std::pair<std::string, std::map<std::string, std::string, std::less<>>>;

/**
 * @struct CallRecord
 * @brief A FunctionCall as a described struct, so a saved state or document can write it.
 *
 * An empty name is an anonymous or absent function.
 */
struct CallRecord {
    std::string name;
    std::map<std::string, std::string> arguments;

    bool operator==(const CallRecord&) const = default;
};

MF_DESCRIBE(CallRecord)

/** @brief The record of a call, to be written. */
[[nodiscard]] inline CallRecord record_of(const FunctionCall& call)
{
    return { .name = call.first, .arguments = { call.second.begin(), call.second.end() } };
}

/** @brief The records of calls, in their order. */
[[nodiscard]] inline std::vector<CallRecord> records_of(const std::vector<FunctionCall>& calls)
{
    std::vector<CallRecord> records;
    records.reserve(calls.size());
    for (const auto& call : calls)
        records.push_back(record_of(call));
    return records;
}

/** @brief The call a record was written from, for a FunctionTable to make again. */
[[nodiscard]] inline FunctionCall call_of(const CallRecord& record)
{
    return { record.name, { record.arguments.begin(), record.arguments.end() } };
}

}

#include "FunctionCall.describe.hpp"
