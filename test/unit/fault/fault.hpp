//
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_TEST_FAULT_HPP
#define BOOST_CAPY_TEST_FAULT_HPP

/* A cut-down copy of Corosio's fault harness (test/unit/fault there):
   the same fault_scope interface, with only the entry points Capy's
   tests need and one arm per thread.
*/

namespace boost {
namespace capy {
namespace test {
namespace fault {

/** OS entry points the harness can fail.

    Names equal the libc symbol.
*/
enum class sys
{
    pthread_create
};

/** Fail one OS call on the current thread.

    While the scope is alive, the `nth` call to `which` made on this
    thread returns its documented failure with error `err`. Calls
    before and after it forward to the real function, and other
    threads never observe the fault. An `nth` that is never reached
    leaves an arm that only counts calls.

    @par Preconditions
    No other `fault_scope` is alive on this thread; a second one
    aborts. The scope is destroyed on the thread that created it.

    @par Example
    @code
    fault_scope f(sys::pthread_create, EAGAIN);
    std::thread t([]{}); // throws std::system_error
    @endcode
*/
class fault_scope
{
public:
    /// Arm `which` to fail with `err` on its `nth` call.
    fault_scope(sys which, int err, unsigned nth = 1);

    /// Disarm, even if the fault never fired.
    ~fault_scope();

    /// Return true once the armed call has been failed.
    bool fired() const noexcept;

    /** Return how many calls to the armed symbol this arm has seen.

        @return Calls seen since the scope was constructed, including
            the one that fired.
    */
    unsigned count() const noexcept;

    fault_scope(fault_scope const&) = delete;
    fault_scope& operator=(fault_scope const&) = delete;
};

/** Return true if a call to `which` reaches the harness.

    The harness checks at startup that the dynamic loader binds the
    symbol to its replacement. A test asks here rather than asserting
    on an arm that can never fire.

    @param which The entry point to ask about.
*/
bool hook_is_live(sys which) noexcept;

/** Fail one `operator new` call on the current thread.

    While the scope is alive, the `nth` call to any form of global
    `operator new` made on this thread throws `std::bad_alloc`, or
    returns null for the `nothrow` forms. Other threads never observe
    the fault. The scope also counts allocations and deallocations on
    this thread, so a test can tell whether a failed operation released
    everything it allocated.

    @par Preconditions
    No other `alloc_fault_scope` is alive on this thread; a second one
    aborts. The scope is destroyed on the thread that created it.

    @par Example
    @code
    alloc_fault_scope f(2);
    try { make_widget(); } catch(std::bad_alloc const&) {}
    assert(f.fired() && f.live() == 0);
    @endcode
*/
class alloc_fault_scope
{
public:
    /// Arm the `nth` allocation on this thread to fail.
    explicit alloc_fault_scope(unsigned nth = 1);

    /// Disarm, even if the fault never fired.
    ~alloc_fault_scope();

    /** Check whether allocation faults can be injected in this build.

        Sanitizer builds, and programs run under Valgrind, keep their
        runtime's operator new, so a scope there never fails an
        allocation or counts live ones.

        @par Preconditions
        No `alloc_fault_scope` is alive on this thread.

        @return `true` if global operator new is replaced.
    */
    static bool available() noexcept;

    /// Return true once the armed allocation has been failed.
    bool fired() const noexcept;

    /** Return the allocations not yet released on this thread.

        @return Successful allocations minus deallocations of non-null
            pointers since the scope was constructed.
    */
    long live() const noexcept;

    alloc_fault_scope(alloc_fault_scope const&) = delete;
    alloc_fault_scope& operator=(alloc_fault_scope const&) = delete;
};

} // fault
} // test
} // capy
} // boost

#endif
