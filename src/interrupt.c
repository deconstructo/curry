#include "interrupt.h"
#include "gc.h"
#include <stdatomic.h>

_Atomic unsigned vm_interrupt_flag = 0;   /* read inline: interrupt.h */

void vm_interrupt_request(void) {
    atomic_fetch_or_explicit(&vm_interrupt_flag, VM_INT_USER, memory_order_release);
}

bool vm_interrupt_pending_and_clear(void) {
    if (atomic_load_explicit(&vm_interrupt_flag, memory_order_relaxed) & VM_INT_GC)
        gc_safepoint();
    /* One read-modify-write, not a load then a store: two requests before
     * the next check are one interrupt (a request means "please stop", it
     * is not counted), and a request made between a separate load and
     * store cannot be lost. */
    return (atomic_fetch_and_explicit(&vm_interrupt_flag, ~VM_INT_USER, memory_order_acquire)
            & VM_INT_USER) != 0;
}
