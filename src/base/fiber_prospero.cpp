/**
 * @file        base/fiber_prospero.cpp
 * @brief       PS5 (Prospero) fibers: an x86-64 System V context switch in assembly.
 *
 * The console runs the System V AMD64 ABI, so a switch saves only what a callee must preserve:
 * rbx, rbp, r12-r15, rsp and the SSE/x87 control words. ucontext is not available on the PS5 libc.
 */

#include <rex/platform.h>
#if REX_PLATFORM_PROSPERO

#include <rex/platform/thread.h>

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {

// Saved state layout, shared with Fiber::regs_:
//   [0] rbx  [1] rbp  [2] r12  [3] r13  [4] r14  [5] r15  [6] rsp
//   [7] mxcsr (bytes 56..59) and the x87 control word (bytes 60..61)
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

constexpr size_t kMinStackSize = 64 * 1024;
// Stacks are page multiples, so the guest and host allocations stay on whole 16 KiB units.
constexpr size_t kStackAlignment = 0x4000;

thread_local rex::platform::Fiber* g_current_fiber = nullptr;

}  // namespace

namespace rex::platform {

Fiber* Fiber::GetCurrent() {
  return g_current_fiber;
}

Fiber* Fiber::ConvertCurrentThread() {
  auto* f = new Fiber();
  f->is_thread_fiber_ = true;
  g_current_fiber = f;
  return f;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  if (stack_size < kMinStackSize) {
    stack_size = kMinStackSize;
  }
  stack_size = (stack_size + kStackAlignment - 1) & ~(kStackAlignment - 1);

  auto* f = new Fiber();
  f->entry_ = entry;
  f->arg_ = arg;
  f->stack_ = std::aligned_alloc(64, stack_size);
  if (!f->stack_) {
    delete f;
    return nullptr;
  }
  f->stack_size_ = stack_size;

  // The System V ABI wants (rsp % 16) == 8 on entry to a C++ function, as after a CALL. The
  // retq in rex_prospero_fiber_switch pops 8 bytes, so the slot below the top is the fake return
  // address and Trampoline is the word the switch returns into.
  auto* top = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(f->stack_) + stack_size);
  top = reinterpret_cast<uint64_t*>(reinterpret_cast<uintptr_t>(top) & ~uintptr_t(0xF));
  top[-1] = 0;
  top[-2] = reinterpret_cast<uint64_t>(&Fiber::Trampoline);

  // Fixed power-on control words (all SSE exceptions masked, round to nearest; 64-bit x87
  // precision) so a fiber never depends on whatever the creating thread had set.
  constexpr uint32_t kMxcsrDefault = 0x1F80;
  constexpr uint16_t kFpuCwDefault = 0x037F;
  const uint32_t mxcsr = kMxcsrDefault;
  const uint16_t fpucw = kFpuCwDefault;

  std::memset(f->regs_, 0, sizeof(f->regs_));
  f->regs_[6] = reinterpret_cast<uint64_t>(&top[-2]);
  std::memcpy(reinterpret_cast<uint8_t*>(&f->regs_[7]), &mxcsr, sizeof(mxcsr));
  std::memcpy(reinterpret_cast<uint8_t*>(&f->regs_[7]) + 4, &fpucw, sizeof(fpucw));
  return f;
}

/*static*/ void Fiber::Trampoline() {
  Fiber* f = g_current_fiber;
  f->entry_(f->arg_);
  // A fiber entry must never return: there is no caller frame to return to.
  std::abort();
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = g_current_fiber;
  if (from == target) {
    return;
  }
  g_current_fiber = target;
  rex_prospero_fiber_switch(from->regs_, target->regs_);
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    if (g_current_fiber == this) {
      g_current_fiber = nullptr;
    }
  } else {
    assert(this != g_current_fiber && "Destroy called on the currently running fiber");
    std::free(stack_);
    stack_ = nullptr;
  }
  delete this;
}

}  // namespace rex::platform

#endif  // REX_PLATFORM_PROSPERO
