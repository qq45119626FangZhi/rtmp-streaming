/*
 * log.h —— native 层统一日志封装（libresrtmp 与 librestreaming 共用）
 *
 * Android 下走 logcat，其它平台（PC 上单独调试算法）退化为 printf。
 * ENABLE_LOG 置 0 可在编译期整体消除日志，推流热路径可避免格式化开销。
 */
#ifndef __LEUDLOG_H__
#define __LEUDLOG_H__

/* 日志总开关：1 打开，0 关闭 */
#define ENABLE_LOG 1

#ifdef __ANDROID__

#include <android/log.h>
/* logcat 标签，两个 so 共用同一标签便于过滤 */
#define LOG_TAG "RESRTMP"

#ifdef ENABLE_LOG
/* 调试日志宏，用法同 printf */
#define LOGD(...) __android_log_print(ANDROID_LOG_DEBUG,LOG_TAG,__VA_ARGS__)
#else
#define LOGD(...)
#endif

#else
#include <stdio.h>

#ifdef ENABLE_LOG
/* 非 Android 平台退化为标准输出 */
#define LOGD(...) printf(__VA_ARGS__)
#else
#define LOGD(...)
#endif

#endif

#endif
