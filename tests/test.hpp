#pragma once

#include <functional>
#include <string>
#include <vector>

namespace testfw {

struct Case { std::string name; std::function<void()> fn; };
std::vector<Case>& cases();
void register_case(const std::string& name, std::function<void()> fn);
void expect(bool condition, const char* expression, const char* file, int line);
void run_engine_tests();

#define TEST_CASE(name) \
    static void name(); \
    static const bool name##_registered = [] { testfw::register_case(#name, name); return true; }(); \
    static void name()
#define EXPECT(expr) testfw::expect(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

} // namespace testfw
