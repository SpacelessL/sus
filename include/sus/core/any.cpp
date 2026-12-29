#include "any.hpp"

#include <mutex>
#include <vector>

namespace spaceless::detail {

namespace {

struct any_registry_store {
	std::mutex mutex;
	std::vector<any_factory> factories;
};

static any_registry_store& get_store() {
	static any_registry_store store;
	return store;
}

}

bool register_any_factory(const any_factory& factory) {
	auto& store = get_store();
	std::lock_guard guard(store.mutex);
	for (const auto& f : store.factories) {
		if (f.sbo_size != factory.sbo_size || f.sbo_align != factory.sbo_align) continue;
		if (f.type_hash == factory.type_hash || f.type_name == factory.type_name) {
			if (f.vtable == factory.vtable)
				return true;
			ASSERT(false, "spaceless::any wire type collision", f.type_name, factory.type_name);
		}
	}
	store.factories.push_back(factory);
	return true;
}

std::optional<any_factory> find_any_factory(uint64_t type_hash, size_t sbo_size, size_t sbo_align) noexcept {
	auto& store = get_store();
	std::lock_guard guard(store.mutex);
	for (const auto& f : store.factories)
		if (f.type_hash == type_hash && f.sbo_size == sbo_size && f.sbo_align == sbo_align)
			return f;
	return std::nullopt;
}

std::optional<any_factory> find_any_factory(std::string_view type_name, size_t sbo_size, size_t sbo_align) noexcept {
	auto& store = get_store();
	std::lock_guard guard(store.mutex);
	for (const auto& f : store.factories)
		if (f.type_name == type_name && f.sbo_size == sbo_size && f.sbo_align == sbo_align)
			return f;
	return std::nullopt;
}

}
