# Mobius CPack Debian 打包配置（docs/packaging.md）。
#
# 目标：Ubuntu 22.04 amd64 的核心编译器包。安装内容由根 CMakeLists.txt 的
# install() 规则决定；这里只设置包元数据、生成器、文件名和 Debian 依赖。
#
# 项目许可证使用仓库根目录 LICENSE；DEB 包内由 CMake install 规则安装为
# /usr/share/doc/mobius/copyright，这里同步 CPack 的许可证资源。

set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")

set(CPACK_PACKAGE_NAME "mobius")
set(CPACK_PACKAGE_VENDOR "Mobius")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Mobius programming language compiler and runtime")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_DEBIAN_PACKAGE_DESCRIPTION
  "Compiler and runtime for the Mobius programming language.\nThis package contains the biu compiler, the libbiu_rt shared runtime library, and the runtime headers required by native builds.")
# 当前 git 身份（azurity <12014505+azurity@users.noreply.github.com>）；作为显式元数据保存，构建时不查询 git。
set(CPACK_PACKAGE_CONTACT "azurity <12014505+azurity@users.noreply.github.com>")

set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")

# ELF 共享库依赖由 dpkg-shlibdeps 解析；以下是非 ELF 的运行期依赖：
# - gcc + libc6-dev：biu build 运行期调用 cc 编译/链接生成的 C 启动代码；
# - libmimalloc2.0：当前环境可能从 /usr/local/lib 解析到未登记的 mimalloc，
#   显式声明以保证目标系统的标准包提供该 SONAME；
# - libllvm20：Release 链接可能不把 libLLVM 列为直接 NEEDED（仅经 libmlir-20 传递），
#   显式声明目标平台的 LLVM 20 运行时依赖。
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "gcc, libc6-dev, libmimalloc2.0, libllvm20")
