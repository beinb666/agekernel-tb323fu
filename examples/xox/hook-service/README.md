# AGE service hook demo

This XOX module demonstrates AGE-owned, module-scoped hooks over the existing
AGE service patch stack. It wraps `memtest.roundtrip` method 1 (UUID
`b7c9c3a0-51a2-44d9-9a2e-0a2f6d4c9d32`), delegates to the original method, and
publishes `age.hook.stats` method 1 to read the number of observed calls.

Build with `make -C examples/xox/hook-service verify`. Install
`examples/xox/memtest/module.xox` first, then this module. Unloading this module
removes its patch and unpublishes its stats service through the normal XOX
resource cleanup path.

The hook is deliberately limited to AGE service dispatch. It does not patch
Linux kernel text, install breakpoints, or claim cross-CPU kernel rendezvous.
The guarded XOX executor gives the callback its own module execution stack and
watchdog. A callback fault quarantines the owning module; the AGE dispatcher
then skips its patch layer and continues with the remaining layers/original
service, so a bad hook cannot take down the AGE core.
