#ifndef __COLORCONVERT_H__
#define __COLORCONVERT_H__

/* ANativeWindow 使用的 NV21 格式常量，与 Android 内部 HAL_PIXEL_FORMAT_YCbCr_420_SP 对齐 */
#define COLOR_FORMAT_NV21 17

/* 方向标志：低 2 位是翻转，高 4 位是旋转，必须与 Java 侧 RESCoreParameters.FLAG_DIRECTION_* 一致 */
#define FLAG_DIRECTION_FLIP_HORIZONTAL	0x01
#define FLAG_DIRECTION_FLIP_VERTICAL	0x02
#define FLAG_DIRECTION_ROATATION_0 		0x10
#define FLAG_DIRECTION_ROATATION_90		0x20
#define FLAG_DIRECTION_ROATATION_180	0x40
#define FLAG_DIRECTION_ROATATION_270	0x80

/* NV21 -> YUV420SP（UV 交错但交换顺序，即 NV12） */
void NV21TOYUV420SP(const unsigned char *src,const unsigned char *dst,int ySize);
/* YUV420SP -> YUV420P（UV 拆成独立平面） */
void YUV420SPTOYUV420P(const unsigned char *src,const unsigned char *dst,int ySize);
/* NV21 -> YUV420P（I420） */
void NV21TOYUV420P(const unsigned char *src,const unsigned char *dst,int ySize);
/* NV21 -> ARGB8888，用于截图 */
void NV21TOARGB(const unsigned char *src,const unsigned int *dst,int width,int height);
/* NV21 旋转/镜像（含 UV 平面），按 directionFlag 组合旋转与翻转 */
void NV21Transform(const unsigned char *src,const unsigned char *dst,int dstWidth,int dstHeight,int directionFlag);
/* NV21 拆成 Y/U/V 三平面，供 GLES 渲染上传三张亮度纹理 */
void NV21TOYUV(const unsigned char *src,const unsigned char *dstY,const unsigned char *dstU,const unsigned char *dstV,int width,int height);
/* 修正 glReadPixels 结果：行序上下翻转 + RGBA 转 ARGB */
void FIXGLPIXEL(const unsigned int *src,unsigned int *dst,int width,int height);
#endif
