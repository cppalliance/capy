//
// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_EX_FRAME_CB_HPP
#define BOOST_CAPY_EX_FRAME_CB_HPP

#include <boost/capy/detail/config.hpp>

#include <coroutine>

/*
    Opaque callback continuation base class (P4126R2).

    frame_cb gives non-coroutine operation states (such as run_async_op,
    root_work_base, P2300 sender bridges, and callback adapters) a valid
    std::coroutine_handle<> with zero heap allocation while hiding the
    underlying coroutine frame ABI layout behind private members.

    Passing Resume and Destroy as non-type template arguments in
    frame_cb_target lets frame_cb store the two function pointers directly
    on 64-bit MSVC, GCC, and Clang, while generating a zero-allocation
    fastcall shim in code space on 32-bit x86 Clang. Handle-to-pointer
    recovery (from_handle) is omitted because checked discrimination
    against compiler-emitted coroutine frames requires compiler support
    and every Resume and Destroy callback receives frame_cb* directly.
*/

namespace boost {
namespace capy {

class frame_cb;

namespace detail {

// Template specialization avoids GCC -fsanitize=undefined constant-folding
// rejections on != nullptr with internal-linkage function template arguments.
template<void (*Fn)(frame_cb*)>
inline constexpr bool is_nonnull_resume_v = true;

template<>
inline constexpr bool is_nonnull_resume_v<nullptr> = false;

template<void (*Fn)(frame_cb*) noexcept>
inline constexpr bool is_nonnull_destroy_v = true;

template<>
inline constexpr bool is_nonnull_destroy_v<nullptr> = false;

} // namespace detail

/** Compile-time callback binding tag for @ref frame_cb.

    Binds `Resume` and `Destroy` as template arguments so @ref frame_cb
    emits a direct two-pointer prefix on targets where the coroutine
    frame ABI matches ordinary function pointers, or synthesizes a
    compile-time calling-convention trampoline where required.

    @tparam Resume Non-null function invoked when `handle().resume()` runs.
    @tparam Destroy Non-null `noexcept` function invoked when `handle().destroy()` runs.

    @see @ref frame_cb, @ref root_work_base
*/
template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    requires (detail::is_nonnull_resume_v<Resume> &&
              detail::is_nonnull_destroy_v<Destroy>)
struct frame_cb_target {};

/** Immovable base class providing a zero-allocation `std::coroutine_handle<>`.

    Non-coroutine operation states derive from `frame_cb`, construct it
    with `frame_cb_target<&on_resume, &on_destroy>{}`, and pass
    `handle()` into `await_suspend` or `set_continuation`. Both
    `Resume` and `Destroy` callbacks may end the lifetime of the
    derived object before returning.

    @par Thread Safety
    Distinct objects: Safe.
    Shared objects: Unsafe.

    @par Example
    @par !example example

    @see @ref frame_cb_target, @ref root_work_base
*/
class frame_cb
{
#if defined(__clang__) && (defined(__i386__) || defined(_M_IX86))
    using coro_fn_t = void (__attribute__((fastcall)) *)(frame_cb*);

    // Clang on 32-bit x86 lowers coroutine frame slots with fastcall.
    template<void (*Fn)(frame_cb*)>
    static void __attribute__((fastcall)) abi_thunk(frame_cb* p)
    {
        Fn(p);
    }

    template<void (*Fn)(frame_cb*) noexcept>
    static void __attribute__((fastcall)) abi_thunk_noexcept(frame_cb* p) noexcept
    {
        Fn(p);
    }
#else
    using coro_fn_t = void (*)(frame_cb*);
#endif

    coro_fn_t resume_;
    coro_fn_t destroy_;

protected:
    /// Trivial protected destructor; prevents deletion through `frame_cb*`.
    ~frame_cb() = default;

public:
    /** Construct a callback frame bound to `Resume` and `Destroy`.

        @tparam Resume Non-null function invoked when `handle().resume()` runs.
        @tparam Destroy Non-null `noexcept` function invoked when `handle().destroy()` runs.
        @param target Compile-time tag binding `Resume` and `Destroy`.
    */
    template<void (*Resume)(frame_cb*), void (*Destroy)(frame_cb*) noexcept>
    explicit constexpr frame_cb(
        frame_cb_target<Resume, Destroy> target) noexcept
#if defined(__clang__) && (defined(__i386__) || defined(_M_IX86))
        : resume_(&abi_thunk<Resume>)
        , destroy_(&abi_thunk_noexcept<Destroy>)
#else
        : resume_(Resume)
        , destroy_(Destroy)
#endif
    {
        (void)target;
        (void)resume_;
        (void)destroy_;
        static_assert(
            detail::is_nonnull_resume_v<Resume> &&
                detail::is_nonnull_destroy_v<Destroy>,
            "frame_cb callbacks must be non-null");
    }

    /// Copy construction is disabled.
    frame_cb(frame_cb const&) = delete;

    /// Copy assignment is disabled.
    frame_cb& operator=(frame_cb const&) = delete;

    /** Return a `std::coroutine_handle<>` addressing this object.

        Calling `.resume()` or `.destroy()` on the returned handle invokes
        the bound `Resume` or `Destroy` callback with `this`, and calling
        `.done()` returns `false`.

        @return A coroutine handle addressing `*this`.
    */
    [[nodiscard]] std::coroutine_handle<> handle() noexcept
    {
        void* p = this;
#if defined(__clang__)
        // Prevent Clang alias analysis from assuming p cannot be a coroutine frame.
        __asm__("" : "+r"(p));
#endif
        return std::coroutine_handle<>::from_address(p);
    }
};

} // namespace capy
} // namespace boost

#endif
