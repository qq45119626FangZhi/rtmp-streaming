# ============================================================
# lib_rtmp native 构建入口（扁平结构：源码直接放在 cpp 下，
# 唯一子目录 librtmp 为第三方上游代码）
# Gradle 通过 externalNativeBuild 指向本文件，NDK 自动传入
# CMAKE_TOOLCHAIN_FILE / ANDROID_ABI 等参数。
# ============================================================
cmake_minimum_required(VERSION 3.22.1)

project(lib_rtmp C)

# 统一使用 C11，Android NDK r28 默认 clang 编译器
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# ------------------------------------------------------------
# libresrtmp.so：librtmp 协议栈 + 本项目 JNI 推流/拉流封装
# Java 侧：com.fz.rtmp.rtmp.RtmpClient
# ------------------------------------------------------------
add_library(resrtmp SHARED
        libresrtmp.c          # JNI 层：句柄、写包、重连、统计
        librtmp/amf.c         # AMF0/AMF3 编解码（连接协商命令消息）
        librtmp/log.c         # librtmp 日志
        librtmp/parseurl.c    # RTMP URL 解析
        librtmp/rtmp.c        # RTMP 协议核心：握手、chunk 收发
)

# hashswf.c 未参与编译：它只在 CRYPTO 宏下被 rtmp.c 调用，
# 本工程定义 NO_CRYPTO，该文件属于死代码。

# 头文件搜索路径：cpp 根目录（log.h / libresrtmp.h）与 librtmp 目录（rtmp.h 等）
target_include_directories(resrtmp PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/librtmp
)

# NO_CRYPTO：不启用 RTMPE / SWF 校验，减小体积、避免引入 OpenSSL
# __FLOAT_WORD_ORDER：Android 各 ABI 均为小端，显式声明避免 librtmp bytes.h 的 #warning
target_compile_definitions(resrtmp PRIVATE
        NO_CRYPTO
        __FLOAT_WORD_ORDER=__LITTLE_ENDIAN
)

# -fcommon：librtmp 2.3 在 rtmp.h 中以暂定定义方式声明 int sockerr;
#           NDK 新版 clang 默认 -fno-common，会触发 multiple definition
# -ffunction-sections / -fdata-sections 配合 --gc-sections 裁剪未引用代码
target_compile_options(resrtmp PRIVATE
        -fcommon
        -O2
        -ffunction-sections
        -fdata-sections
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-deprecated-declarations
)

# 链接：log（__android_log_print）、--gc-sections（去除死代码）
target_link_libraries(resrtmp PRIVATE
        log
        -Wl,--gc-sections
)

# ------------------------------------------------------------
# Java 侧：com.fz.rtmp.core.ColorHelper、render.NativeRender、render.GLESRender
# ------------------------------------------------------------
add_library(restreaming SHARED
        restreaming.c    # JNI 入口：颜色转换、旋转、NativeWindow 渲染
        colorConvert.c   # 纯 C：NV21 与 YUV/ARGB 互转、旋转翻转
)

target_include_directories(restreaming PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
)

# colorConvert.c 为上游代码，存在大量 const 限定符丢弃（行为正确），单独屏蔽这几类告警
set_source_files_properties(colorConvert.c PROPERTIES
        COMPILE_OPTIONS "-Wno-incompatible-pointer-types-discards-qualifiers;-Wno-incompatible-pointer-types"
)

target_compile_options(restreaming PRIVATE
        -O2
        -ffunction-sections
        -fdata-sections
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-pointer-sign
)

# 链接：log（日志）、jnigraphics（AndroidBitmap 读写）、android（ANativeWindow）
target_link_libraries(restreaming PRIVATE
        log
        jnigraphics
        android
        -Wl,--gc-sections
)
