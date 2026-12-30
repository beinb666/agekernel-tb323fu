# Arrogance API Diagnostic XOX

This module queries the ABI 4.11 memory and scheduler interfaces, installs an
embedded profile, and treats load success as an API smoke test. It opens the
configured PID, walks VMAs and loaded modules,
translates and reads a mapped address, creates a memory watch, subscribes to
events, and performs an initial poll.

```bash
python3 scripts/make_kernel_profile.py \
  --vmlinux /path/to/vmlinux \
  --physical-end 0x100000000 \
  --kernel-root-pa 0x12345000 \
  --page-offset 0xffff800000000000 \
  --output /tmp/age-profile.bin

make -C examples/xox/diagnostic \
  PROFILE_BIN=/tmp/age-profile.bin DIAGNOSTIC_PID=1 verify
```

The XOX remains loaded with the watch and event subscription active. Stop and
unload close every handle and end the snapshot.
