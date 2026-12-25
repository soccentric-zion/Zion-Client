#pragma once

#include "common.pb.h"
#include "lib_base.h"

#include <vector>

namespace zion::client {

// False when the condition has an expression that is not `metric > number`
// (or >=, <, <=, ==, !=).
bool readable(const hal::common::EventCondition& condition);

// The results of one poll that make the event fire; empty when it does not.
//   test_name  : that test, when it passed or failed as expected_pass says
//   expression : the tests whose metric satisfies it
//   neither    : all results, as soon as one of them is not a pass
std::vector<hal::TestResult> fired(const hal::common::EventCondition& condition,
                                   std::vector<hal::TestResult> results);

} // namespace zion::client
