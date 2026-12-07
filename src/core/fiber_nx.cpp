/**
 * @file        core/fiber_nx.cpp
 * @brief       Horizon (NX) fibers on nn::os::FiberType (N2, 2026-10-06)
 *
 * The thread's own context is the nullptr fiber (nn::os::SwitchToFiber(nullptr) returns to it),
 * so ConvertCurrentThread allocates nothing on the OS side.
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_NX, "This file is Horizon-only");

#include <rex/thread/fiber.h>

#include <nn/os/os_Fiber.h>

#include <cassert>
#include <cstdlib>
#include <new>

namespace rex::thread {

thread_local Fiber* Fiber::tls_current_ = nullptr;

Fiber* Fiber::ConvertCurrentThread() {
  auto* f = new Fiber();
  f->is_thread_fiber_ = true;
  f->nx_fiber_ = nullptr;
  tls_current_ = f;
  return f;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  auto* f = new Fiber();
  f->entry_ = entry;
  f->arg_ = arg;
  stack_size = (stack_size + 0xFFF) & ~size_t(0xFFF);
  f->stack_ = std::aligned_alloc(0x1000, stack_size);
  auto* nxf = static_cast<nn::os::FiberType*>(std::calloc(1, sizeof(nn::os::FiberType)));
  if (!f->stack_ || !nxf) {
    std::free(f->stack_);
    std::free(nxf);
    delete f;
    return nullptr;
  }
  f->nx_fiber_ = nxf;
  nn::os::InitializeFiber(
      nxf,
      [](void* a) -> nn::os::FiberType* {
        // tls_current_ was set to this fiber by SwitchTo before the switch.
        Fiber* self = Fiber::Current();
        (void)a;
        self->entry_(self->arg_);
        // A ReXGlue fiber entry never returns (it switches away for good); if it does, go
        // back to the thread context like the POSIX ucontext path with uc_link == nullptr.
        return nullptr;
      },
      f, f->stack_, stack_size, nn::os::FiberFlag_NoStackGuard);
  return f;
}

void Fiber::SwitchTo(Fiber* target) {
  tls_current_ = target;
  nn::os::SwitchToFiber(static_cast<nn::os::FiberType*>(target->nx_fiber_));
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    tls_current_ = nullptr;
  } else {
    assert(this != tls_current_ && "Destroy called on the currently running fiber");
    if (nx_fiber_) {
      nn::os::FinalizeFiber(static_cast<nn::os::FiberType*>(nx_fiber_));
      std::free(nx_fiber_);
    }
    std::free(stack_);
  }
  delete this;
}

}  // namespace rex::thread
