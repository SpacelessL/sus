#pragma once

#include <array>
#include <concepts>
#include <cstdint>
#include <random>
#include <type_traits>

namespace spaceless {

namespace detail {

template<typename Engine>
Engine make_seeded_engine() {
	std::random_device rd;
	std::array<uint32_t, 8> seeds{};
	for (auto& s : seeds) s = rd();
	std::seed_seq seq(seeds.begin(), seeds.end());
	return Engine(seq);
}

template<typename T>
inline constexpr bool is_uniform_int_dist_type_v =
	std::is_same_v<T, short> || std::is_same_v<T, int> || std::is_same_v<T, long> || std::is_same_v<T, long long>
	|| std::is_same_v<T, unsigned short> || std::is_same_v<T, unsigned int> || std::is_same_v<T, unsigned long> || std::is_same_v<T, unsigned long long>;

template<std::integral T>
using uniform_int_param_t = std::conditional_t<
	is_uniform_int_dist_type_v<std::remove_cv_t<T>>,
	std::remove_cv_t<T>,
	std::conditional_t<
		(sizeof(T) <= sizeof(int)),
		std::conditional_t<std::is_signed_v<T>, int, unsigned int>,
		std::conditional_t<std::is_signed_v<T>, long long, unsigned long long>
	>
>;

}

inline std::mt19937& get_mt19937() {
	thread_local std::mt19937 gen = detail::make_seeded_engine<std::mt19937>();
	return gen;
}

inline std::mt19937_64& get_mt19937_64() {
	thread_local std::mt19937_64 gen = detail::make_seeded_engine<std::mt19937_64>();
	return gen;
}

template<std::integral T>
[[nodiscard]] T get_random(T min, T max) {
	if constexpr (std::is_same_v<std::remove_cv_t<T>, bool>) {
		if (min == max) return min;
		return std::bernoulli_distribution(0.5)(get_mt19937_64());
	}
	else {
		using U = detail::uniform_int_param_t<T>;
		return static_cast<T>(std::uniform_int_distribution<U>(static_cast<U>(min), static_cast<U>(max))(get_mt19937_64()));
	}
}

template<std::floating_point T>
[[nodiscard]] T get_random(T min, T max) {
	return std::uniform_real_distribution<T>(min, max)(get_mt19937_64());
}

}
