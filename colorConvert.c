#include "colorConvert.h"
#include <string.h>
#include "log.h"

/*
 * 本文件是纯 C 的像素格式转换 / 旋转实现，不依赖 JNI，便于单独测试。
 * 所有函数都是逐字节操作，按行/按块 memcpy 与指针步进结合，尽量避免除法与取模。
 * 内存布局统一按 YUV420：Y 平面 ySize 字节，UV 平面 ySize/2 字节。
 */

/**
 * NV21 -> YUV420SP（NV12）：UV 交错顺序由 VU 改为 UV。
 *
 * @param src   NV21：Y 平面 + VU 交错
 * @param dst   目标：Y 平面 + UV 交错
 * @param ySize Y 平面字节数（宽 * 高）
 */
void NV21TOYUV420SP(const unsigned char *src,const unsigned char *dst,int ySize)
{
	memcpy(dst,src,ySize);
	int uvSize = ySize>>1;
	int uSize = uvSize>>1;
	// 先把 VU 区整体平移一位（相当于把后面的字节前移），再回填每对的首字节 U
	memcpy(dst+ySize,src+ySize+1,uvSize-1);
	unsigned char *nvcur = src+ySize;
	unsigned char *yuvcur = dst+ySize+1;
	int i=0;
	while(i<uSize)
	{
		(*yuvcur)=(*nvcur);
		yuvcur+=2;
		nvcur+=2;
		++i;
	}
}

/**
 * NV21 -> YUV420P（I420）：UV 由交错拆成独立的 U、V 平面。
 *
 * @param src   NV21 源
 * @param dst   目标：Y + U + V
 * @param ySize Y 平面字节数
 */
void NV21TOYUV420P(const unsigned char *src,const unsigned char *dst,int ySize)
{
	memcpy(dst,src,ySize);
	// uSize = ySize/4，即单个色度平面的像素数
	int uSize = ySize>>2;
	// NV21 中偶数偏移是 V，奇数偏移是 U
	unsigned char *srcucur = src+ySize+1;
	unsigned char *srcvcur = src+ySize;
	unsigned char *dstucur = dst+ySize;
	unsigned char *dstvcur = dst+ySize+uSize;
	int i=0;
	while(i<uSize)
	{
		(*dstucur)=(*srcucur);
		(*dstvcur)=(*srcvcur);
		srcucur+=2;
		srcvcur+=2;
		++dstucur;
		++dstvcur;
		++i;
	}
}

/**
 * YUV420SP -> YUV420P：UV 交错拆成 U、V 独立平面（此处偶数偏移是 U）。
 *
 * @param src   YUV420SP 源
 * @param dst   目标：Y + U + V
 * @param ySize Y 平面字节数
 */
void YUV420SPTOYUV420P(const unsigned char *src,const unsigned char *dst,int ySize)
{
	memcpy(dst,src,ySize);
	int uSize = ySize>>2;
	unsigned char *srcucur = src+ySize;
	unsigned char *srcvcur = src+ySize+1;
	unsigned char *dstucur = dst+ySize;
	unsigned char *dstvcur = dst+ySize+uSize;
	int i=0;
	while(i<uSize)
	{
		(*dstucur)=(*srcucur);
		(*dstvcur)=(*srcvcur);
		srcucur+=2;
		srcvcur+=2;
		++dstucur;
		++dstvcur;
		++i;
	}
}

/**
 * NV21 -> ARGB8888，使用 BT.601 定点系数（整数运算，避免浮点开销）。
 *
 * <p>每两个像素共享一组 UV（4:2:0），因此只在偶数 x 处更新 u/v。</p>
 *
 * @param src    NV21 源
 * @param dst    ARGB 目标（不透明，A 固定 0xFF）
 * @param width  宽
 * @param height 高
 */
void NV21TOARGB(const unsigned char *src,const unsigned int *dst,int width,int height)
{
	int frameSize = width * height;

	int i = 0, j = 0,yp = 0;
	int uvp = 0, u = 0, v = 0;
	int y1192 = 0, r = 0, g = 0, b = 0;
	unsigned int *target=dst;
	for (j = 0, yp = 0; j < height; j++)
	{
		// 每个色度行对应两行亮度
		uvp = frameSize + (j >> 1) * width;
		u = 0;
		v = 0;
		for (i = 0; i < width; i++, yp++)
		{
			// Y 减去 16 的黑电平
			int y = (0xff & ((int) src[yp])) - 16;
			if (y < 0)
				y = 0;
			if ((i & 1) == 0)
			{
				// NV21 顺序为 V, U
				v = (0xff & src[uvp++]) - 128;
				u = (0xff & src[uvp++]) - 128;
			}

			// 1.164*Y 放大 1024 倍 = 1192
			y1192 = 1192 * y;
			r = (y1192 + 1634 * v);
			g = (y1192 - 833 * v - 400 * u);
			b = (y1192 + 2066 * u);

			// 限幅到 [0, 262143]（18 位，对应定点 6 位小数）
			if (r < 0) r = 0; else if (r > 262143) r = 262143;
			if (g < 0) g = 0; else if (g > 262143) g = 262143;
			if (b < 0) b = 0; else if (b > 262143) b = 262143;
			// 右移还原并组装为 ARGB
			target[yp] = 0xff000000 | ((r << 6) & 0xff0000) | ((g >> 2) & 0xff00) | ((b >> 10) & 0xff);
		}
	}
}
/* 判断当前方向标志是否包含水平/垂直翻转 */
#define IS_FLIP_H ((FLAG_DIRECTION_FLIP_HORIZONTAL&directionFlag)!=0)
#define IS_FLIP_V ((FLAG_DIRECTION_FLIP_VERTICAL&directionFlag)!=0)

/**
 * NV21 旋转 + 翻转（软滤镜链路每帧调用，性能敏感）。
 *
 * <p>旋转 90/270 时输出宽高互换，本函数只按 srcWidth/srcHeight 作为源尺寸计算；
 * 目标缓冲大小始终与源相同（宽高互换后像素数不变）。</p>
 *
 * <p>实现方式：把「旋转」和「翻转」合并成一次遍历，直接算出目标下标，避免多次读写内存。</p>
 *
 * @param src          源 NV21
 * @param dst          目标 NV21
 * @param srcWidth     源宽
 * @param srcHeight    源高
 * @param directionFlag 方向标志
 */
void NV21Transform(const unsigned char *src,const unsigned char *dst,int srcWidth,int srcHeight,int directionFlag)
{
	unsigned char *cdst=dst;
	unsigned char *csrc=src;
	int rotate=0;
	int hflip=0;
	int vflip=0;
	// 0/180 度不交换宽高，90/270 度交换
	if((FLAG_DIRECTION_ROATATION_0&directionFlag)!=0 || (FLAG_DIRECTION_ROATATION_180&directionFlag)!=0){
		rotate =0;
	}else{
		rotate =1;
	}

	// 旋转会改变坐标轴含义，需要把翻转标志映射到实际的行列方向
	if((FLAG_DIRECTION_ROATATION_0&directionFlag)!=0 || (FLAG_DIRECTION_ROATATION_90&directionFlag)!=0){
		hflip = IS_FLIP_H?1:0;
		vflip = IS_FLIP_V?1:0;
	}else{
		if(IS_FLIP_V){
			hflip = IS_FLIP_H?0:1;
			vflip = IS_FLIP_H?0:0;
		}else{
			hflip = IS_FLIP_H?0:1;
			vflip = IS_FLIP_H?1:1;
		}
	}
	int ySize=srcHeight*srcWidth;
	int totalSize = ySize*3 / 2;
	int yStart,yStep,xStep;
	// 无需任何变换：直接整块拷贝
	if(rotate==0 && hflip==0 && vflip==0){
		memcpy(cdst,csrc,totalSize);
		return;
	}
	int srcX,srcY,srcCurr;
	int dstX,dstY,dstCurr;
	int halfHeight=srcHeight>>1,halfWidth=srcWidth>>1;
	if(rotate==1){
		// 旋转 90/270 度：按列扫描，目标按行写入
		//transformY
		if(hflip==1){
			yStart=vflip==1?ySize-srcHeight:ySize-1;
			yStep=vflip==1?1:-1;
			xStep=-srcHeight;
		}else{
			yStart=vflip==1?0:srcHeight-1;
			yStep=vflip==1?1:-1;
			xStep=srcHeight;
		}
		srcCurr=-1;
		for(srcY=0;srcY<srcHeight;++srcY){
			dstCurr = yStart;
			for(srcX=0;srcX<srcWidth;++srcX){
				cdst[dstCurr]=csrc[++srcCurr];
				dstCurr+=xStep;
			}
			yStart+=yStep;
		}
		// 色度平面：VU 成对搬运，保持交错关系
		//transformVU
		if(hflip==1){
			yStart=vflip==1?totalSize-srcHeight:totalSize-2;
			yStep=vflip==1?2:-2;
			xStep=-srcHeight;
		}else{
			yStart=vflip==1?ySize:ySize+srcHeight-2;
			yStep=vflip==1?2:-2;
			xStep=srcHeight;
		}
		srcCurr=ySize-1;
		for(srcY=0;srcY<halfHeight;++srcY){
			dstCurr = yStart;
			for(srcX=0;srcX<halfWidth;++srcX){
				cdst[dstCurr]=csrc[++srcCurr];
				cdst[dstCurr+1]=csrc[++srcCurr];
				dstCurr+=xStep;
			}
			yStart+=yStep;
		}
	}else{
		if(vflip==1 && hflip==0){
			// 仅垂直翻转：逐行倒序，行内顺序不变
			//transformY
			yStart = ySize-srcWidth;
			srcCurr=-1;
			for(srcY=0;srcY<srcHeight;++srcY){
				dstCurr = yStart-1;
				for(srcX=0;srcX<srcWidth;++srcX){
					cdst[++dstCurr]=csrc[++srcCurr];
				}
				yStart-=srcWidth;
			}
			//transformVU
			yStart=totalSize-srcWidth;
			for(srcY=0;srcY<halfHeight;++srcY){
				dstCurr = yStart-1;
				for(srcX=0;srcX<halfWidth;++srcX){
					cdst[++dstCurr]=csrc[++srcCurr];
					cdst[++dstCurr]=csrc[++srcCurr];
				}
				yStart-=srcWidth;
			}
		}else{
			// 水平翻转，或水平+垂直同时翻转（等价于 180 度旋转）
			yStep=vflip==1?-srcWidth:srcWidth;
			yStart=vflip==1?ySize-1:srcWidth-1;
			//transformY
			srcCurr=-1;
			for(srcY=0;srcY<srcHeight;++srcY){
				dstCurr = yStart+1;
				for(srcX=0;srcX<srcWidth;++srcX){
					cdst[--dstCurr]=csrc[++srcCurr];
				}
				yStart+=yStep;
			}
			//transformVU
			yStart=vflip==1?totalSize-1:ySize+srcWidth-1;
			for(srcY=0;srcY<halfHeight;++srcY){
				dstCurr = yStart;
				for(srcX=0;srcX<halfWidth;++srcX){
					cdst[dstCurr-1]=csrc[++srcCurr];
					cdst[dstCurr]=csrc[++srcCurr];
					dstCurr-=2;
				}
				yStart+=yStep;
			}
		}
	}

}

/**
 * NV21 -> 三平面（Y、U、V 各自独立），供 GLES 渲染上传三张亮度纹理。
 *
 * @param src    NV21 源
 * @param dstY   Y 平面输出
 * @param dstU   U 平面输出
 * @param dstV   V 平面输出
 * @param width  宽
 * @param height 高
 */
void NV21TOYUV(const unsigned char *src,const unsigned char *dstY,const unsigned char *dstU,const unsigned char *dstV,int width,int height)
{
	int ySize=width*height;
	int uvSize=ySize>>1;
	int uSize = uvSize>>1;
	// Y 平面直接整块拷贝
	memcpy(dstY,src,ySize);
	// UV 平面拆分：NV21 顺序是 V,U
	unsigned char *srcucur = src+ySize+1;
	unsigned char *srcvcur = src+ySize;
	unsigned char *dstucur = dstU;
	unsigned char *dstvcur = dstV;
	int i=0;
	while(i<uSize)
	{
		(*dstucur)=(*srcucur);
		(*dstvcur)=(*srcvcur);
		srcucur+=2;
		srcvcur+=2;
		++dstucur;
		++dstvcur;
		++i;
	}
}

/**
 * 修正 glReadPixels 得到的像素：GL 原点在左下，需要上下翻转；同时 RGBA -> ARGB。
 *
 * @param src    GL 读出的 RGBA 像素（每像素 4 字节）
 * @param dst    输出 ARGB 像素
 * @param width  宽
 * @param height 高
 */
void FIXGLPIXEL(const unsigned int *src,unsigned int *dst,int width,int height)
{
    int i=0;
    int x,y;
    unsigned char temp;
    unsigned char *srcucur;
    unsigned char *dstucur;
    unsigned char *dstu=dst;
    unsigned char *srcu=src;
    for(y=0;y<height;y++)
    {
        // 源按行递增，目标按行倒序（上下翻转）
        srcucur=(srcu+y*width*4);
        int step=(height-y-1)*width*4;
        dstucur=(dstu+step);
        dstucur+=3;
        for(x=0;x<width;x++){
            // RGBA -> BGRA 字节重排，最终得到 ARGB 内存序
            (*dstucur)=(unsigned char)(*(srcucur+3));
            (*(dstucur+1))=(unsigned char)(*(srcucur+2));
            (*(dstucur+2))=(unsigned char)(*(srcucur+1));
            (*(dstucur+3))=(unsigned char)(*(srcucur));
            srcucur+=4;
            dstucur+=4;
        }
    }
}
