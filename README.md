# t70pro-vulkan

Vulkan for X11 as well as Wayland programs on the Teclast T70 Pro's Ubuntu
Touch port, as a Debian package (`debian/`), built by the port's
`host/build-debs.sh`.

- `Vulkan-Loader`, `Vulkan-Headers`: Khronos, vulkan-sdk-1.4.341.0 (the loader
  version of the rootfs's Ubuntu 26.04). The package diverts
  libvulkan1-hybris's `libvulkan.so.1` to this loader.
- `mesa`: the Termux Vulkan wrapper (Mesa's "wrapper" driver,
  Pipetto-crypto/mesa v0.0.2), which turns Android's `libvulkan.so` into an
  ordinary ICD with Mesa's X11 and Wayland WSI and emulates the BCn textures
  the Mali driver lacks.
- `hybris/`: `port-wrapper.py` ports it to glibc, loading Android's
  `libvulkan.so` through libhybris (`wrapper_hybris.c`) instead of bionic's
  dlopen, and presents through the CPU path (MIT-SHM pixmaps through Present)
  since Lomiri's Xwayland has no DRI3.

The ICD is `/usr/share/vulkan/icd.d/t70_mali_wrapper.aarch64.json`.

`tests/lavapipe-harness.sh` tests the built ICD offline, in an Ubuntu 26.04
arm64 chroot, with Mesa's lavapipe standing in for the Android driver: Mesa's
GLX inferring Zink on it with no DRI3, its Wayland and X11 swapchains, and
that none of Mesa's private WSI structures reach the driver.
