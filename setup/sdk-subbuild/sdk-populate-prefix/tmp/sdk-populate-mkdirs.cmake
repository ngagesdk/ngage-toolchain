# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION 3.5)

file(MAKE_DIRECTORY
  "C:/Development/Projects/ng-toolchain/setup/../sdk/sdk"
  "C:/Development/Projects/ng-toolchain/setup/sdk-build"
  "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix"
  "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix/tmp"
  "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix/src/sdk-populate-stamp"
  "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix/src"
  "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix/src/sdk-populate-stamp"
)

set(configSubDirs Debug;Release;MinSizeRel;RelWithDebInfo)
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix/src/sdk-populate-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "C:/Development/Projects/ng-toolchain/setup/sdk-subbuild/sdk-populate-prefix/src/sdk-populate-stamp${cfgdir}") # cfgdir has leading slash
endif()
