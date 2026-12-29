#pragma once

#include "../core/any.hpp"
#include "io.hpp"

namespace spaceless::io {

struct writer_ref_spec : copyable {
	status write(std::span<const std::byte>);
	status flush();
	status finish();
	native_handle_t native_handle() const noexcept;
	void emergency_flush() noexcept;
};

struct writer_spec : move_only {
	status write(std::span<const std::byte>);
	status flush();
	status finish();
	native_handle_t native_handle() const noexcept;
	void emergency_flush() noexcept;
};

struct reader_spec : move_only {
	result<size_t> read_some(std::span<std::byte>);
	status read_exact(std::span<std::byte>);
};

namespace detail {

template<ByteWriter W>
struct writer_ref_shim {
	W* ptr;

	status write(std::span<const std::byte> d) { return ptr->write(d); }
	status flush() { return ptr->flush(); }
	status finish() { return ptr->finish(); }
	[[nodiscard]] native_handle_t native_handle() const noexcept {
		if constexpr (requires(const W& w) { { w.native_handle() } -> std::convertible_to<native_handle_t>; })
			return ptr->native_handle();
		else
			return invalid_handle;
	}
	void emergency_flush() noexcept {
		if constexpr (requires(W& w) { w.emergency_flush(); })
			ptr->emergency_flush();
	}
};

template<ByteWriter W>
struct writer_own_shim {
	W inner;

	status write(std::span<const std::byte> d) { return inner.write(d); }
	status flush() { return inner.flush(); }
	status finish() { return inner.finish(); }
	[[nodiscard]] native_handle_t native_handle() const noexcept {
		if constexpr (requires(const W& w) { { w.native_handle() } -> std::convertible_to<native_handle_t>; })
			return inner.native_handle();
		else
			return invalid_handle;
	}
	void emergency_flush() noexcept {
		if constexpr (requires(W& w) { w.emergency_flush(); })
			inner.emergency_flush();
	}
};

}

class writer_ref {
public:
	template<ByteWriter W>
	requires (!std::same_as<std::remove_cvref_t<W>, writer_ref>)
	writer_ref(W& w) noexcept : impl_(detail::writer_ref_shim<std::remove_reference_t<W>>{ &w }) {}

	status write(std::span<const std::byte> data) { return impl_->write(data); }
	status write(std::string_view sv) { return write(as_bytes(sv)); }
	status flush() { return impl_->flush(); }
	status finish() { return impl_->finish(); }
	[[nodiscard]] native_handle_t native_handle() const noexcept { return impl_->native_handle(); }
	void emergency_flush() noexcept { impl_->emergency_flush(); }

private:
	any<writer_ref_spec, sizeof(void*)> impl_;
};

class reader_ref {
public:
	template<ByteReader R>
	requires (!std::same_as<std::remove_cvref_t<R>, reader_ref>)
	reader_ref(R& r) noexcept : impl_(r) {}

	result<size_t> read_some(std::span<std::byte> buf) { return impl_->read_some(buf); }
	status read_exact(std::span<std::byte> buf) { return impl_->read_exact(buf); }

private:
	any<reader_spec&> impl_;
};

class any_writer {
public:
	any_writer() noexcept = default;
	any_writer(any_writer&&) noexcept = default;
	any_writer& operator = (any_writer&&) noexcept = default;

	template<std::same_as<writer_ref> Ref>
	any_writer(Ref ref) : impl_(ref) {}

	template<typename W, typename U = std::decay_t<W>>
	requires (!std::is_lvalue_reference_v<W> && !std::same_as<U, any_writer> && !std::same_as<U, writer_ref> && ByteWriter<U> && std::move_constructible<U>)
	any_writer(W&& writer) : impl_(detail::writer_own_shim<U>{ std::forward<W>(writer) }) {}

	void reset() noexcept { impl_.reset(); }
	[[nodiscard]] bool has_value() const noexcept { return impl_.has_value(); }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }

	status write(std::span<const std::byte> data) {
		if (!impl_.has_value()) return std::unexpected(errc::invalid_state);
		return impl_->write(data);
	}
	status write(std::string_view sv) { return write(as_bytes(sv)); }

	status flush() {
		if (!impl_.has_value()) return std::unexpected(errc::invalid_state);
		return impl_->flush();
	}

	status finish() {
		if (!impl_.has_value()) return std::unexpected(errc::invalid_state);
		return impl_->finish();
	}

	[[nodiscard]] native_handle_t native_handle() const noexcept {
		return impl_.has_value() ? impl_->native_handle() : invalid_handle;
	}

	void emergency_flush() noexcept {
		if (impl_.has_value())
			impl_->emergency_flush();
	}

private:
	any<writer_spec, 64> impl_;
};

class any_reader {
public:
	any_reader() noexcept = default;
	any_reader(any_reader&&) noexcept = default;
	any_reader& operator = (any_reader&&) noexcept = default;

	template<std::same_as<reader_ref> Ref>
	any_reader(Ref ref) : impl_(ref) {}

	template<typename R, typename U = std::decay_t<R>>
	requires (!std::is_lvalue_reference_v<R> && !std::same_as<U, any_reader> && !std::same_as<U, reader_ref> && ByteReader<U> && std::move_constructible<U>)
	any_reader(R&& reader) : impl_(std::forward<R>(reader)) {}

	void reset() noexcept { impl_.reset(); }
	[[nodiscard]] bool has_value() const noexcept { return impl_.has_value(); }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }

	result<size_t> read_some(std::span<std::byte> buf) {
		if (!impl_.has_value()) return std::unexpected(errc::invalid_state);
		return impl_->read_some(buf);
	}

	status read_exact(std::span<std::byte> buf) {
		if (!impl_.has_value()) return std::unexpected(errc::invalid_state);
		return impl_->read_exact(buf);
	}

private:
	any<reader_spec, 64> impl_;
};

}
