#!/bin/bash
# Boot the mkqnximage QEMU target with user-mode networking (no root, no virbr0).
# Target ssh is forwarded to localhost:2222. Serial console goes to output/console.log.
# Run from the mkqnximage directory (the one holding output/).
exec qemu-system-x86_64 -enable-kvm -cpu host -smp ${QNX_CPUS:-1} -m 1G \
  -kernel output/ifs.bin \
  -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 \
  -device virtio-net-pci,netdev=net0,mac=52:54:00:b4:b5:31 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -pidfile output/qemu.pid -display none \
  -serial file:output/console.log -monitor none
