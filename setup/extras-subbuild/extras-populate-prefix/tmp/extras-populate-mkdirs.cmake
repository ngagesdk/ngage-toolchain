# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION 3.5)

file(MAKE_DIRECTORY
  "C:/Development/Projects/ng-toolchain/setup/../sdk/extras"
  "C:/Development/Projects/ng-toolchain/setup/extras-build"
  "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix"
  "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix/tmp"
  "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix/src/extras-populate-stamp"
  "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix/src"
  "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix/src/extras-populate-stamp"
)

set(configSubDirs Debug;Release;MinSizeRel;RelWithDebInfo)
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix/src/extras-populate-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "C:/Development/Projects/ng-toolchain/setup/extras-subbuild/extras-populate-prefix/src/extras-populate-stamp${cfgdir}") # cfgdir has leading slash
endif()
