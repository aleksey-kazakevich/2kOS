# 2kOS

**2kOS** is a 64-bit operating system written from scratch in C and assembly for the `x86_64` architecture. Designed with a focus on clean architecture, minimal resource usage, and real-world hardware compatibility, it runs smoothly on both physical `x86_64` machines and emulators without relying on third-party OS components.

## Key Architectural Concepts

* **Real Hardware Ready:** Built and tested directly on physical `x86_64` hardware (including low-end netbooks and legacy systems), not just inside virtual machines.
* **Ultra-Low Memory Footprint:** Runs with minimal RAM overhead — around **40 MB of RAM** (measured on v0.5.1), making it well-suited for constrained hardware.
* **Hybrid Kernel Design:** Combines a monolithic core with modular subsystems and clean internal interfaces.
* **Linux Binary & ABI Compatibility:** Implements a native `x86_64` Linux-compatible system call interface, allowing standard statically linked user-space programs to run on top of the kernel.
* **NT-Inspired Kernel Object Namespace:** Manages system resources, devices, and IPC primitives through a structured kernel object hierarchy (such as `\Device\...`).
* **Drive-Oriented VFS:** Uses an explicit drive-letter/device path model (`DRIVE::/path/to/file`) with automatic current-drive resolution for relative paths.

## Building & Running

> **Note:** Do not run `Bin/kernel` directly with `qemu-system-x86_64 -kernel`. The OS requires a bootable image with the bootloader and root filesystem assembled by the build script.

### Prerequisites

* `gcc` (x86_64 target)
* `nasm`
* `make` (GNU Make)
* `python3`
* `xorriso`
* `qemu-system-x86_64` (for emulation)

### Build and Run

Use the build script in `Tools/` to compile the kernel, user-space utilities, and generate the bootable image:

```bash
python3 Tools/Build.py
```

*(On macOS or hosts without KVM, run QEMU using TCG or HVF acceleration instead of `-enable-kvm`).*

## License

This project is licensed under the **GNU General Public License v3.0** — see the [LICENSE](LICENSE) file for details.

---

*2kOS — Simple. Clean. From scratch.*
