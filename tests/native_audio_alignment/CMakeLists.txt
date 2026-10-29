cmake_minimum_required(VERSION 3.22)
project(NativeAudioAlignmentRegression LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(GSTREAMER_ROOT "$ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64}" CACHE PATH "SDK under test")
if(NOT EXISTS "${GSTREAMER_ROOT}/include/gstreamer-1.0/gst/audio/gstaudiobasesink.h")
  message(FATAL_ERROR "Set GSTREAMER_ROOT to the matching Windows MSVC GStreamer SDK")
endif()
add_executable(NativeAudioAlignmentRegression native_alignment.cpp)
target_include_directories(NativeAudioAlignmentRegression PRIVATE
  ${GSTREAMER_ROOT}/include/gstreamer-1.0
  ${GSTREAMER_ROOT}/include/glib-2.0
  ${GSTREAMER_ROOT}/lib/glib-2.0/include)
target_link_directories(NativeAudioAlignmentRegression PRIVATE ${GSTREAMER_ROOT}/lib)
target_link_libraries(NativeAudioAlignmentRegression PRIVATE
  gstaudio-1.0 gstbase-1.0 gstreamer-1.0 gobject-2.0 glib-2.0)
enable_testing()
add_test(NAME NativeAudioAlignmentRegression COMMAND NativeAudioAlignmentRegression)
set_tests_properties(NativeAudioAlignmentRegression PROPERTIES TIMEOUT 10
  ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${GSTREAMER_ROOT}/bin")
