//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_FRAME_ALLOCATOR_HPP
#define BOOST_CAPY_FRAME_ALLOCATOR_HPP

#include <boost/capy/detail/config.hpp>

#include <coroutine>
#include <memory_resource>

/*  Design rationale (pdimov):

    This accessor is a thin wrapper over a thread-local pointer.
    It returns exactly what was stored, including nullptr. No
    dynamic initializer on the thread-local; a dynamic TLS
    initializer moves you into a costlier implementation bucket
    on some platforms, so avoid it.

    Null handling is the caller's responsibility (e.g. in
    promise_type::operator new). The accessor must not substitute
    a default, because there are multiple valid choices
    (new_delete_resource, the default pmr resource, etc.). If
    the allocator is not set, it reports "not set" and the
    caller interprets that however it wants.
*/

namespace boost {
namespace capy {

namespace detail {

#if (defined(BOOST_CAPY_DYN_LINK) || defined(BOOST_ALL_DYN_LINK)) && \
    !defined(BOOST_CAPY_STATIC_LINK)

/** Return this thread's frame allocator slot.

    A shared library build defines it in the library: an inline
    definition gives each module its own slot, and a coroutine created
    in one would not see the allocator a launcher in another installed.
    A static build keeps it inline, since resuming a coroutine writes
    it.

    @return A reference to the calling thread's slot.
*/
BOOST_CAPY_DECL
std::pmr::memory_resource*&
current_frame_allocator_ref() noexcept;

#else

// MSVC, GCC, and Clang < 16 may keep an inlined thread_local's address
// in a coroutine frame across a suspension, so a resumption on another
// thread would access the first thread's slot. Clang >= 16 preserves
// coroutine TLS semantics when inlined.
#if BOOST_CAPY_WORKAROUND(BOOST_CAPY_MSVC, >= 1) || \
    (!defined(__clang__) && defined(__GNUC__)) || \
    (defined(__clang__) && __clang_major__ < 16)
BOOST_CAPY_NOINLINE
#endif
inline std::pmr::memory_resource*&
current_frame_allocator_ref() noexcept
{
    static thread_local std::pmr::memory_resource* mr = nullptr;
    return mr;
}

#endif

} // namespace detail

/** Return the current frame allocator for this thread.

    This accessor exists to implement the allocator
    propagation portion of the @ref ContextAwaitable protocol.
    Launcher functions (`run_async`, `run`) set the
    thread-local value before invoking a child coroutine, and
    the @ref ContextAwaitable machinery reinstalls it each time
    a coroutine resumes. The child's `promise_type::operator new`
    reads it to allocate the coroutine frame from the correct
    resource.

    The value is only valid during a narrow execution
    window. Between a coroutine's resumption
    and the next suspension point, the protocol guarantees
    that TLS contains the allocator associated with the
    currently running chain. Outside that window the value
    is indeterminate. Only promise allocation functions,
    promise constructors, launchers, and @ref ContextAwaitable
    machinery should call this function.

    A return value of `nullptr` means "not specified":
    no allocator is established for this chain.
    The awaitable is free to use whatever allocation
    strategy makes best sense (e.g.
    `std::pmr::new_delete_resource()`).

    Use of the frame allocator is optional. An awaitable
    that does not consult this value to allocate its
    coroutine frame is never wrong. However, a conforming
    awaitable must still propagate the allocator faithfully
    so that downstream coroutines can use it.

    @return The thread-local memory_resource pointer,
    or `nullptr` if none is set.

    @see @ref set_current_frame_allocator, @ref ContextAwaitable
*/
inline
std::pmr::memory_resource*
get_current_frame_allocator() noexcept
{
    return detail::current_frame_allocator_ref();
}

/** Set the current frame allocator for this thread.

    Installs `mr` as the frame allocator read by the
    next coroutine's `promise_type::operator new` on
    this thread. Only launcher functions and
    @ref ContextAwaitable machinery should call this; see
    @ref get_current_frame_allocator for the full protocol
    description.

    Passing `nullptr` means "not specified" - no
    particular allocator is established for the chain.

    @param mr The memory_resource to install, or
    `nullptr` to clear.

    @see @ref get_current_frame_allocator, @ref ContextAwaitable
*/
inline void
set_current_frame_allocator(
    std::pmr::memory_resource* mr) noexcept
{
    detail::current_frame_allocator_ref() = mr;
}

/** Resume a coroutine handle with frame-allocator TLS protection.

    Saves the current thread-local frame allocator before
    calling `h.resume()`, then restores it after the call
    returns. This prevents a resumed coroutine's
    `await_resume` from permanently overwriting the caller's
    allocator value.

    Between a coroutine's resumption and its next child
    invocation, arbitrary user code may run. If that code
    resumes a coroutine from a different chain on this
    thread, the other coroutine's `await_resume` overwrites
    TLS with its own allocator. Without save/restore, the
    original coroutine's next child would allocate from
    the wrong resource.

    Event loops, strand dispatch loops, and any code that
    calls `.resume()` on a coroutine handle should use
    this function instead of calling `.resume()` directly.
    See the @ref Executor concept documentation for details.

    @note An exception escaping the resumed coroutine calls
    `std::terminate`.

    @param h The coroutine handle to resume.

    @see @ref get_current_frame_allocator, @ref set_current_frame_allocator
*/
// tag::safe_resume[]
inline void
safe_resume(std::coroutine_handle<> h) noexcept
{
    auto*& slot = detail::current_frame_allocator_ref();
    auto* const saved = slot;
    h.resume();
    slot = saved;
}
// end::safe_resume[]

} // namespace capy
} // namespace boost

#endif
