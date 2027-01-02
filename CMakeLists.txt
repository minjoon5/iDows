# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)
project(idows LANGUAGES CXX ASM)

# x86-64 Linux (WSL2) only, after scripts/build-dynarmic.sh: scripts/build.sh does both.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti
                    -fno-stack-protector -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
                    -march=x86-64-v3 -fno-omit-frame-pointer)

add_executable(ikernel
  kernel/main.cpp
  kernel/log.cpp
  kernel/darwin.cpp
  kernel/diskimage.cpp
  kernel/cred.cpp
  kernel/vm.cpp
  kernel/loader.cpp
  kernel/commpage.cpp
  kernel/counter.cpp
  kernel/path.cpp
  kernel/device_id.cpp
  kernel/rlimit.cpp
  kernel/identity.cpp
  kernel/signals.cpp
  kernel/cpu.cpp
  kernel/simd.cpp
  kernel/routines.cpp
  kernel/entry.S
  kernel/trap.cpp
  kernel/bsd.cpp
  kernel/bsd_aio.cpp
  kernel/bsd_lock.cpp
  kernel/bsd_fd.cpp
  kernel/bsd_sysctl.cpp
  kernel/bsd_proc.cpp
  kernel/bsd_fs.cpp
  kernel/sysv_sem.cpp
  kernel/sysv_shm.cpp
  kernel/bsd_net.cpp
  kernel/bsd_if.cpp
  kernel/bsd_misc.cpp
  kernel/fileport.cpp
  kernel/fsevents.cpp
  kernel/codesign.cpp
  kernel/mach.cpp
  kernel/mig.cpp
  kernel/ipc.cpp
  kernel/kcdata.cpp
  kernel/iosurface.cpp
  kernel/scaler.cpp
  kernel/gpu.cpp
  kernel/shm.cpp
  kernel/sandbox.cpp
  kernel/sem.cpp
  kernel/proc.cpp
  kernel/memobj.cpp
  kernel/iokit.cpp
  kernel/battery.cpp
  kernel/cellular.cpp
  kernel/bluetooth.cpp
  kernel/bluetooth_audio.cpp
  kernel/sensors.cpp
  kernel/torch.cpp
  kernel/wifi.cpp
  kernel/hostlink.cpp
  kernel/threads.cpp
  kernel/kevent.cpp
)
set(DYNARMIC ${CMAKE_SOURCE_DIR}/build/dynarmic)
target_include_directories(ikernel PRIVATE kernel)
target_include_directories(ikernel SYSTEM PRIVATE ${DYNARMIC}/src/src)
target_link_libraries(ikernel PRIVATE ${DYNARMIC}/libjit.a)
target_link_options(ikernel PRIVATE -static)
