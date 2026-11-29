#!/bin/bash
# Offline test of the wrapper ICD without the tablet: the ICD as built (its
# WSI, the port's changes, the memory and sync paths), with Mesa's lavapipe
# standing in for the Android driver behind it (fake_android_vulkan.c, which
# reports an integrated GPU as the Mali driver does) and glibc's dlopen in
# place of libhybris's (hybris_shim.c). Run as root in an Ubuntu 26.04 arm64
# chroot, not on the tablet:
#
#   tests/lavapipe-harness.sh <libvulkan_wrapper.so> [t70-vk-probe]
#
# t70-vk-probe is the swapchain probe of the port repository's
# tests/gpu-probe. Checks: the device the ICD reports; Mesa's GLX on an X
# server without DRI3 (like Lomiri's Xwayland -shm) inferring Zink on it with
# LIBGL_KOPPER_DRI2=1, and presenting; the probe's Wayland and X11
# swapchains; and that no Mesa-private WSI structure reaches the driver.
# lavapipe renders on the CPU, so frame rates here say nothing about the GPU.
set -euo pipefail
[ $# -ge 1 ] || { sed -n '2,16p' "$0"; exit 1; }
icd_lib=$(realpath "$1") probe=${2:+$(realpath "$2")}
here=$(cd "$(dirname "$0")" && pwd)
apt-get install -y -q --no-install-recommends gcc libc6-dev libvulkan-dev mesa-vulkan-drivers \
    libgl1-mesa-dri mesa-utils vulkan-tools xvfb weston > /dev/null

t=$(mktemp -d)
cleanup() { kill "${pids[@]}" 2>/dev/null || true; rm -rf "$t"; }
pids=()
trap cleanup EXIT
mkdir -p "$t/hybris" "$t/run"
chmod 700 "$t/run"
gcc -O2 -shared -fPIC -Wl,-soname,libhybris-common.so.1 -o "$t/hybris/libhybris-common.so.1" "$here/hybris_shim.c"
# -Bsymbolic: the pointers it hands out must be its own, not the Khronos
# loader's functions of the same names.
gcc -O2 -shared -fPIC -Wall -Wl,-Bsymbolic -o "$t/libvulkan.so" "$here/fake_android_vulkan.c"
printf '{"file_format_version":"1.0.0","ICD":{"library_path":"%s","api_version":"1.3.303"}}\n' \
    "$icd_lib" > "$t/icd.json"

export XDG_RUNTIME_DIR=$t/run MESA_SHADER_CACHE_DISABLE=true
# libhybris may be installed in the chroot; there is no Android behind it.
export __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json
export VK_DRIVER_FILES=$t/icd.json LD_LIBRARY_PATH=$t/hybris WRAPPER_VULKAN_PATH=$t/libvulkan.so \
    FAKE_ANDROID_ICD=/usr/lib/aarch64-linux-gnu/libvulkan_lvp.so FAKE_ANDROID_REPORT=1
Xvfb :57 -screen 0 1280x800x24 -nolisten tcp > "$t/xvfb.log" 2>&1 & pids+=($!)
weston --backend=headless --socket=wl-harness --idle-time=0 > "$t/weston.log" 2>&1 & pids+=($!)
sleep 3
export DISPLAY=:57 WAYLAND_DISPLAY=wl-harness
fail=0

echo "== device"
env -u DISPLAY -u WAYLAND_DISPLAY vulkaninfo --summary 2>&1 |
    grep -E "deviceName|deviceType|apiVersion|driverName|Mesa-private" || fail=1

echo "== GLX without DRI3: as is, then LIBGL_KOPPER_DRI2=1"
glxinfo -B 2>&1 | grep -E "OpenGL renderer"
out=$(LIBGL_KOPPER_DRI2=1 glxinfo -B 2>&1)
echo "$out" | grep -E "OpenGL renderer|Mesa-private"
echo "$out" | grep -q "OpenGL renderer string: zink" || { echo "FAIL: Zink not inferred"; fail=1; }
out=$(LIBGL_KOPPER_DRI2=1 timeout 7 glxgears 2>&1 || true)
echo "$out" | grep -E "frames|rror" | head -2
echo "$out" | grep -q frames || { echo "FAIL: glxgears presented nothing"; fail=1; }

if [ -n "$probe" ]; then
    echo "== swapchains (t70-vk-probe)"
    out=$(timeout 60 "$probe" 2>&1 || true)
    echo "$out" | grep -E "^  (OK|FAIL|SKIP)|RESULT|Mesa-private"
    echo "$out" | grep -q "RESULT: ok" || fail=1
    echo "$out" | grep -q "Mesa-private structures received: 0" || { echo "FAIL: Mesa-private structures reach the driver"; fail=1; }
fi
echo "== $([ $fail = 0 ] && echo PASS || echo FAIL)"
exit $fail
