#include "run/EventCondition.h"

#include <algorithm>
#include <optional>
#include <regex>

namespace zion::client {

namespace {

struct Comparison {
    std::string metric;
    std::string op;
    double      limit;
};

std::optional<Comparison> parse(const std::string& text) {
    static const std::regex form(
        R"(\s*([A-Za-z_][\w.]*)\s*(>=|<=|==|!=|>|<)\s*([-+]?(\d+(\.\d*)?|\.\d+)([eE][-+]?\d+)?)\s*)");
    std::smatch m;
    if (!std::regex_match(text, m, form)) return std::nullopt;
    try {
        return Comparison{m[1], m[2], std::stod(m[3])};
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

bool holds(const Comparison& c, const std::map<std::string, hal::Value>& values) {
    const auto it = values.find(c.metric);
    if (it == values.end()) return false;
    double v = 0;
    if (const auto* d = std::get_if<double>(&it->second))       v = *d;
    else if (const auto* i = std::get_if<int64_t>(&it->second)) v = static_cast<double>(*i);
    else if (const auto* b = std::get_if<bool>(&it->second))    v = *b ? 1 : 0;
    else return false;  // text is not a number
    if (c.op == ">")  return v > c.limit;
    if (c.op == ">=") return v >= c.limit;
    if (c.op == "<")  return v < c.limit;
    if (c.op == "<=") return v <= c.limit;
    if (c.op == "==") return v == c.limit;
    return v != c.limit;
}

} // namespace

bool readable(const hal::common::EventCondition& condition) {
    return !condition.test_name().empty() || condition.expression().empty() ||
           parse(condition.expression()).has_value();
}

std::vector<hal::TestResult> fired(const hal::common::EventCondition& condition,
                                   std::vector<hal::TestResult> results) {
    const auto passed = [](const hal::TestResult& r) {
        return r.output.status == hal::Status::PASS;
    };
    if (condition.test_name().empty() && condition.expression().empty()) {
        if (std::all_of(results.begin(), results.end(), passed)) results.clear();
        return results;
    }

    const auto comparison = parse(condition.expression());
    const auto matches = [&](const hal::TestResult& r) {
        if (!condition.test_name().empty()) {
            return (r.name == condition.test_name() || r.test_id == condition.test_name()) &&
                   passed(r) == condition.expected_pass();
        }
        return comparison && (holds(*comparison, r.output.metrics) ||
                              holds(*comparison, r.output.monitoring));
    };
    results.erase(std::remove_if(results.begin(), results.end(),
                                 [&](const hal::TestResult& r) { return !matches(r); }),
                  results.end());
    return results;
}

} // namespace zion::client
