//
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#include "fault.hpp"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>

// A statically linked sanitizer runtime defines every form of global
// operator new and delete, so replacing them would not link. Those
// builds skip allocation faults.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
# define BOOST_CAPY_FAULT_ALLOC 0
#elif defined(__has_feature)
# if __has_feature(address_sanitizer) || \
     __has_feature(thread_sanitizer) || \
     __has_feature(memory_sanitizer)
#  define BOOST_CAPY_FAULT_ALLOC 0
# endif
#endif
#ifndef BOOST_CAPY_FAULT_ALLOC
# define BOOST_CAPY_FAULT_ALLOC 1
#endif

namespace boost {
namespace capy {
namespace test {
namespace fault {

namespace {

// Plain aggregate: the replacements must not allocate to reach it.
struct alloc_slot
{
    unsigned nth = 1;
    unsigned seen = 0;
    long live = 0;
    bool armed = false;
    bool fired = false;
    bool owned = false;
};

thread_local alloc_slot tls_alloc;

#if BOOST_CAPY_FAULT_ALLOC
void*
allocate(std::size_t n, std::size_t al) noexcept
{
    alloc_slot& s = tls_alloc;
    if(s.armed && ++s.seen == s.nth)
    {
        s.armed = false;
        s.fired = true;
        return nullptr;
    }
    if(n == 0)
        n = 1;
    void* p = al <= alignof(std::max_align_t)
        ? std::malloc(n)
        : std::aligned_alloc(al, (n + al - 1) / al * al);
    if(p && s.owned)
        ++s.live;
    return p;
}

void
deallocate(void* p) noexcept
{
    if(p && tls_alloc.owned)
        --tls_alloc.live;
    std::free(p);
}

void*
allocate_or_throw(std::size_t n, std::size_t al)
{
    if(void* p = allocate(n, al))
        return p;
    throw std::bad_alloc();
}
#endif

} // namespace

alloc_fault_scope::alloc_fault_scope(unsigned nth)
{
    if(tls_alloc.owned)
    {
        std::fputs(
            "alloc_fault_scope: a fault is already armed on this thread\n",
            stderr);
        std::abort();
    }
    tls_alloc = alloc_slot{};
    tls_alloc.nth = nth;
    tls_alloc.armed = true;
    tls_alloc.owned = true;
}

alloc_fault_scope::~alloc_fault_scope()
{
    tls_alloc.armed = false;
    tls_alloc.owned = false;
}

bool
alloc_fault_scope::available() noexcept
{
#if BOOST_CAPY_FAULT_ALLOC
    // Valgrind intercepts operator new at run time, so probe rather
    // than trust the build. A direct call cannot be elided.
    alloc_fault_scope probe(1);
    void* p = ::operator new(1, std::nothrow);
    ::operator delete(p);
    return probe.fired();
#else
    return false;
#endif
}

bool
alloc_fault_scope::fired() const noexcept
{
    return tls_alloc.fired;
}

long
alloc_fault_scope::live() const noexcept
{
    return tls_alloc.live;
}

} // fault
} // test
} // capy
} // boost

#if BOOST_CAPY_FAULT_ALLOC

// Every form is replaced, not just the ones the standard routes the
// rest through, so no form bypasses the counters.

using boost::capy::test::fault::allocate;
using boost::capy::test::fault::allocate_or_throw;
using boost::capy::test::fault::deallocate;

void* operator new(std::size_t n)
{
    return allocate_or_throw(n, 0);
}

void* operator new[](std::size_t n)
{
    return allocate_or_throw(n, 0);
}

void* operator new(std::size_t n, std::align_val_t a)
{
    return allocate_or_throw(n, static_cast<std::size_t>(a));
}

void* operator new[](std::size_t n, std::align_val_t a)
{
    return allocate_or_throw(n, static_cast<std::size_t>(a));
}

void* operator new(std::size_t n, std::nothrow_t const&) noexcept
{
    return allocate(n, 0);
}

void* operator new[](std::size_t n, std::nothrow_t const&) noexcept
{
    return allocate(n, 0);
}

void* operator new(
    std::size_t n, std::align_val_t a, std::nothrow_t const&) noexcept
{
    return allocate(n, static_cast<std::size_t>(a));
}

void* operator new[](
    std::size_t n, std::align_val_t a, std::nothrow_t const&) noexcept
{
    return allocate(n, static_cast<std::size_t>(a));
}

void operator delete(void* p) noexcept { deallocate(p); }
void operator delete[](void* p) noexcept { deallocate(p); }
void operator delete(void* p, std::size_t) noexcept { deallocate(p); }
void operator delete[](void* p, std::size_t) noexcept { deallocate(p); }
void operator delete(void* p, std::align_val_t) noexcept { deallocate(p); }
void operator delete[](void* p, std::align_val_t) noexcept { deallocate(p); }

void operator delete(void* p, std::size_t, std::align_val_t) noexcept
{
    deallocate(p);
}

void operator delete[](void* p, std::size_t, std::align_val_t) noexcept
{
    deallocate(p);
}

void operator delete(void* p, std::nothrow_t const&) noexcept
{
    deallocate(p);
}

void operator delete[](void* p, std::nothrow_t const&) noexcept
{
    deallocate(p);
}

void operator delete(void* p, std::align_val_t, std::nothrow_t const&) noexcept
{
    deallocate(p);
}

void operator delete[](
    void* p, std::align_val_t, std::nothrow_t const&) noexcept
{
    deallocate(p);
}

#endif
