//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

// Reference examples for boost::capy::frame_cb, injected into its documentation by
// doc/addons/extensions/reference-snippets.lua. Declared in:
//   include/boost/capy/ex/frame_cb.hpp
//
// The tagged regions are what the reference renders; the includes,
// suppressions and namespaces around them are scaffolding. Each region gets
// its own namespace so that examples which reuse a name still compile.

#include "../doc_warnings.hpp"

#include <boost/capy.hpp>

#include <coroutine>
#include <type_traits>

namespace capy = boost::capy;

namespace {

namespace ex_1 {
// tag::example[]
struct callback_op final : private capy::frame_cb
{
    void (*fn_)(void*) = nullptr;
    void* arg_ = nullptr;

    callback_op(void (*fn)(void*), void* arg) noexcept
        : capy::frame_cb(
            capy::frame_cb_target<&on_resume, &on_destroy>{})
        , fn_(fn)
        , arg_(arg)
    {
    }

    static void on_resume(capy::frame_cb* p)
    {
        auto* self = static_cast<callback_op*>(p);
        self->fn_(self->arg_);
    }

    static void on_destroy(capy::frame_cb*) noexcept
    {
    }

    void start(void (*arm)(std::coroutine_handle<>))
    {
        arm(this->handle());
    }
};
// end::example[]

static_assert(!std::is_copy_constructible_v<callback_op>);
} // namespace ex_1

} // namespace
