#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <new>

#include "../diag/debug.hpp"

namespace spaceless {

template<typename T>
class mpsc_queue {
	static_assert(std::is_nothrow_move_constructible_v<T>, "mpsc_queue<T> requires nothrow move constructible T");
public:
	explicit mpsc_queue(size_t capacity) : capacity_(capacity), mask_(capacity - 1), slots_(std::make_unique<Slot[]>(capacity)) {
		ASSERT(capacity >= size_t(2) && (capacity & mask_) == 0, "Capacity must be a power of 2 >= 2", capacity, mask_);

		for (size_t i = 0; i < capacity; ++i)
			slots_[i].sequence.store(i, std::memory_order_relaxed);
	}
	
	~mpsc_queue() { while (try_dequeue()); }

	mpsc_queue(const mpsc_queue&) = delete;
	mpsc_queue& operator = (const mpsc_queue&) = delete;
	mpsc_queue(mpsc_queue&&) = delete;
	mpsc_queue& operator = (mpsc_queue&&) = delete;

	template<typename ...Args>
	void enqueue(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
		if constexpr (std::is_nothrow_constructible_v<T, Args...>) {
			size_t pos = tail_.fetch_add(1, std::memory_order_relaxed), seq;
			Slot& slot = slots_[pos & mask_];
			while ((seq = slot.sequence.load(std::memory_order_acquire)) != pos)
				slot.sequence.wait(seq, std::memory_order_acquire);
			slot.emplace(pos + 1, std::forward<Args>(args)...);
		}
		else {
			T tmp(std::forward<Args>(args)...);
			size_t pos = tail_.fetch_add(1, std::memory_order_relaxed), seq;
			Slot& slot = slots_[pos & mask_];
			while ((seq = slot.sequence.load(std::memory_order_acquire)) != pos)
				slot.sequence.wait(seq, std::memory_order_acquire);
			slot.emplace(pos + 1, std::move(tmp));
		}
	}

	template<typename ...Args>
	[[nodiscard]] bool try_enqueue(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
		auto claim = [this]() noexcept -> std::optional<size_t> {
			size_t pos = tail_.load(std::memory_order_relaxed);
			while (true) {
				Slot& slot = slots_[pos & mask_];
				size_t seq = slot.sequence.load(std::memory_order_acquire);
				intptr_t diff = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
				if (diff == 0) {
					if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
						return pos;
				}
				else if (diff < 0)
					return std::nullopt;
				else
					pos = tail_.load(std::memory_order_relaxed);
			}
		};
		if constexpr (std::is_nothrow_constructible_v<T, Args...>) {
			auto pos = claim();
			if (!pos) return false;
			slots_[*pos & mask_].emplace(*pos + 1, std::forward<Args>(args)...);
			return true;
		}
		else {
			T tmp(std::forward<Args>(args)...);
			auto pos = claim();
			if (!pos) return false;
			slots_[*pos & mask_].emplace(*pos + 1, std::move(tmp));
			return true;
		}
	}

	std::optional<T> try_dequeue() noexcept(std::is_nothrow_move_constructible_v<T>) {
		size_t h = head_.load(std::memory_order_relaxed);
		Slot& slot = slots_[h & mask_];

		if (slot.sequence.load(std::memory_order_acquire) != h + 1) return std::nullopt;

		std::optional<T> result(std::move(*slot.data()));
		head_.store(h + 1, std::memory_order_release);
		slot.reset(h + capacity_);

		return result;
	}

	void for_each_pending(auto&& fn) const noexcept {
		size_t h = head_.load(std::memory_order_acquire);
		for (size_t i = 0; i < capacity_; ++i) {
			size_t pos = h + i;
			const Slot& slot = slots_[pos & mask_];
			if (slot.sequence.load(std::memory_order_acquire) != pos + 1) break;
			fn(*slot.data());
		}
	}

	bool approximate_empty() const noexcept { return !approximate_size(); }
	bool approximate_full() const noexcept { return approximate_size() >= capacity_; }
	size_t approximate_size() const noexcept {
		size_t h = head_.load(std::memory_order_acquire);
		size_t t = tail_.load(std::memory_order_acquire);
		return t >= h ? t - h : 0;
	}
	size_t head_position() const noexcept { return head_.load(std::memory_order_acquire); }
	size_t tail_position() const noexcept { return tail_.load(std::memory_order_acquire); }
	size_t capacity() const noexcept { return capacity_; }

private:

	static constexpr size_t kCacheLineSize = 64;

	struct alignas(kCacheLineSize) Slot {
		std::atomic_size_t sequence{ 0 };
		alignas(T) std::array<std::byte, sizeof(T)> storage{};

		T* data() noexcept {
			return std::launder(reinterpret_cast<T*>(storage.data()));
		}

		const T* data() const noexcept {
			return std::launder(reinterpret_cast<const T*>(storage.data()));
		}

		template<typename ...Args>
		void emplace(size_t seq, Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
			std::construct_at(reinterpret_cast<T*>(storage.data()), std::forward<Args>(args)...);
			sequence.store(seq, std::memory_order_release);
			sequence.notify_all();
		}

		void reset(size_t seq) noexcept {
			std::destroy_at(data());
			sequence.store(seq, std::memory_order_release);
			sequence.notify_all();
		}
	};

	alignas(kCacheLineSize) std::atomic_size_t tail_{ 0 };
	alignas(kCacheLineSize) std::atomic_size_t head_{ 0 };

	const size_t capacity_;
	const size_t mask_;
	std::unique_ptr<Slot[]> slots_;
};

}
