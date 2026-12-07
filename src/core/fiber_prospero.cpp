/**
 * @file        core/fiber_prospero.cpp
 * @brief       Prospero (PS5) x86-64 System V ABI cooperative fiber implementation
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <rex/thread/fiber.h>

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {

// regs layout (72 bytes = 9 x uint64_t):
//   [0] rbx
//   [1] rbp
//   [2] r12
//   [3] r13
//   [4] r14
//   [5] r15
//   [6] rsp
//   [7] mxcsr (low 32) | fpucw (bits 32..47)
extern "C" void rex_prospero_fiber_switch(uint64_t* from_regs, const uint64_t* to_regs);

__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl rex_prospero_fiber_switch\n"
    ".type rex_prospero_fiber_switch, @function\n"
    "rex_prospero_fiber_switch:\n"
    "  movq %rbx, 0(%rdi)\n"
    "  movq %rbp, 8(%rdi)\n"
    "  movq %r12, 16(%rdi)\n"
    "  movq %r13, 24(%rdi)\n"
    "  movq %r14, 32(%rdi)\n"
    "  movq %r15, 40(%rdi)\n"
    "  movq %rsp, 48(%rdi)\n"
    "  stmxcsr 56(%rdi)\n"
    "  fnstcw  60(%rdi)\n"
    "  movq 0(%rsi), %rbx\n"
    "  movq 8(%rsi), %rbp\n"
    "  movq 16(%rsi), %r12\n"
    "  movq 24(%rsi), %r13\n"
    "  movq 32(%rsi), %r14\n"
    "  movq 40(%rsi), %r15\n"
    "  ldmxcsr 56(%rsi)\n"
    "  fldcw   60(%rsi)\n"
    "  movq 48(%rsi), %rsp\n"
    "  retq\n"
    ".size rex_prospero_fiber_switch, .-rex_prospero_fiber_switch\n");

}  // namespace

namespace rex::thread {

thread_local Fiber* Fiber::tls_current_ = nullptr;

Fiber* Fiber::ConvertCurrentThread() {
  auto* f = new Fiber();
  f->is_thread_fiber_ = true;
  tls_current_ = f;
  return f;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  auto* f = new Fiber();
  f->entry_ = entry;
  f->arg_ = arg;
  if (stack_size < 64 * 1024) {
    stack_size = 64 * 1024;
  }
  stack_size = (stack_size + 0x3FFF) & ~size_t(0x3FFF);
  f->stack_ = std::aligned_alloc(64, stack_size);
  if (!f->stack_) {
    delete f;
    return nullptr;
  }
  f->stack_size_ = stack_size;

  // System V AMD64 ABI requires (%rsp % 16) == 8 on entry to a C/C++ function
  // (as if reached via CALL, which pushes an 8-byte return address onto a
  // 16-byte-aligned stack). retq in rex_prospero_fiber_switch pops 8 bytes,
  // leaving %rsp = top - 8 (aligned % 16 == 8) on entry to Trampoline.
  auto* top = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(f->stack_) + stack_size);
  top = reinterpret_cast<uint64_t*>(reinterpret_cast<uintptr_t>(top) & ~uintptr_t(0xF));
  top[-1] = 0;  // Fake return address seen by Trampoline.
  top[-2] = reinterpret_cast<uint64_t>(&Fiber::Trampoline);

  uint32_t mxcsr = 0x1F80;
  uint16_t fpucw = 0x037F;
  __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
  __asm__ volatile("fnstcw %0" : "=m"(fpucw));

  std::memset(f->regs_, 0, sizeof(f->regs_));
  f->regs_[6] = reinterpret_cast<uint64_t>(&top[-2]);
  std::memcpy(reinterpret_cast<uint8_t*>(&f->regs_[7]), &mxcsr, sizeof(mxcsr));
  std::memcpy(reinterpret_cast<uint8_t*>(&f->regs_[7]) + 4, &fpucw, sizeof(fpucw));
  return f;
}

/*static*/ void Fiber::Trampoline() {
  Fiber* f = tls_current_;
  f->entry_(f->arg_);
  std::abort();
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = tls_current_;
  if (from == target) {
    return;
  }
  tls_current_ = target;
  rex_prospero_fiber_switch(from->regs_, target->regs_);
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    tls_current_ = nullptr;
  } else {
    assert(this != tls_current_ && "Destroy called on the currently running fiber");
    std::free(stack_);
    stack_ = nullptr;
  }
  delete this;
}

}  // namespace rex::thread
