#include "colorConvert.h"
#include "log.h"
#include "jni.h"
#include <string.h>
#include <android/native_window_jni.h>
//
//
// 本文件是 JNI 桥接层：把 Java 侧（ColorHelper / GLESRender / NativeRender）的调用
// 转成 colorConvert.c 里的纯 C 像素处理函数。这里只做类型转换与数组锁定，不做运算。
//

/**
 * NV21 -> YUV420SP（NV12）的 JNI 入口。
 * 对应 Java：ColorHelper.NV21TOYUV420SP(byte[] src, byte[] dst, int ySize)
 *
 * @param srcarray 源 NV21 数据
 * @param dstarray 目标缓冲
 * @param ySize    Y 平面字节数（宽 * 高）
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_core_ColorHelper_NV21TOYUV420SP
(JNIEnv * env, jobject thiz, jbyteArray srcarray,jbyteArray dstarray,jint ySize) {
	unsigned char *src = (unsigned char *)(*env)->GetByteArrayElements(env,srcarray, 0);
	unsigned char *dst = (unsigned char*)(*env)->GetByteArrayElements(env,dstarray, 0);
	NV21TOYUV420SP(src,dst,ySize);
	// JNI_ABORT：源数组只读、目标数组用 Get 副本写入后由 JNI 负责回拷
	(*env)->ReleaseByteArrayElements(env,srcarray,src,JNI_ABORT);
	(*env)->ReleaseByteArrayElements(env,dstarray,dst,JNI_ABORT);
	return;
}

/**
 * YUV420SP -> YUV420P 的 JNI 入口。
 * 对应 Java：ColorHelper.YUV420SPTOYUV420P(byte[] src, byte[] dst, int ySize)
 *
 * @param srcarray 源 YUV420SP 数据
 * @param dstarray 目标缓冲
 * @param ySize    Y 平面字节数
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_core_ColorHelper_YUV420SPTOYUV420P
(JNIEnv * env, jobject thiz, jbyteArray srcarray,jbyteArray dstarray,jint ySize) {
	unsigned char *src = (unsigned char *)(*env)->GetByteArrayElements(env,srcarray, 0);
	unsigned char *dst = (unsigned char*)(*env)->GetByteArrayElements(env,dstarray, 0);
	YUV420SPTOYUV420P(src,dst,ySize);
	(*env)->ReleaseByteArrayElements(env,srcarray,src,JNI_ABORT);
	(*env)->ReleaseByteArrayElements(env,dstarray,dst,JNI_ABORT);
	return;
}

/**
 * NV21 -> YUV420P（I420）的 JNI 入口。
 * 对应 Java：ColorHelper.NV21TOYUV420P(byte[] src, byte[] dst, int ySize)
 *
 * @param srcarray 源 NV21 数据
 * @param dstarray 目标缓冲
 * @param ySize    Y 平面字节数
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_core_ColorHelper_NV21TOYUV420P
(JNIEnv * env, jobject thiz, jbyteArray srcarray,jbyteArray dstarray,jint ySize) {
	unsigned char *src = (unsigned char *)(*env)->GetByteArrayElements(env,srcarray, 0);
	unsigned char *dst = (unsigned char*)(*env)->GetByteArrayElements(env,dstarray, 0);
	NV21TOYUV420P(src,dst,ySize);
	(*env)->ReleaseByteArrayElements(env,srcarray,src,JNI_ABORT);
	(*env)->ReleaseByteArrayElements(env,dstarray,dst,JNI_ABORT);
	return;
}

/**
 * NV21 -> ARGB 的 JNI 入口（截图用）。
 * 对应 Java：ColorHelper.NV21TOARGB(byte[] src, int[] dst, int width, int height)
 *
 * @param srcarray 源 NV21 数据
 * @param dstarray 目标 ARGB 数组
 * @param width    宽
 * @param height   高
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_core_ColorHelper_NV21TOARGB
(JNIEnv *env, jobject thiz,jbyteArray srcarray,jintArray dstarray,jint width,jint height){
		unsigned char *src = (unsigned char *)(*env)->GetByteArrayElements(env,srcarray, 0);
		unsigned int *dst = (unsigned int*)(*env)->GetIntArrayElements(env,dstarray, 0);
		NV21TOARGB(src,dst,width,height);
		(*env)->ReleaseByteArrayElements(env,srcarray,src,JNI_ABORT);
		(*env)->ReleaseIntArrayElements(env,dstarray,dst,JNI_ABORT);
		return;
}

/**
 * NV21 旋转/镜像的 JNI 入口（软滤镜链路每帧都会调用，CPU 实现）。
 * 对应 Java：ColorHelper.NV21Transform(byte[] src, byte[] dst, int w, int h, int directionFlag)
 *
 * @param srcarray       源 NV21 数据
 * @param dstarray       目标缓冲
 * @param srcwidth       源宽
 * @param srcheight      源高
 * @param directionflag  方向标志（旋转 + 翻转）
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_core_ColorHelper_NV21Transform
(JNIEnv * env, jobject thiz, jbyteArray srcarray,jbyteArray dstarray,jint srcwidth,jint srcheight,jint directionflag) {
	unsigned char *src = (unsigned char*)(*env)->GetByteArrayElements(env,srcarray, 0);
	unsigned char *dst = (unsigned char*)(*env)->GetByteArrayElements(env,dstarray, 0);
	NV21Transform(src,dst,srcwidth,srcheight,directionflag);
	(*env)->ReleaseByteArrayElements(env,srcarray,src,JNI_ABORT);
	(*env)->ReleaseByteArrayElements(env,dstarray,dst,JNI_ABORT);
	return;
}

/**
 * NV21 拆成 Y/U/V 三个平面的 JNI 入口（GLESRender 上传纹理用）。
 * 对应 Java：GLESRender.NV21TOYUV(byte[] src, byte[] dstY, byte[] dstU, byte[] dstV, int w, int h)
 *
 * @param srcarray  源 NV21 数据
 * @param dstYarray Y 平面输出
 * @param dstUarray U 平面输出
 * @param dstVarray V 平面输出
 * @param width     宽
 * @param height    高
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_render_GLESRender_NV21TOYUV
(JNIEnv *env, jobject thiz,jbyteArray srcarray,jbyteArray dstYarray,jbyteArray dstUarray,jbyteArray dstVarray,jint width,jint height){
		unsigned char *src = (unsigned char*)(*env)->GetByteArrayElements(env,srcarray, 0);
		unsigned char *dsty = (unsigned char*)(*env)->GetByteArrayElements(env,dstYarray, 0);
		unsigned char *dstu = (unsigned char*)(*env)->GetByteArrayElements(env,dstUarray, 0);
		unsigned char *dstv = (unsigned char*)(*env)->GetByteArrayElements(env,dstVarray, 0);
		NV21TOYUV(src,dsty,dstu,dstv,width,height);
		(*env)->ReleaseByteArrayElements(env,srcarray,src,JNI_ABORT);
		(*env)->ReleaseByteArrayElements(env,dstYarray,dsty,JNI_ABORT);
		(*env)->ReleaseByteArrayElements(env,dstUarray,dstu,JNI_ABORT);
		(*env)->ReleaseByteArrayElements(env,dstVarray,dstv,JNI_ABORT);
		return;
}

/**
 * GL 读回像素的修正（上下翻转 + RGBA 转 ARGB）JNI 入口。
 * 对应 Java：ColorHelper.FIXGLPIXEL(int[] src, int[] dst, int w, int h)
 *
 * @param srcarray GL 原始像素
 * @param dstarray 修正后的 ARGB 像素
 * @param w        宽
 * @param h        高
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_core_ColorHelper_FIXGLPIXEL
(JNIEnv * env, jobject thiz, jintArray srcarray,jintArray dstarray,jint w,jint h) {
		unsigned int *src = (unsigned int *)(*env)->GetIntArrayElements(env,srcarray, 0);
		unsigned int *dst = (unsigned int *)(*env)->GetIntArrayElements(env,dstarray, 0);
		FIXGLPIXEL(src,dst,w,h);
		(*env)->ReleaseIntArrayElements(env,srcarray,src,JNI_ABORT);
		(*env)->ReleaseIntArrayElements(env,dstarray,dst,JNI_ABORT);
		return;
}

//rendering
/**
 * 预览渲染的 JNI 入口：把 NV21 直接写进 ANativeWindow（Surface）。
 * 对应 Java：NativeRender.renderingSurface(Surface, byte[] pixels, int w, int h, int size)
 *
 * <p>当 window 的 stride 与宽度一致时整块 memcpy；否则按行拷贝（stride 对齐会多出填充字节）。</p>
 *
 * @param javaSurface  目标 Surface
 * @param pixelsArray  NV21 数据
 * @param w            宽
 * @param h            高
 * @param size         数据字节数
 */
JNIEXPORT void JNICALL Java_com_fz_rtmp_render_NativeRender_renderingSurface
(JNIEnv * env, jobject thiz,jobject javaSurface,jbyteArray pixelsArray,jint w,jint h,jint size) {
	ANativeWindow* window = ANativeWindow_fromSurface(env, javaSurface);
	if(window!=NULL)
	{
		ANativeWindow_setBuffersGeometry(window,w,h,COLOR_FORMAT_NV21);
		ANativeWindow_Buffer buffer;
		if (ANativeWindow_lock(window, &buffer, NULL) == 0) {
			unsigned char *pixels = (unsigned char*)(*env)->GetByteArrayElements(env,pixelsArray, 0);
			if(buffer.width==buffer.stride){
				// 无行填充，整块拷贝最快
				memcpy(buffer.bits, pixels,  size);
			}else{
				// 有行填充：按行拷贝，高度按 1.5 倍（含 UV 平面）
				int height = h*3/2;
				int width = w;
				int i=0;
				for(;i<height;++i)
					memcpy(buffer.bits +  buffer.stride * i
						, pixels + width * i
						, width);
			}
			(*env)->ReleaseByteArrayElements(env,pixelsArray,pixels,JNI_ABORT);
			// 解锁并提交显示
			ANativeWindow_unlockAndPost(window);
		}
		ANativeWindow_release(window);
	}
	return;
}
