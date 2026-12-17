// Test runner: suite registry and main(). Each test file defines a
// register*Tests() function that adds its suites here.

#include "test_framework.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
std::vector<std::unique_ptr<TestSuite>> g_suites;
}

TestSuite* createSuite(const std::string& name) {
    g_suites.push_back(std::make_unique<TestSuite>());
    g_suites.back()->suiteName = name;
    return g_suites.back().get();
}

void addTest(TestSuite* suite, const std::string& name, std::function<void()> fn) {
    suite->cases.push_back({name, std::move(fn)});
}

int main() {
    std::cout << "\n========================================\n";
    std::cout << "  Hornet Link Test Suite\n";
    std::cout << "========================================\n";

    registerV1Tests();
    registerCoreTests();
    registerProfileStoreTests();
    registerHornetV2Tests();

    int totalPass = 0, totalFail = 0;
    for (auto& suite : g_suites) {
        suite->run();
        totalPass += suite->passCount;
        totalFail += suite->failCount;
    }

    std::cout << "\n========================================\n";
    std::cout << "SUMMARY\n";
    std::cout << "========================================\n";
    std::cout << "Passed: " << totalPass << "\n";
    std::cout << "Failed: " << totalFail << "\n";
    std::cout << "Total:  " << (totalPass + totalFail) << "\n\n";

    return totalFail > 0 ? 1 : 0;
}
