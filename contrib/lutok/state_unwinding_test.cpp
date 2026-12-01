// Copyright (c) 2026 Pavel Grakhov <altogetherx@gmail.com>
// All rights reserved.
//
// SPDX-License-Identifier: BSD-2-Clause

/// \file state_unwinding_test.cpp
/// These tests check that Lua errors do not bypass C++ destructors in
/// callbacks. With Lua using longjmp for error propagation, an unprotected Lua
/// API call can jump to an outer lua_pcall without unwinding the intervening
/// C++ frames. Bypassing non-trivial destructors of automatic objects this way
/// is undefined behavior under [csetjmp.syn]/2 of the C++ standard.
///
/// Each test invokes a C++ callback from Lua. The callback creates a guard
/// whose destructor increments a counter, then performs an operation that
/// raises a Lua error. We check both that the outer call reports the expected
/// error and that the guard was destroyed exactly once. Protected operations
/// should pass, operations that let longjmp bypass the guard fail the check or
/// may crash.
///
/// Please note that this suite doesn't test memory allocation failures.

#include <atf-c++.hpp>

#include "lutok/exceptions.hpp"
#include "lutok/state.hpp"

namespace {

int destroyed;

struct destruction_guard {
    ~destruction_guard()
    {
        ++destroyed;
    }
};

// Creating a global in the callback invokes __newindex and raises an error.
const char* reject_global_write = R"lua(
    setmetatable(_G, {
        __newindex = function() error("fatal") end
    })
    callback()
)lua";

void
check_error_unwinds_cpp(lutok::cxx_function callback, const char* script,
                        const char* expected_message = "fatal")
{
    destroyed = 0;

    lutok::state state;
    state.open_base();

    state.push_cxx_function(callback);
    state.set_global("callback");
    state.load_string(script);

    ATF_REQUIRE_THROW_RE(lutok::api_error, expected_message,
                         state.pcall(0, 0, 0));
    ATF_REQUIRE_EQ(1, destroyed);
}

} // anonymous namespace

ATF_TEST_CASE_WITHOUT_HEAD(open_string__destructor_longjmp);
ATF_TEST_CASE_BODY(open_string__destructor_longjmp)
{
    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.open_string();
            return 0;
        },
        reject_global_write);
}

ATF_TEST_CASE_WITHOUT_HEAD(open_table__destructor_longjmp);
ATF_TEST_CASE_BODY(open_table__destructor_longjmp)
{
    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.open_table();
            return 0;
        },
        reject_global_write);
}

ATF_TEST_CASE_WITHOUT_HEAD(open_all__destructor_longjmp);
ATF_TEST_CASE_BODY(open_all__destructor_longjmp)
{
    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.open_all();
            return 0;
        },
        reject_global_write);
}

ATF_TEST_CASE_WITHOUT_HEAD(get_global__destructor_longjmp);
ATF_TEST_CASE_BODY(get_global__destructor_longjmp)
{
    // Reading a missing global in the callback invokes __index and raises an
    // error.
    const char* lua_script = R"lua(
        setmetatable(_G, { __index = function() error("fatal") end })
        callback()
    )lua";

    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.get_global("missing");
            return 0;
        },
        lua_script);
}

ATF_TEST_CASE_WITHOUT_HEAD(set_global__destructor_longjmp);
ATF_TEST_CASE_BODY(set_global__destructor_longjmp)
{
    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.push_integer(1);
            state.set_global("missing");
            return 0;
        },
        reject_global_write);
}

ATF_TEST_CASE_WITHOUT_HEAD(get_table__destructor_longjmp);
ATF_TEST_CASE_BODY(get_table__destructor_longjmp)
{
    // Pass a table whose __index raises an error when the callback reads a
    // missing key.
    const char* lua_script = R"lua(
        callback(setmetatable({}, { __index = function() error("fatal") end }))
    )lua";

    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.push_string("missing");
            state.get_table(1);
            return 0;
        },
        lua_script);
}

ATF_TEST_CASE_WITHOUT_HEAD(set_table__destructor_longjmp);
ATF_TEST_CASE_BODY(set_table__destructor_longjmp)
{
    // Pass a table whose __newindex raises an error when the callback adds a
    // key.
    const char* lua_script = R"lua(
        callback(setmetatable({}, { __newindex = function() error("fatal") end }))
    )lua";

    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.push_string("missing");
            state.push_integer(1);
            state.set_table(1);
            return 0;
        },
        lua_script);
}

ATF_TEST_CASE_WITHOUT_HEAD(pcall__destructor_longjmp);
ATF_TEST_CASE_BODY(pcall__destructor_longjmp)
{
    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.pcall(0, 0, 0);
            return 0;
        },
        "callback(function() error('fatal') end)");
}

ATF_TEST_CASE_WITHOUT_HEAD(raw_set__destructor_longjmp);
ATF_TEST_CASE_BODY(raw_set__destructor_longjmp)
{
    // Lua raises "table index is nil"
    check_error_unwinds_cpp(
        [](lutok::state& state) {
            destruction_guard guard;
            state.push_nil();
            state.push_integer(1);
            state.raw_set(1);
            return 0;
        },
        "callback({})", "table index is nil");
}

ATF_INIT_TEST_CASES(tcs)
{
    ATF_ADD_TEST_CASE(tcs, open_string__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, open_table__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, open_all__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, get_global__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, set_global__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, get_table__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, set_table__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, pcall__destructor_longjmp);
    ATF_ADD_TEST_CASE(tcs, raw_set__destructor_longjmp);
}
