//
// Copyright (c) 2025 Mohammad Nejati
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_HPP
#define BOOST_CAPY_HPP

/** @file
    @brief Convenience header including the core public capy components.

    Including this header provides access to core coroutine tasks and
    results, error codes and conditions, I/O algorithms, buffers,
    concepts, execution utilities, and type-erased streams. It excludes
    test helpers (`<boost/capy/test.hpp>`) and Asio adapters.
*/

// Core types
#include <boost/capy/cond.hpp>
#include <boost/capy/error.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>

// Algorithms
#include <boost/capy/when_all.hpp>
#include <boost/capy/when_any.hpp>

// Buffers
#include <boost/capy/buffers.hpp>
#include <boost/capy/buffers/buffer_copy.hpp>
#include <boost/capy/buffers/buffers_front.hpp>
#include <boost/capy/buffers/buffers_iterator.hpp>
#include <boost/capy/buffers/make_buffer.hpp>

// Concepts
#include <boost/capy/concept/buffer_archetype.hpp>
#include <boost/capy/concept/const_buffer_sequence.hpp>
#include <boost/capy/concept/decomposes_to.hpp>
#include <boost/capy/concept/execution_context.hpp>
#include <boost/capy/concept/executor.hpp>
#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/concept/context_runnable.hpp>
#include <boost/capy/concept/mutable_buffer_sequence.hpp>
#include <boost/capy/concept/read_stream.hpp>
#include <boost/capy/concept/stream.hpp>
#include <boost/capy/concept/write_stream.hpp>

// Execution
#include <boost/capy/ex/work.hpp>
#include <boost/capy/ex/frame_cb.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/async_event.hpp>
#include <boost/capy/ex/async_mutex.hpp>
#include <boost/capy/ex/async_waker.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/executor_ref.hpp>
#include <boost/capy/ex/work_guard.hpp>
#include <boost/capy/ex/frame_allocator.hpp>
#include <boost/capy/ex/immediate.hpp>
#include <boost/capy/ex/context_awaitable_promise_base.hpp>
#include <boost/capy/ex/root_promise_base.hpp>
#include <boost/capy/ex/recycling_memory_resource.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/run_sync.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/system_context.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/ex/thread_name.hpp>
#include <boost/capy/ex/thread_pool.hpp>

// I/O
#include <boost/capy/io/any_read_stream.hpp>
#include <boost/capy/io/any_stream.hpp>
#include <boost/capy/io/any_write_stream.hpp>
#include <boost/capy/io/read.hpp>
#include <boost/capy/io/read_at_least.hpp>
#include <boost/capy/io/write.hpp>

#endif
