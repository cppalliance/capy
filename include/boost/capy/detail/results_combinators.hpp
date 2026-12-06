//
// Copyright (c) 2026 Steve Gerbino
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_DETAIL_RESULTS_COMBINATORS_HPP
#define BOOST_CAPY_DETAIL_RESULTS_COMBINATORS_HPP

#include <boost/capy/concept/context_awaitable.hpp>
#include <boost/capy/results.hpp>

#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {
namespace detail {

/// True when every awaitable in the pack returns a `results`.
template<typename... As>
concept all_results_awaitables =
    (is_results_v<awaitable_result_t<As>> && ...);

/// Map a `results` specialization to its contributed payload type.
///
///   results<T>       -> T            (unwrap single)
///   results<Ts...>   -> tuple<Ts...> (zero, two, or more)
template<typename Result>
struct results_payload;

template<typename T>
struct results_payload<results<T>>
{
    using type = T;
};

template<typename... Ts>
struct results_payload<results<Ts...>>
{
    using type = std::tuple<Ts...>;
};

template<typename Result>
using results_payload_t =
    typename results_payload<std::remove_cvref_t<Result>>::type;

/// Extract the payload value(s) from a `results`,
/// matching the type produced by results_payload_t.
template<typename T>
T
extract_results_payload(results<T>&& r)
    noexcept(std::is_nothrow_move_constructible_v<T>)
{
    return std::get<1>(std::move(r));
}

template<typename... Ts>
std::tuple<Ts...>
extract_results_payload(results<Ts...>&& r)
    noexcept((std::is_nothrow_move_constructible_v<Ts> && ...))
{
    return [&]<std::size_t... Is>(std::index_sequence<Is...>)
        noexcept((std::is_nothrow_move_constructible_v<Ts> && ...))
    {
        return std::tuple<Ts...>(std::get<Is + 1>(std::move(r))...);
    }(std::index_sequence_for<Ts...>{});
}

/// Build the outer `results` for when_all from a completion-order error
/// code and a tuple of child `results`.
template<typename ResultType, typename Tuple, std::size_t... Is>
ResultType
build_when_all_results_impl(
    std::error_code ec,
    Tuple&& results,
    std::index_sequence<Is...>)
    noexcept(noexcept(ResultType{ec, extract_results_payload(
        std::move(std::get<Is>(results)))...}))
{
    return ResultType{ec, extract_results_payload(
        std::move(std::get<Is>(results)))...};
}

template<typename ResultType, typename... Results>
ResultType
build_when_all_results(
    std::error_code ec,
    std::tuple<Results...>&& results)
    noexcept(noexcept(build_when_all_results_impl<ResultType>(
        ec, std::move(results),
        std::index_sequence_for<Results...>{})))
{
    return build_when_all_results_impl<ResultType>(
        ec,
        std::move(results),
        std::index_sequence_for<Results...>{});
}

} // namespace detail
} // namespace capy
} // namespace boost

#endif
