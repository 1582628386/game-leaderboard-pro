cmake_minimum_required(VERSION 3.16)

# 项目名。
project(game_leaderboard_pro LANGUAGES CXX)

# RPC 框架使用 C++17。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ----------------------------------------------------------------------------
# 外部依赖路径（都可以用 -D 覆盖）
# ----------------------------------------------------------------------------
# muduo 源码目录。
set(MUDUO_CORE_DIR "$ENV{HOME}/muduo-core" CACHE PATH "muduo-core 源码目录")
# RPC 框架源码目录。
set(RPC_TUTORIAL_DIR "$ENV{HOME}/rpc-tutorial" CACHE PATH "rpc-tutorial 源码目录")
# 本项目下载的第三方二进制依赖目录。
set(DEPS_DIR "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "依赖目录")
# MariaDB 二进制包目录。
set(MARIADB_DIR "${DEPS_DIR}/mariadb-11.4.14-linux-systemd-x86_64" CACHE PATH "MariaDB 目录")

# ----------------------------------------------------------------------------
# 查找系统依赖
# ----------------------------------------------------------------------------
# protobuf。
find_package(Protobuf REQUIRED)
# JSON 库。
find_package(nlohmann_json CONFIG REQUIRED)
# 日志库。
find_package(spdlog CONFIG REQUIRED)
# 压缩库。
find_package(zstd CONFIG REQUIRED)
# 线程库。
find_package(Threads REQUIRED)

# ZooKeeper C 客户端头文件。
find_path(ZOOKEEPER_INCLUDE_DIR zookeeper/zookeeper.h)
# ZooKeeper 库文件。
find_library(ZOOKEEPER_LIBRARY NAMES zookeeper_mt zookeeper)
# 找不到就直接报错。
if(NOT ZOOKEEPER_INCLUDE_DIR OR NOT ZOOKEEPER_LIBRARY)
  message(FATAL_ERROR "未找到 ZooKeeper C 客户端")
endif()
# 包装成 imported target。
add_library(zookeeper::zookeeper UNKNOWN IMPORTED)
# 指定库文件和头文件目录。
set_target_properties(zookeeper::zookeeper PROPERTIES
  IMPORTED_LOCATION "${ZOOKEEPER_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${ZOOKEEPER_INCLUDE_DIR}")

# hiredis 头文件（来自项目 .deps/local）。
find_path(HIREDIS_INCLUDE_DIR hiredis/hiredis.h PATHS "${DEPS_DIR}/local/include" NO_DEFAULT_PATH)
# hiredis 库文件。
find_library(HIREDIS_LIBRARY NAMES hiredis PATHS "${DEPS_DIR}/local/lib" NO_DEFAULT_PATH)
# 找不到就提示先执行依赖脚本。
if(NOT HIREDIS_INCLUDE_DIR OR NOT HIREDIS_LIBRARY)
  message(FATAL_ERROR "未找到 hiredis，请先执行 scripts/setup_deps.sh")
endif()

# MariaDB 客户端头文件（来自二进制包）。
find_path(MARIADB_INCLUDE_DIR mysql/mysql.h PATHS "${MARIADB_DIR}/include" NO_DEFAULT_PATH)
# MariaDB 库文件。
find_library(MARIADB_LIBRARY NAMES mariadb PATHS "${MARIADB_DIR}/lib" NO_DEFAULT_PATH)
# 找不到就报错。
if(NOT MARIADB_INCLUDE_DIR OR NOT MARIADB_LIBRARY)
  message(FATAL_ERROR "未找到 MariaDB Connector/C，请先执行 scripts/setup_deps.sh")
endif()

# ----------------------------------------------------------------------------
# RPC 框架公共源码（与 rpc-tutorial 的 CMakeLists 保持一致）
# ----------------------------------------------------------------------------
# RPC 框架源码目录。
set(RPC_SOURCE_DIR "${RPC_TUTORIAL_DIR}/rpc_src")
# 收集框架公共实现文件。
file(GLOB_RECURSE RPC_COMMON_SOURCES
  "${RPC_SOURCE_DIR}/compress_data/*.cpp"
  "${RPC_SOURCE_DIR}/conn_balancer/*.cpp"
  "${RPC_SOURCE_DIR}/encrypt/*.cpp"
  "${RPC_SOURCE_DIR}/load_config/*.cpp"
  "${RPC_SOURCE_DIR}/network/*.cpp"
  "${RPC_SOURCE_DIR}/protocol/*.cpp"
  "${RPC_SOURCE_DIR}/registry/*.cpp"
  "${RPC_SOURCE_DIR}/service/*.cpp"
  "${RPC_SOURCE_DIR}/thread_pool/*.cpp"
  "${RPC_SOURCE_DIR}/serializer/*.cpp"
  "${RPC_TUTORIAL_DIR}/utils/*.cpp"
  "${RPC_TUTORIAL_DIR}/protos/*.cc"
)
# 排除测试、演示和 main 文件。
list(FILTER RPC_COMMON_SOURCES EXCLUDE REGEX ".*test.*\\.cpp$")
list(FILTER RPC_COMMON_SOURCES EXCLUDE REGEX ".*demo.*\\.cpp$")
list(FILTER RPC_COMMON_SOURCES EXCLUDE REGEX ".*main\\.cpp$")

# 框架头文件搜索路径。
set(RPC_INCLUDE_DIRS
  "${RPC_TUTORIAL_DIR}"
  "${RPC_SOURCE_DIR}"
  "${RPC_SOURCE_DIR}/compress_data"
  "${RPC_SOURCE_DIR}/conn_balancer"
  "${RPC_SOURCE_DIR}/core"
  "${RPC_SOURCE_DIR}/encrypt"
  "${RPC_SOURCE_DIR}/load_config"
  "${RPC_SOURCE_DIR}/network"
  "${RPC_SOURCE_DIR}/protocol"
  "${RPC_SOURCE_DIR}/registry"
  "${RPC_SOURCE_DIR}/serializer"
  "${RPC_SOURCE_DIR}/service"
  "${RPC_SOURCE_DIR}/thread_pool"
  "${RPC_TUTORIAL_DIR}/utils"
  "${RPC_TUTORIAL_DIR}/protos"
)

# 把框架公共源码编译成静态库。
add_library(cookrpc_common STATIC ${RPC_COMMON_SOURCES})
# 暴露框架头文件路径。
target_include_directories(cookrpc_common PUBLIC
  ${RPC_INCLUDE_DIRS}
  ${Protobuf_INCLUDE_DIRS}
)
# 定义框架需要的宏。
target_compile_definitions(cookrpc_common PUBLIC THREADED ZK_DEPRECATED=1)
# 关闭一些来自老代码的警告。
target_compile_options(cookrpc_common PRIVATE -Wno-deprecated-declarations -Wno-unused-parameter)

# zstd 目标名在不同发行版里可能不同，这里做兼容。
if(TARGET zstd::libzstd_shared)
  set(ZSTD_TARGET zstd::libzstd_shared)
elseif(TARGET zstd::libzstd_static)
  set(ZSTD_TARGET zstd::libzstd_static)
else()
  # 退回到手工查找。
  find_library(ZSTD_LIBRARY NAMES zstd REQUIRED)
  set(ZSTD_TARGET ${ZSTD_LIBRARY})
endif()

# 链接框架公共依赖。
target_link_libraries(cookrpc_common PUBLIC
  protobuf::libprotobuf
  nlohmann_json::nlohmann_json
  spdlog::spdlog
  zookeeper::zookeeper
  Threads::Threads
  ${ZSTD_TARGET}
)

# ----------------------------------------------------------------------------
# muduo 静态库（只给网关使用）
# ----------------------------------------------------------------------------
# 收集 muduo 源码。
file(GLOB MUDUO_SOURCES "${MUDUO_CORE_DIR}/src/*.cc")
# 编译成静态库。
add_library(muduo_core STATIC ${MUDUO_SOURCES})
# 暴露 muduo 头文件。
target_include_directories(muduo_core PUBLIC "${MUDUO_CORE_DIR}/include")
# 链接线程库。
target_link_libraries(muduo_core PUBLIC Threads::Threads)
# muduo 和 RPC 框架里各有一个全局 Logger 类，这里把 muduo 的类改名，
# 避免同一个可执行文件里出现两个同名类导致 ODR 冲突。
target_compile_definitions(muduo_core PRIVATE Logger=MuduoLogger)

# ----------------------------------------------------------------------------
# 公共目标配置函数
# ----------------------------------------------------------------------------
function(configure_target target)
  # 项目自己的头文件路径 + 框架头文件 + 数据库客户端头文件。
  target_include_directories(${target} PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    ${RPC_INCLUDE_DIRS}
    "${HIREDIS_INCLUDE_DIR}"
    "${MARIADB_INCLUDE_DIR}"
  )
  # 链接框架、hiredis、MariaDB 和线程库（用完整路径，避免找不到 -lhiredis / -lmariadb）。
  target_link_libraries(${target} PRIVATE
    cookrpc_common
    ${HIREDIS_LIBRARY}
    ${MARIADB_LIBRARY}
    Threads::Threads
  )
  # 关闭老代码警告。
  target_compile_options(${target} PRIVATE -Wno-deprecated-declarations -Wno-unused-parameter)
  # 让可执行文件直接找到 .deps 里的动态库。
  set_target_properties(${target} PROPERTIES
    BUILD_RPATH "${DEPS_DIR}/local/lib;${MARIADB_DIR}/lib"
  )
endfunction()

# ----------------------------------------------------------------------------
# 网关可执行文件
# ----------------------------------------------------------------------------
add_executable(game_gateway
  src/gateway/gateway_main.cpp
  "${RPC_SOURCE_DIR}/core/rpc_client.cpp"
)
# 配置公共选项。
configure_target(game_gateway)
# 额外链接 muduo。
target_link_libraries(game_gateway PRIVATE muduo_core)
# 输出到 build/bin。
set_target_properties(game_gateway PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# ----------------------------------------------------------------------------
# 登录服
# ----------------------------------------------------------------------------
add_executable(login_server
  src/login/login_main.cpp
  src/login/login_service.cpp
  src/common/redis_pool.cpp
  src/common/mysql_pool.cpp
  src/common/rpc_server_runner.cpp
)
# 配置公共选项。
configure_target(login_server)
# 输出到 build/bin。
set_target_properties(login_server PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# ----------------------------------------------------------------------------
# 排行榜服
# ----------------------------------------------------------------------------
add_executable(rank_server
  src/rank/rank_main.cpp
  src/rank/rank_service.cpp
  src/common/redis_pool.cpp
  src/common/mysql_pool.cpp
  src/common/rpc_server_runner.cpp
)
# 配置公共选项。
configure_target(rank_server)
# 输出到 build/bin。
set_target_properties(rank_server PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# ----------------------------------------------------------------------------
# 战斗服
# ----------------------------------------------------------------------------
add_executable(battle_server
  src/battle/battle_main.cpp
  src/battle/battle_service.cpp
  src/battle/battle_sim.cpp
  src/common/mysql_pool.cpp
  src/common/rpc_server_runner.cpp
)
# 配置公共选项。
configure_target(battle_server)
# 输出到 build/bin。
set_target_properties(battle_server PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
