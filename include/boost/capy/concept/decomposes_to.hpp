//
// Copyright (c) 2025 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Michael Vandeberg
//
// Distributed under the Boost Software License, Version 1.0. (See accompanying
// file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)
//
// Official repository: https://github.com/cppalliance/capy
//

#ifndef BOOST_CAPY_CONCEPT_DECOMPOSES_TO_HPP
#define BOOST_CAPY_CONCEPT_DECOMPOSES_TO_HPP

#include <boost/capy/detail/config.hpp>

#include <concepts>
#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace boost {
namespace capy {
namespace detail {

struct any_type
{
    template <typename T>
    constexpr operator T() const noexcept;
};

template <typename T, std::size_t N>
concept is_tuple_n = requires {
    std::tuple_size<std::remove_cvref_t<T>>::value;
} && std::tuple_size<std::remove_cvref_t<T>>::value == N;

// clang-format off
template <typename T>
concept is_decomposable_1 =
    (std::is_aggregate_v<std::remove_cvref_t<T>> &&
        requires { std::remove_cvref_t<T>{ any_type{} }; } &&
        !requires { std::remove_cvref_t<T>{ any_type{}, any_type{} }; }
    ) || is_tuple_n<T, 1>;

template <typename T>
concept is_decomposable_2 = 
    (std::is_aggregate_v<std::remove_cvref_t<T>> &&
        requires { std::remove_cvref_t<T>{ any_type{}, any_type{} }; } &&
        !requires { std::remove_cvref_t<T>{ any_type{}, any_type{}, any_type{} }; }
    ) || is_tuple_n<T, 2>;

template <typename T>
concept is_decomposable_3 = 
    (std::is_aggregate_v<std::remove_cvref_t<T>> &&
        requires { std::remove_cvref_t<T>{ any_type{}, any_type{}, any_type{} }; } &&
        !requires { std::remove_cvref_t<T>{ any_type{}, any_type{}, any_type{}, any_type{} }; }
    ) || is_tuple_n<T, 3>;

template <typename T>
concept is_decomposable_4 = 
    (std::is_aggregate_v<std::remove_cvref_t<T>> &&
        requires { std::remove_cvref_t<T>{ any_type{}, any_type{}, any_type{}, any_type{} }; } &&
        !requires { std::remove_cvref_t<T>{ any_type{}, any_type{}, any_type{}, any_type{}, any_type{} }; }
    ) || is_tuple_n<T, 4>;

// clang-format on

template <is_decomposable_1 T>
auto decomposed_types(T&& t)
{
    [[maybe_unused]] auto&& [v0] = std::forward<T>(t);
    return std::type_identity<std::tuple<
        std::decay_t<decltype(v0)>>>{};
}

template <is_decomposable_2 T>
auto decomposed_types(T&& t)
{
    [[maybe_unused]] auto&& [v0, v1] = std::forward<T>(t);
    return std::type_identity<std::tuple<
        std::decay_t<decltype(v0)>,
        std::decay_t<decltype(v1)>>>{};
}

template <is_decomposable_3 T>
auto decomposed_types(T&& t)
{
    [[maybe_unused]] auto&& [v0, v1, v2] = std::forward<T>(t);
    return std::type_identity<std::tuple<
        std::decay_t<decltype(v0)>,
        std::decay_t<decltype(v1)>,
        std::decay_t<decltype(v2)>>>{};
}

template <is_decomposable_4 T>
auto decomposed_types(T&& t)
{
    [[maybe_unused]] auto&& [v0, v1, v2, v3] = std::forward<T>(t);
    return std::type_identity<std::tuple<
        std::decay_t<decltype(v0)>,
        std::decay_t<decltype(v1)>,
        std::decay_t<decltype(v2)>,
        std::decay_t<decltype(v3)>>>{};
}

template <class T>
std::type_identity<std::tuple<>> decomposed_types(T&&)
{
    return {};
}

template<typename T>
decltype(auto) get_awaiter(T&& t)
{
    if constexpr (requires { std::forward<T>(t).operator co_await(); })
    {
        return std::forward<T>(t).operator co_await();
    }
    else if constexpr (requires { operator co_await(std::forward<T>(t)); })
    {
        return operator co_await(std::forward<T>(t));
    }
    else
    {
        return std::forward<T>(t);
    }
}

template<typename A>
using awaitable_return_t = decltype(
    get_awaiter(std::declval<std::remove_reference_t<A>&>()).await_resume()
);

} // namespace detail

/** Requires a type to destructure via structured bindings into the given types.

    A type satisfies `DecomposesTo` if it can be decomposed via
    structured bindings into the specified types. This includes
    aggregates with matching member types and tuple-like types
    with matching element types.

    Only types with one to four elements are recognized. Element types
    are compared after `std::decay_t`. Zero-element tuple-like types
    (such as `std::tuple<>`) and empty aggregates without internal
    placeholder members (note: `std::array<T, 0>` is rejected on
    standard libraries whose zero-size specialization contains a
    dummy member), as well as types that do not decompose, satisfy
    `DecomposesTo<T>` with an empty `Types`.

    @par Example
    @par !example example

    @tparam T The type to decompose.
    @tparam Types The expected element types after decomposition.
*/
template <typename T, typename... Types>
concept DecomposesTo = requires(T&& t) {
    { detail::decomposed_types(std::forward<T>(t)) } ->
        std::same_as<std::type_identity<std::tuple<Types...>>>;
};

/** Requires an awaitable's result to destructure into the given types.

    A type satisfies `AwaitableDecomposesTo` if it is an awaitable
    (has `await_resume`) and its return type decomposes to the
    specified typelist.

    @par Requirements
    @li `A` must be an awaitable (directly or via `operator co_await`)
    @li The return type of `await_resume()` must decompose to `Types...`

    @par Example
    @par !example example

    @tparam A The awaitable type.
    @tparam Types The expected element types after decomposition.
*/
template<typename A, typename... Types>
concept AwaitableDecomposesTo = requires {
    typename detail::awaitable_return_t<A>;
} && DecomposesTo<detail::awaitable_return_t<A>, Types...>;

} // namespace capy
} // namespace boost

#endif
