# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION 3.5)

# If CMAKE_DISABLE_SOURCE_CHANGES is set to true and the source directory is an
# existing directory in our source tree, calling file(MAKE_DIRECTORY) on it
# would cause a fatal error, even though it would be a no-op.
if(NOT EXISTS "D:/Espressif/frameworks/esp-idf-v5.2.5/components/bootloader/subproject")
  file(MAKE_DIRECTORY "D:/Espressif/frameworks/esp-idf-v5.2.5/components/bootloader/subproject")
endif()
file(MAKE_DIRECTORY
  "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader"
  "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix"
  "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix/tmp"
  "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix/src/bootloader-stamp"
  "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix/src"
  "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix/src/bootloader-stamp"
)

set(configSubDirs )
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix/src/bootloader-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "E:/other/pyproject/WIFI-SCI-Indoor-Positioning-localdevice/esp-csi/examples/get-started/csi_recv_router_local/build/bootloader-prefix/src/bootloader-stamp${cfgdir}") # cfgdir has leading slash
endif()
