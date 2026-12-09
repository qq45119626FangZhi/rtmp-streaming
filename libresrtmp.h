/*
 * libresrtmp.h —— RTMP 推流 / 拉流 JNI 接口声明
 *
 * 说明：本文件最早由 javah 生成，之后已手工维护（新增 reconnect / setChunkSize /
 * isConnected / getIpAddr 等接口），对应的 Java 类为 com.fz.rtmp.rtmp.RtmpClient。
 *
 * 约定：句柄（jlong）即 native 侧 ResRtmpHandle 指针，由 open 创建、close 释放，
 * 调用方需保证「先 open 后使用、使用完 close」，避免野指针。
 */
#include <android/log.h>
#include <jni.h>
#include <stddef.h>
#include <stdint.h>
#include "log.h"
/* Header for class com_fz_rtmp_rtmp_RtmpClient */

#ifndef _Included_com_fz_rtmp_rtmp_RtmpClient
#define _Included_com_fz_rtmp_rtmp_RtmpClient
#ifdef __cplusplus
extern "C" {
#endif

/* 建立 RTMP 连接，返回会话句柄（0 表示失败） */
JNIEXPORT jlong JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_open
        (JNIEnv *env, jobject thiz, jstring url_, jboolean isPublishMode);

/* 读取一段 FLV 数据（拉流用），返回实际读取字节数 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_read
        (JNIEnv *env, jobject thiz, jlong rtmp, jbyteArray data_, jint offset, jint size);

/* 写入一个 FLV tag，返回值 0 成功 / 9 需重连 / 其它为错误码 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_write
        (JNIEnv *env, jobject thiz, jlong rtmp, jbyteArray data, jint size, jint type, jint ts);

/* 关闭连接并释放句柄 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_close
        (JNIEnv *env, jobject thiz, jlong rtmp);

/* 断线重连（native 侧用常驻 URL 重建连接） */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_reconnect
        (JNIEnv *env, jobject thiz, jlong rtmp);

/* 设置输出 chunk 大小（64 ~ 65536） */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_setChunkSize
        (JNIEnv *env, jobject thiz, jlong rtmp, jint chunkSize);

/* 查询连接状态 */
JNIEXPORT jboolean JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_isConnected
        (JNIEnv *env, jobject thiz, jlong rtmp);

/* 取服务器 IP */
JNIEXPORT jstring JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_getIpAddr
        (JNIEnv *env, jobject thiz, jlong rtmp);

#ifdef __cplusplus
}
#endif
#endif
