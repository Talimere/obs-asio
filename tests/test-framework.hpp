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

#pragma once

/* Minimal test framework: no dependencies, so the tests build anywhere the
 * plugin does. TEST_CASE registers a test; CHECK records a failure and keeps
 * going; REQUIRE stops the current test. */

#include <cstdio>
#include <stdexcept>
#include <vector>

namespace test {

struct Case {
	const char *name;
	void (*run)();
};

inline std::vector<Case> &registry()
{
	static std::vector<Case> cases;
	return cases;
}

inline int &failureCount()
{
	static int failures = 0;
	return failures;
}

struct Registrar {
	Registrar(const char *name, void (*run)()) { registry().push_back({name, run}); }
};

struct RequireFailed : std::runtime_error {
	RequireFailed() : std::runtime_error("REQUIRE failed") {}
};

inline void fail(const char *file, int line, const char *expression)
{
	++failureCount();
	std::fprintf(stderr, "%s(%d): check failed: %s\n", file, line, expression);
}

} // namespace test

#define TEST_CASE(name)                                         \
	static void name();                                     \
	static const test::Registrar name##_registrar(#name, name); \
	static void name()

#define CHECK(expression)                                               \
	do {                                                            \
		if (!(expression))                                      \
			test::fail(__FILE__, __LINE__, #expression);    \
	} while (0)

#define REQUIRE(expression)                                             \
	do {                                                            \
		if (!(expression)) {                                    \
			test::fail(__FILE__, __LINE__, #expression);    \
			throw test::RequireFailed();                    \
		}                                                       \
	} while (0)
