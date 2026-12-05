//
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::root_promise_base, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/root_promise_base.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <coroutine>
#include <exception>
#include <utility>

namespace capy = boost::capy;

namespace {

namespace ex_1 {

// tag::example[]
struct owner_root
{
    struct promise_type
        : capy::root_promise_base<promise_type>
    {
        template<class... Args>
        promise_type(capy::executor_ref ex, Args&&...)
        {
            this->bind_chain(
                std::coroutine_handle<promise_type>::from_promise(*this),
                ex, {}, capy::get_current_frame_allocator());
        }

        owner_root get_return_object()
        {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h;
};
// end::example[]

} // namespace ex_1

} // namespace
