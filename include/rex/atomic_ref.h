/**
 * @file        atomic_ref.h
 * @brief       rex::atomic_ref: std::atomic_ref, or a clang builtin implementation where the
 *              standard library has none.
 *
 * The PS5 SDK ships libc++ 18, which predates std::atomic_ref (libc++ 19). The builtins behind
 * it are the same ones libc++ uses, so the behaviour matches on every platform. Only the parts
 * of the interface the engine uses are provided.
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>

#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L

namespace rex {
template <typename T>
using atomic_ref = std::atomic_ref<T>;
}  // namespace rex

#else

namespace rex {

namespace detail {

constexpr int AtomicOrder(std::memory_order order) {
  switch (order) {
    case std::memory_order_relaxed:
      return __ATOMIC_RELAXED;
    case std::memory_order_consume:
      return __ATOMIC_CONSUME;
    case std::memory_order_acquire:
      return __ATOMIC_ACQUIRE;
    case std::memory_order_release:
      return __ATOMIC_RELEASE;
    case std::memory_order_acq_rel:
      return __ATOMIC_ACQ_REL;
    case std::memory_order_seq_cst:
      return __ATOMIC_SEQ_CST;
  }
  return __ATOMIC_SEQ_CST;
}

// A failed compare-exchange may not order stronger than its success order, and may not release.
constexpr int FailureOrder(std::memory_order success) {
  switch (success) {
    case std::memory_order_release:
      return __ATOMIC_RELAXED;
    case std::memory_order_acq_rel:
      return __ATOMIC_ACQUIRE;
    default:
      return AtomicOrder(success);
  }
}

}  // namespace detail

template <typename T>
class atomic_ref {
  static_assert(std::is_trivially_copyable_v<T>, "atomic_ref requires a trivially copyable type");
  static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8,
                "atomic_ref requires a 1, 2, 4 or 8 byte type");

 public:
  static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(T), 0);
  static constexpr std::size_t required_alignment = alignof(T);

  explicit atomic_ref(T& ref) : ptr_(std::addressof(ref)) {}
  atomic_ref(const atomic_ref&) noexcept = default;

  T load(std::memory_order order = std::memory_order_seq_cst) const noexcept {
    T result{};
    __atomic_load(ptr_, std::addressof(result), detail::AtomicOrder(order));
    return result;
  }

  void store(T desired, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    __atomic_store(ptr_, std::addressof(desired), detail::AtomicOrder(order));
  }

  T exchange(T desired, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    T previous{};
    __atomic_exchange(ptr_, std::addressof(desired), std::addressof(previous),
                      detail::AtomicOrder(order));
    return previous;
  }

  bool compare_exchange_strong(T& expected, T desired,
                               std::memory_order success = std::memory_order_seq_cst) const noexcept {
    return __atomic_compare_exchange(ptr_, std::addressof(expected), std::addressof(desired), false,
                                     detail::AtomicOrder(success), detail::FailureOrder(success));
  }

  bool compare_exchange_weak(T& expected, T desired,
                             std::memory_order success = std::memory_order_seq_cst) const noexcept {
    return __atomic_compare_exchange(ptr_, std::addressof(expected), std::addressof(desired), true,
                                     detail::AtomicOrder(success), detail::FailureOrder(success));
  }

  T fetch_add(T operand, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    return __atomic_fetch_add(ptr_, operand, detail::AtomicOrder(order));
  }

  T fetch_sub(T operand, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    return __atomic_fetch_sub(ptr_, operand, detail::AtomicOrder(order));
  }

  T fetch_and(T operand, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    return __atomic_fetch_and(ptr_, operand, detail::AtomicOrder(order));
  }

  T fetch_or(T operand, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    return __atomic_fetch_or(ptr_, operand, detail::AtomicOrder(order));
  }

  T fetch_xor(T operand, std::memory_order order = std::memory_order_seq_cst) const noexcept {
    return __atomic_fetch_xor(ptr_, operand, detail::AtomicOrder(order));
  }

 private:
  T* ptr_;
};

}  // namespace rex

#endif
