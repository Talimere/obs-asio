/*
obs-asio
Copyright (C) 2026 Talimere and contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "test-framework.hpp"

#include <cstring>

/* Runs every registered test. With an argument, runs only the tests whose
 * names contain it; "--exact=<name>" runs exactly that test (used by CTest,
 * which registers each test case separately). Exit code 0 means all passed
 * and at least one test ran. */
int main(int argc, char **argv)
{
	const char *filter = argc > 1 ? argv[1] : nullptr;
	const char *exactPrefix = "--exact=";
	const bool exact = filter && std::strncmp(filter, exactPrefix, std::strlen(exactPrefix)) == 0;
	if (exact)
		filter += std::strlen(exactPrefix);
	int run = 0;
	int failedTests = 0;

	for (const auto &testCase : test::registry()) {
		if (filter && (exact ? std::strcmp(testCase.name, filter) != 0 : !std::strstr(testCase.name, filter)))
			continue;
		++run;
		const int before = test::failureCount();
		try {
			testCase.run();
		} catch (const test::RequireFailed &) {
		} catch (const std::exception &e) {
			test::fail(__FILE__, __LINE__, e.what());
		}
		const bool passed = test::failureCount() == before;
		if (!passed)
			++failedTests;
		std::printf("[%s] %s\n", passed ? " ok " : "FAIL", testCase.name);
	}

	std::printf("\n%d test(s), %d failed\n", run, failedTests);
	return failedTests == 0 && run > 0 ? 0 : 1;
}
