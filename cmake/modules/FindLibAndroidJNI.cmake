# FindLibAndroidJNI
# -------
# Finds the LibAndroidJNI library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::LibAndroidJNI   - The LibAndroidJNI library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  include(cmake/scripts/common/ModuleHelpers.cmake)

  set(${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC libandroidjni)

  SETUP_BUILD_VARS()

  set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_TYPE Release)

  # We still need to supply SOMETHING to CMAKE_ARGS to initiate a cmake BUILD_DEP_TARGET
  # Setting cmake_build_type twice wont cause issues
  set(CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release)

  # Patch libandroidjni: add 'virtual' to all CJNI destructors (CJNIBase has a
  # virtual destructor, but ~80 derived classes omit 'virtual') and change
  # template class inline destructors from '{}' to '= default'. Inline virtual
  # destructors in template classes generate broken LLVM bitcode aliases during
  # full LTO linking, causing ld.lld to abort with "Alias must point to a
  # definition". The patch also strips -flto=full from all CMake flag
  # variables so libandroidjni compiles as regular ELF objects while keeping
  # LTO for Kodi core.
  find_package(Patch MODULE REQUIRED)
  set(PATCH_COMMAND ${PATCH_EXECUTABLE} -p1
    -i ${CMAKE_SOURCE_DIR}/tools/depends/target/libandroidjni/001-virtual-destructor.patch)

  BUILD_DEP_TARGET()

  SETUP_BUILD_TARGET()

  add_dependencies(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ${${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_BUILD_NAME})

  set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                                                                   FOLDER "External Projects")
endif()
