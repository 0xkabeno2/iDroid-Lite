cmake_minimum_required(VERSION 3.22)
project(idroid LANGUAGES CXX ASM)

# Android arm64 only: configure with the NDK toolchain (scripts/build.sh).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti
                    -fno-stack-protector -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)

# iDroid-Lite: every phone setup accepts has LSE atomics and RCpc (Setup.CPU_FEATURES), so
# the kernel's locks and atomics are inline instructions rather than calls to the
# outline-atomics helpers, and the whole kernel is optimized as one (ThinLTO).
add_compile_options(-march=armv8.2-a+rcpc -mno-outline-atomics)
include(CheckIPOSupported)
check_ipo_supported(RESULT IKERNEL_IPO OUTPUT IKERNEL_IPO_WHY LANGUAGES CXX)
if(IKERNEL_IPO)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
else()
  message(WARNING "no LTO: ${IKERNEL_IPO_WHY}")
endif()

add_executable(ikernel
  kernel/main.cpp
  kernel/log.cpp
  kernel/darwin.cpp
  kernel/vm.cpp
  kernel/loader.cpp
  kernel/commpage.cpp
  kernel/path.cpp
  kernel/signals.cpp
  kernel/entry.S
  kernel/trap.cpp
  kernel/bsd.cpp
  kernel/bsd_sysctl.cpp
  kernel/bsd_proc.cpp
  kernel/bsd_fs.cpp
  kernel/bsd_misc.cpp
  kernel/codesign.cpp
  kernel/mach.cpp
  kernel/mig.cpp
  kernel/ipc.cpp
  kernel/iosurface.cpp
  kernel/gpu.cpp
  kernel/shm.cpp
  kernel/proc.cpp
  kernel/memobj.cpp
  kernel/iokit.cpp
  kernel/hostlink.cpp
  kernel/threads.cpp
  kernel/kevent.cpp
  kernel/lite.cpp
)
target_include_directories(ikernel PRIVATE kernel)
target_link_options(ikernel PRIVATE -static)
