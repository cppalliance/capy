//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Test that header file is self-contained.
#include <boost/capy/concept/decomposes_to.hpp>

#include <system_error>

#include <array>
#include <coroutine>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>

#include "test_suite.hpp"

namespace boost {
namespace capy {

// Aggregate types for testing structured bindings
struct agg0 { };
struct agg1 { int a; };
struct agg2 { int a; double b; };
struct agg3 { int a; float b; char c; };
struct agg4 { int a; float b; char c; double d; };
struct agg5 { int a; float b; char c; double d; long e; };

// Aggregate types with complex members
struct xgg1 { std::error_code ec; };
struct xgg2 { std::error_code ec; std::size_t n; };
struct xgg3 { std::error_code ec; std::string s; double d; };
struct xgg4 { std::error_code ec; std::string s; std::size_t n; int* p; };

// DecomposesTo with aggregates (arity 0)
static_assert(DecomposesTo<agg0>);
static_assert(!DecomposesTo<agg0, int>);

// DecomposesTo with aggregates (arity 1)
static_assert(DecomposesTo<agg1, int>);
static_assert(!DecomposesTo<agg1, double>);
static_assert(!DecomposesTo<agg1, int, int>);

// DecomposesTo with aggregates (arity 2)
static_assert(DecomposesTo<agg2, int, double>);
static_assert(!DecomposesTo<agg2, double, int>);
static_assert(!DecomposesTo<agg2, int>);
static_assert(!DecomposesTo<agg2, int, double, char>);

// DecomposesTo with aggregates (arity 3)
static_assert(DecomposesTo<agg3, int, float, char>);
static_assert(!DecomposesTo<agg3, int, float>);
static_assert(!DecomposesTo<agg3, int, float, char, double>);

// DecomposesTo with aggregates (arity 4)
static_assert(DecomposesTo<agg4, int, float, char, double>);
static_assert(!DecomposesTo<agg4, int, float, char>);
static_assert(!DecomposesTo<agg4, int, float, char, double, long>);

// DecomposesTo with aggregates (arity 5, unsupported)
static_assert(!DecomposesTo<agg5, int, float, char, double, long>);
static_assert(!DecomposesTo<agg5, int, float, char, double>);

// DecomposesTo with cv-qualified aggregates
static_assert(DecomposesTo<agg2 const, int, double>);
static_assert(DecomposesTo<agg2&, int, double>);
static_assert(DecomposesTo<agg2 const&, int, double>);
static_assert(DecomposesTo<agg4 const&, int, float, char, double>);

// DecomposesTo with complex aggregates (arity 1)
static_assert(DecomposesTo<xgg1, std::error_code>);
static_assert(!DecomposesTo<xgg1, int>);

// DecomposesTo with complex aggregates (arity 2)
static_assert(DecomposesTo<xgg2, std::error_code, std::size_t>);
static_assert(!DecomposesTo<xgg2, std::size_t, std::error_code>);

// DecomposesTo with complex aggregates (arity 3)
static_assert(DecomposesTo<xgg3, std::error_code, std::string, double>);
static_assert(!DecomposesTo<xgg3, std::error_code, std::string>);

// DecomposesTo with complex aggregates (arity 4)
static_assert(DecomposesTo<xgg4, std::error_code, std::string, std::size_t, int*>);
static_assert(!DecomposesTo<xgg4, std::error_code, std::string, std::size_t>);

// DecomposesTo with cv-qualified complex aggregates
static_assert(DecomposesTo<xgg2 const, std::error_code, std::size_t>);
static_assert(DecomposesTo<xgg2&, std::error_code, std::size_t>);
static_assert(DecomposesTo<xgg2 const&, std::error_code, std::size_t>);
static_assert(DecomposesTo<xgg4 const&, std::error_code, std::string, std::size_t, int*>);

// DecomposesTo with std::pair (arity 2)
static_assert(DecomposesTo<std::pair<int, double>, int, double>);
static_assert(!DecomposesTo<std::pair<int, double>, double, int>);
static_assert(!DecomposesTo<std::pair<int, double>, int>);
static_assert(!DecomposesTo<std::pair<int, double>, int, double, char>);

// DecomposesTo with std::tuple (arity 1)
static_assert(DecomposesTo<std::tuple<int>, int>);
static_assert(!DecomposesTo<std::tuple<int>, double>);

// DecomposesTo with std::tuple (arity 2)
static_assert(DecomposesTo<std::tuple<int, float>, int, float>);

// DecomposesTo with std::tuple (arity 3)
static_assert(DecomposesTo<std::tuple<int, float, char>, int, float, char>);
static_assert(!DecomposesTo<std::tuple<int, float, char>, int, float>);

// DecomposesTo with std::tuple (arity 4)
static_assert(DecomposesTo<std::tuple<int, float, char, double>, int, float, char, double>);
static_assert(!DecomposesTo<std::tuple<int, float, char, double>, int, float, char>);
static_assert(!DecomposesTo<std::tuple<int, float, char, double>, int, float, char, double, long>);

// DecomposesTo with empty tuple (arity 0)
static_assert(DecomposesTo<std::tuple<>>);

// DecomposesTo with std::array (arity 2)
static_assert(DecomposesTo<std::array<int, 2>, int, int>);
static_assert(!DecomposesTo<std::array<int, 2>, int>);

// DecomposesTo with std::array (arity 3)
static_assert(DecomposesTo<std::array<int, 3>, int, int, int>);

// DecomposesTo with std::array (arity 4)
static_assert(DecomposesTo<std::array<int, 4>, int, int, int, int>);
static_assert(!DecomposesTo<std::array<int, 4>, int, int, int>);

// DecomposesTo with cv-qualified and reference types
static_assert(DecomposesTo<std::pair<int, double> const, int, double>);
static_assert(DecomposesTo<std::pair<int, double>&, int, double>);
static_assert(DecomposesTo<std::pair<int, double> const&, int, double>);
static_assert(DecomposesTo<std::tuple<int, float, char, double> const&, int, float, char, double>);

// DecomposesTo with real-world types
static_assert(DecomposesTo<
    std::pair<std::error_code, std::size_t>,
    std::error_code, std::size_t>);

// Mock awaitable for testing AwaitableDecomposesTo
struct mock_pair_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    std::pair<std::error_code, std::size_t> await_resume() const noexcept
    {
        return {};
    }
};

struct mock_tuple_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    std::tuple<int, std::string, double> await_resume() const
    {
        return {};
    }
};

struct mock_int_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    int await_resume() const noexcept { return 0; }
};

struct mock_agg2_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    agg2 await_resume() const noexcept { return {}; }
};

struct mock_agg4_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    agg4 await_resume() const noexcept { return {}; }
};

struct mock_xgg2_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    xgg2 await_resume() const noexcept { return {}; }
};

struct mock_xgg4_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    xgg4 await_resume() const { return {}; }
};

// Mock awaitable with operator co_await
struct mock_with_co_await_op
{
    mock_pair_awaitable operator co_await() const noexcept
    {
        return {};
    }
};

// AwaitableDecomposesTo tests
static_assert(AwaitableDecomposesTo<
    mock_pair_awaitable,
    std::error_code, std::size_t>);

static_assert(AwaitableDecomposesTo<
    mock_tuple_awaitable,
    int, std::string, double>);

static_assert(!AwaitableDecomposesTo<
    mock_pair_awaitable,
    int, double>);

static_assert(!AwaitableDecomposesTo<
    mock_tuple_awaitable,
    int, std::string>);

// AwaitableDecomposesTo with aggregates (arity 2)
static_assert(AwaitableDecomposesTo<
    mock_agg2_awaitable,
    int, double>);

static_assert(!AwaitableDecomposesTo<
    mock_agg2_awaitable,
    double, int>);

// AwaitableDecomposesTo with aggregates (arity 4)
static_assert(AwaitableDecomposesTo<
    mock_agg4_awaitable,
    int, float, char, double>);

static_assert(!AwaitableDecomposesTo<
    mock_agg4_awaitable,
    int, float, char>);

static_assert(!AwaitableDecomposesTo<
    mock_agg4_awaitable,
    int, float, char, double, long>);

// AwaitableDecomposesTo with complex aggregates (arity 2)
static_assert(AwaitableDecomposesTo<
    mock_xgg2_awaitable,
    std::error_code, std::size_t>);

static_assert(!AwaitableDecomposesTo<
    mock_xgg2_awaitable,
    std::size_t, std::error_code>);

// AwaitableDecomposesTo with complex aggregates (arity 4)
static_assert(AwaitableDecomposesTo<
    mock_xgg4_awaitable,
    std::error_code, std::string, std::size_t, int*>);

static_assert(!AwaitableDecomposesTo<
    mock_xgg4_awaitable,
    std::error_code, std::string, std::size_t>);

// AwaitableDecomposesTo with operator co_await
static_assert(AwaitableDecomposesTo<
    mock_with_co_await_op,
    std::error_code, std::size_t>);

// Move-only types
struct move_only_agg
{
    std::error_code ec;
    std::unique_ptr<int> p;
};

static_assert(DecomposesTo<
    std::tuple<std::error_code, std::unique_ptr<int>>,
    std::error_code, std::unique_ptr<int>>);
static_assert(DecomposesTo<
    move_only_agg,
    std::error_code, std::unique_ptr<int>>);

// std::reference_wrapper is preserved rather than unwrapped
static_assert(DecomposesTo<
    std::tuple<std::reference_wrapper<int>>,
    std::reference_wrapper<int>>);

// Non-movable awaitable
struct mock_non_movable_awaitable
{
    mock_non_movable_awaitable() = default;
    mock_non_movable_awaitable(mock_non_movable_awaitable const&) = delete;
    mock_non_movable_awaitable(mock_non_movable_awaitable&&) = delete;

    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    std::pair<std::error_code, std::size_t> await_resume() const noexcept
    {
        return {};
    }
};

// Awaitable whose operator co_await returns an lvalue ref to a non-copyable awaiter
struct mock_ref_co_await
{
    mock_non_movable_awaitable aw;
    mock_non_movable_awaitable& operator co_await() noexcept
    {
        return aw;
    }
};

// Awaitable with lvalue-qualified await_resume
struct mock_lvalue_resume_awaitable
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    std::pair<std::error_code, std::size_t> await_resume() & noexcept
    {
        return {};
    }
};

static_assert(AwaitableDecomposesTo<
    mock_non_movable_awaitable,
    std::error_code, std::size_t>);
static_assert(AwaitableDecomposesTo<
    mock_ref_co_await,
    std::error_code, std::size_t>);
static_assert(AwaitableDecomposesTo<
    mock_lvalue_resume_awaitable,
    std::error_code, std::size_t>);

// uncomment this to see what diagnostics look like
#if 0
struct bad_agg
{
    std::error_code ec;
    std::string s;
};

struct bad_aw
{
    bool await_ready() const noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) const noexcept {}
    bad_agg await_resume() const { return {}; }
};
#endif

// A type whose awaiter is obtained via a free operator co_await.
struct mock_free_co_await { };

inline mock_int_awaitable
operator co_await(mock_free_co_await) noexcept
{
    return {};
}

// The static_asserts above cover DecomposesTo at compile time; this
// suite drives get_awaiter at runtime, which otherwise appears only in
// the unevaluated operand of awaitable_return_t.
class decomposes_to_test
{
public:
    void
    run()
    {
        // No operator co_await: get_awaiter returns the value itself.
        {
            mock_int_awaitable a;
            auto aw = detail::get_awaiter(a);
            BOOST_TEST(aw.await_ready());
        }

        // Member operator co_await.
        {
            mock_with_co_await_op a;
            auto aw = detail::get_awaiter(a);
            BOOST_TEST(aw.await_ready());
        }

        // Free operator co_await.
        {
            mock_free_co_await a;
            auto aw = detail::get_awaiter(a);
            BOOST_TEST(aw.await_ready());
        }
    }
};

TEST_SUITE(decomposes_to_test, "boost.capy.concept.decomposes_to");

} // namespace capy
} // namespace boost
