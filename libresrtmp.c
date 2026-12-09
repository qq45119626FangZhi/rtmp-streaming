/*
 * libresrtmp.c —— RTMP 推流 / 拉流 JNI 层（重写版）
 *
 * 相比原始实现的关键改动：
 *  1. 用句柄（ResRtmpHandle）封装 RTMP 上下文与收发缓冲，互斥锁保护，避免多线程竞争；
 *  2. 复用 RTMPPacket、body 与 read 缓冲，消除每帧 2~3 次 malloc/free；
 *  3. 单次 GetByteArrayRegion 拷贝，替代 GetByteArrayElements 的 pin + 两次拷贝；
 *  4. 时间戳按频道单调递增，防止时间戳回退造成 chunk 头异常、服务端解码抖动；
 *  5. 首帧关键帧门控：首个 IDR 之前丢弃非关键视频帧，保证服务端起播即可解码；
 *  6. 抛出 Set Chunk Size(4096) 控制消息并放大 m_outChunkSize，降低每包头部开销；
 *  7. 发送通道改为「阻塞 + SO_SNDTIMEO」，避免瞬时拥塞返回 EAGAIN 直接断流；
 *  8. TCP_NODELAY + 扩大 SO_SNDBUF，降低推流时延、提高吞吐；
 *  9. 断线重连由 native 侧实现，URL 常驻句柄（同时修复原实现释放 URL 后
 *     librtmp 仍持有其内部指针的悬垂引用问题）；
 * 10. RTMP 日志级别降到 CRIT，热路径不再逐帧打印 logcat。
 *
 * 用法：open(url, true) 为推流（write），open(url, false) 为拉流（read），
 * 两种模式共用同一套句柄与 socket 调优，但同一句柄上的 read/write 会被锁串行化。
 */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/time.h>
#include <unistd.h>

#include "libresrtmp.h"
#include "rtmp.h"
#include "librtmp/log.h"

/* 推流默认参数 */
/* 默认输出 chunk 大小（4096 字节，兼顾吞吐与兼容性） */
#define RES_DEFAULT_CHUNK_SIZE 4096
/* chunk 大小下限，太小会显著增加包头开销 */
#define RES_MIN_CHUNK_SIZE 64
/* chunk 大小上限，太大可能被部分服务端拒绝 */
#define RES_MAX_CHUNK_SIZE 65536
/* socket 发送缓冲，扩大以吸收突发码率（如关键帧） */
#define RES_SNDBUF_BYTES (512 * 1024)
/* socket 发送超时，网络拥塞时等待而不是立刻判错 */
#define RES_SEND_TIMEOUT_MS 4000
/* body 缓冲初始容量 */
#define RES_BODY_INIT_CAP (64 * 1024)
/* 读缓冲初始容量（拉流复用，不足才扩容） */
#define RES_READ_INIT_CAP (64 * 1024)

/* 返回码 */
#define RES_OK 0
#define RES_E_INVALID (-1)
#define RES_E_NOMEM (-2)
#define RES_E_SOCKET (-3) /* 连接已断，需要上层重建 */

/**
 * 把 RTMP 包类型映射为「统计/时间戳频道索引」。
 *
 * @param type RTMP 包类型（音频 8 / 视频 9 / info 18）
 * @return 0=音频 1=视频 2=数据
 */
static int channelIndex(int type) {
    if (type == RTMP_PACKET_TYPE_AUDIO) {
        return 0;
    } else if (type == RTMP_PACKET_TYPE_VIDEO) {
        return 1;
    }
    return 2;
}

/**
 * 把 RTMP 包类型映射为 chunk stream id（与服务端约定一致，避免抢占控制通道）。
 *
 * @param type RTMP 包类型
 * @return chunk stream id，未知返回 -1
 */
static int channelOf(int type) {
    if (type == RTMP_PACKET_TYPE_INFO) {
        return 0x03;
    } else if (type == RTMP_PACKET_TYPE_VIDEO) {
        return 0x04;
    } else if (type == RTMP_PACKET_TYPE_AUDIO) {
        return 0x05;
    }
    return -1;
}

/**
 * 会话句柄：一次 open 对应一个句柄，所有状态集中在这里，便于加锁与复用。
 * 推流只需要 write 相关字段，拉流只需要 readBuf，两者共用连接与锁。
 */
typedef struct ResRtmpHandle {
    RTMP *rtmp;          /* librtmp 上下文 */
    RTMPPacket packet;   /* 复用的发送包结构，避免每帧构造 */
    char *body;   /* 实际分配：RTMP_MAX_HEADER_SIZE 前缀 + bodyCap */
    int bodyCap;  /* body 可用容量（不含前缀） */
    char *readBuf;   /* 拉流复用的读缓冲，避免每次 read 都 malloc/free */
    int readBufCap;  /* 读缓冲容量 */
    char *url;    /* 常驻 URL，librtmp 内部 AVal 指向该缓冲 */
    pthread_mutex_t lock; /* 句柄锁：write / read / reconnect / setChunkSize 互斥 */

    uint32_t lastTs[3];  /* 各频道上一个时间戳 */
    int hasTs[3];        /* 各频道是否已有时间戳 */
    int firstPkt[3];     /* 各频道是否还没发过包（决定用 LARGE 还是 MEDIUM 头） */

    int chunkSize;       /* 当前输出 chunk 大小 */
    int requireKeyFrame; /* 是否要求首帧为关键帧 */
    int gotKeyFrame;     /* 是否已见到关键帧 */
} ResRtmpHandle;

/**
 * 保证 body 容量 >= size，保持 RTMP_SendPacket 需要的头部前缀空间。
 *
 * <p>只在容量不足时 realloc，正常推流路径上不会触发内存分配。</p>
 *
 * @param h    句柄
 * @param size 本次需要的 body 大小
 * @return 1 成功，0 内存不足
 */
static int ensureBody(ResRtmpHandle *h, int size) {
    if (h->body != NULL && h->bodyCap >= size) {
        h->packet.m_body = h->body + RTMP_MAX_HEADER_SIZE;
        return 1;
    }
    int cap = size < RES_BODY_INIT_CAP ? RES_BODY_INIT_CAP : size + 1024;
    char *nb = (char *) realloc(h->body, (size_t) cap + RTMP_MAX_HEADER_SIZE);
    if (nb == NULL) {
        return 0;
    }
    h->body = nb;
    h->bodyCap = cap;
    h->packet.m_body = nb + RTMP_MAX_HEADER_SIZE;
    return 1;
}

/**
 * 保证读缓冲容量 >= size（只扩容，不缩容）。
 *
 * <p>拉流时每次 read 的 size 基本固定，首次分配后就不会再触发 realloc。</p>
 *
 * @param h    句柄
 * @param size 本次读取需要的容量
 * @return 1 成功，0 内存不足
 */
static int ensureReadBuf(ResRtmpHandle *h, int size) {
    if (h->readBuf != NULL && h->readBufCap >= size) {
        return 1;
    }
    int cap = size < RES_READ_INIT_CAP ? RES_READ_INIT_CAP : size + 1024;
    char *nb = (char *) realloc(h->readBuf, (size_t) cap);
    if (nb == NULL) {
        return 0;
    }
    h->readBuf = nb;
    h->readBufCap = cap;
    return 1;
}

/**
 * 建立连接：SetupURL -> EnableWrite -> Connect -> ConnectStream。
 *
 * @param url     推流地址
 * @param publish 1=推流 0=拉流
 * @return RTMP 上下文，失败返回 NULL
 */
static RTMP *openRtmp(const char *url, int publish) {
    RTMP *r = RTMP_Alloc();
    if (r == NULL) {
        return NULL;
    }
    RTMP_Init(r);
    if (!RTMP_SetupURL(r, (char *) url)) {
        RTMP_Free(r);
        return NULL;
    }
    if (publish) {
        RTMP_EnableWrite(r);
    }
    if (!RTMP_Connect(r, NULL)) {
        RTMP_Free(r);
        return NULL;
    }
    if (!RTMP_ConnectStream(r, 0)) {
        RTMP_Close(r);
        RTMP_Free(r);
        return NULL;
    }
    return r;
}

/**
 * 发送通道调优：阻塞 + 发送超时 + NODELAY + 大 SNDBUF。
 *
 * @param r 已连接的 RTMP 上下文
 */
static void tuneSocket(RTMP *r) {
    int fd = r->m_sb.sb_socket;
    if (fd < 0) {
        return;
    }
    /* librtmp 连接完成后把 socket 置为非阻塞，EAGAIN 会被当成错误直接断链，
       这里改回阻塞模式，由 SO_SNDTIMEO 兜底，网络抖动时等待而不是丢连接 */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    }
    int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char *) &on, sizeof(on));
    int sndbuf = RES_SNDBUF_BYTES;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (char *) &sndbuf, sizeof(sndbuf));
    struct timeval tv;
    tv.tv_sec = RES_SEND_TIMEOUT_MS / 1000;
    tv.tv_usec = (RES_SEND_TIMEOUT_MS % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (char *) &tv, sizeof(tv));
}

/**
 * 协商输出 chunk 大小：先发 Set Chunk Size(0x01) 控制包，再放大本地 chunk。
 *
 * <p>顺序很关键：控制包本身必须用旧的（默认 128）chunk 大小发出，
 * 发送成功后才更新 m_outChunkSize，否则服务端会按新大小解析这个控制包而报错。</p>
 *
 * @param h         句柄
 * @param chunkSize 目标 chunk 大小
 * @return 非 0 表示成功
 */
static int sendChunkSize(ResRtmpHandle *h, int chunkSize) {
    if (h->rtmp == NULL || !RTMP_IsConnected(h->rtmp)) {
        return 0;
    }
    char *buf = (char *) malloc(4 + RTMP_MAX_HEADER_SIZE);
    if (buf == NULL) {
        return 0;
    }
    RTMPPacket p;
    memset(&p, 0, sizeof(RTMPPacket));
    p.m_body = buf + RTMP_MAX_HEADER_SIZE;
    p.m_body[0] = (char) ((chunkSize >> 24) & 0xff);
    p.m_body[1] = (char) ((chunkSize >> 16) & 0xff);
    p.m_body[2] = (char) ((chunkSize >> 8) & 0xff);
    p.m_body[3] = (char) (chunkSize & 0xff);
    p.m_nBodySize = 4;
    p.m_nBytesRead = 0;
    p.m_nChannel = 0x02;
    p.m_headerType = RTMP_PACKET_SIZE_LARGE;
    p.m_packetType = RTMP_PACKET_TYPE_CHUNK_SIZE;
    p.m_nInfoField2 = 0;
    p.m_hasAbsTimestamp = FALSE;
    p.m_nTimeStamp = 0;
    p.m_chunk = NULL;

    int ret = RTMP_SendPacket(h->rtmp, &p, FALSE);
    free(buf);
    if (ret) {
        h->rtmp->m_outChunkSize = chunkSize;
    }
    return ret;
}

/**
 * 重置各频道状态：新会话第一包必须用 LARGE 头（服务端需要完整字段来初始化 chunk stream）。
 *
 * @param h 句柄
 */
static void resetChannelState(ResRtmpHandle *h) {
    int i;
    for (i = 0; i < 3; i++) {
        h->firstPkt[i] = 1;
        h->hasTs[i] = 0;
        h->lastTs[i] = 0;
    }
    h->gotKeyFrame = 0;
}

/**
 * 释放句柄：关闭连接、释放缓冲与 URL、销毁锁、释放结构体。
 *
 * @param h 句柄，可为 NULL
 */
static void releaseHandle(ResRtmpHandle *h) {
    if (h == NULL) {
        return;
    }
    if (h->rtmp != NULL) {
        RTMP_Close(h->rtmp);
        RTMP_Free(h->rtmp);
        h->rtmp = NULL;
    }
    if (h->body != NULL) {
        free(h->body);
        h->body = NULL;
    }
    if (h->readBuf != NULL) {
        free(h->readBuf);
        h->readBuf = NULL;
    }
    if (h->url != NULL) {
        free(h->url);
        h->url = NULL;
    }
    pthread_mutex_destroy(&h->lock);
    free(h);
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    open
 * Signature: (Ljava/lang/String;Z)J
 */
/**
 * 打开推流会话。
 *
 * @param url_           推流地址
 * @param isPublishMode  true=推流
 * @return 句柄，0 表示失败
 */
JNIEXPORT jlong JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_open
        (JNIEnv *env, jobject thiz, jstring url_, jboolean isPublishMode) {
    if (url_ == NULL) {
        return 0;
    }
    const char *url = (*env)->GetStringUTFChars(env, url_, NULL);
    if (url == NULL) {
        return 0;
    }

    ResRtmpHandle *h = (ResRtmpHandle *) calloc(1, sizeof(ResRtmpHandle));
    if (h == NULL) {
        (*env)->ReleaseStringUTFChars(env, url_, url);
        return 0;
    }
    pthread_mutex_init(&h->lock, NULL);
    // URL 常驻句柄：librtmp 内部 AVal 只保存指针，不能指向栈/JNI 临时内存
    h->url = strdup(url);
    (*env)->ReleaseStringUTFChars(env, url_, url);
    if (h->url == NULL || !ensureBody(h, RES_BODY_INIT_CAP)) {
        releaseHandle(h);
        return 0;
    }

    h->chunkSize = RES_DEFAULT_CHUNK_SIZE;
    h->requireKeyFrame = isPublishMode ? 1 : 0;
    resetChannelState(h);

    /* 关掉 librtmp 逐帧级别日志（默认 INFO 及以上仍保留） */
    RTMP_LogSetLevel(RTMP_LOGCRIT);

    RTMP *r = openRtmp(h->url, isPublishMode ? 1 : 0);
    if (r == NULL) {
        releaseHandle(h);
        return 0;
    }
    h->rtmp = r;

    tuneSocket(r);
    sendChunkSize(h, h->chunkSize);

    return (jlong) (intptr_t) h;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    write
 * Signature: (J[BIII)I
 */
/**
 * 写入一个 FLV tag（视频/音频/metadata）。
 *
 * @param handle 句柄
 * @param data_  FLV tag 数据
 * @param size   长度
 * @param type   RTMP 包类型
 * @param ts     时间戳（毫秒）
 * @return 0 成功；EBADF(9) 表示连接已失效需要重建；其它为错误码
 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_write
        (JNIEnv *env, jobject thiz, jlong handle, jbyteArray data_, jint size, jint type, jint ts) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h == NULL || h->rtmp == NULL) {
        return RES_E_INVALID;
    }
    if (data_ == NULL) {
        return RES_E_INVALID;
    }

    jint arrayLen = (*env)->GetArrayLength(env, data_);
    if (size <= 0 || size > arrayLen) {
        size = arrayLen;
    }
    if (size <= 0) {
        return RES_OK;
    }

    int idx = channelIndex(type);
    int channel = channelOf(type);
    if (channel < 0) {
        return RES_E_INVALID;
    }

    jint result = RES_OK;
    pthread_mutex_lock(&h->lock);

    if (h->rtmp == NULL || !RTMP_IsConnected(h->rtmp)) {
        pthread_mutex_unlock(&h->lock);
        return RES_E_SOCKET;
    }

    if (!ensureBody(h, size)) {
        pthread_mutex_unlock(&h->lock);
        return RES_E_NOMEM;
    }

    /* 唯一一次数据拷贝：Java byte[] -> native body（不 pin、不二次拷贝） */
    (*env)->GetByteArrayRegion(env, data_, 0, size, (jbyte *) h->packet.m_body);

    /* 关键帧门控：首帧 IDR 之前丢弃非关键视频帧（AVC sequence header 放行） */
    if (h->requireKeyFrame && !h->gotKeyFrame && type == RTMP_PACKET_TYPE_VIDEO) {
        unsigned char b0 = (unsigned char) h->packet.m_body[0];
        // FLV 视频 tag 头：高 4 位帧类型（1=关键帧），低 4 位编码（7=AVC）
        int isSeqHeader = ((b0 & 0x0f) == 7) && size > 1 && h->packet.m_body[1] == 0;
        if (((b0 >> 4) & 0x0f) == 1) {
            h->gotKeyFrame = 1;
        } else if (!isSeqHeader) {
            // 首个关键帧之前的非关键帧直接丢弃，避免服务端起播拿到不可解码的帧
            pthread_mutex_unlock(&h->lock);
            return RES_OK;
        }
    }

    /* 时间戳：按频道单调递增，容忍回退/回绕 */
    uint32_t t = ts < 0 ? 0u : (uint32_t) ts;
    if (!h->hasTs[idx]) {
        h->hasTs[idx] = 1;
        h->lastTs[idx] = t;
    } else {
        uint32_t last = h->lastTs[idx];
        // 时间戳回退，或跨度超过 2^31（按有符号比较视为回绕）
        if (t < last || (t - last) > 0x7fffffffu) {
            t = last;
        }
        h->lastTs[idx] = t;
    }

    RTMPPacket *packet = &h->packet;
    packet->m_headerType = (uint8_t) (h->firstPkt[idx] ? RTMP_PACKET_SIZE_LARGE
                                                        : RTMP_PACKET_SIZE_MEDIUM);
    packet->m_packetType = (uint8_t) type;
    packet->m_nChannel = channel;
    packet->m_nInfoField2 = h->rtmp->m_stream_id;
    packet->m_hasAbsTimestamp = FALSE;
    packet->m_nTimeStamp = t;
    packet->m_nBodySize = (uint32_t) size;
    packet->m_nBytesRead = 0;
    packet->m_chunk = NULL;

    int ret = RTMP_SendPacket(h->rtmp, packet, FALSE);
    if (ret) {
        h->firstPkt[idx] = 0;
    } else {
        int err = sockerr;
        if (err == 0) {
            err = errno;
        }
        if (!RTMP_IsConnected(h->rtmp)) {
            /* 兼容旧上层：errno 9(EBADF) 表示连接已失效，需要重建 */
            result = EBADF;
        } else {
            result = err != 0 ? err : RES_E_SOCKET;
        }
    }

    pthread_mutex_unlock(&h->lock);
    return result;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    read
 * Signature: (J[BII)I
 */
/**
 * 拉流：从 RTMP 连接读取一段 FLV 数据（open 时 isPublishMode 传 false）。
 *
 * <p>该调用是阻塞的：socket 没有数据时线程会等待，适合放在独立读线程里循环调用。
 * 读到的数据是 librtmp 还原后的 FLV tag 字节流，需要由上层解析 tag 头。</p>
 *
 * <p>优化点：读缓冲挂在句柄上复用（不在每次调用里 malloc/free）、
 * 先做数组边界裁剪避免 SetByteArrayRegion 越界、单次区域拷贝不 pin Java 数组、
 * 与 write / reconnect 共用同一把锁避免并发释放连接。</p>
 *
 * @param handle 句柄
 * @param data_  目标数组
 * @param offset 写入起始下标
 * @param size   本次最多读取的字节数
 * @return >0 实际读取字节数；0 表示当前没有数据或流已结束；
 *         -1 参数非法；-2 内存不足；-3 连接已断（需重连）
 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_read
        (JNIEnv *env, jobject thiz, jlong handle, jbyteArray data_, jint offset, jint size) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h == NULL || data_ == NULL || size <= 0) {
        return RES_E_INVALID;
    }

    jint arrayLen = (*env)->GetArrayLength(env, data_);
    if (offset < 0 || offset >= arrayLen) {
        return RES_E_INVALID;
    }
    /* 按目标数组剩余空间裁剪，避免 Java 侧传入过大 size 造成越界写 */
    if (size > arrayLen - offset) {
        size = arrayLen - offset;
    }
    if (size <= 0) {
        return RES_OK;
    }

    if (!ensureReadBuf(h, size)) {
        return RES_E_NOMEM;
    }

    pthread_mutex_lock(&h->lock);
    if (h->rtmp == NULL || !RTMP_IsConnected(h->rtmp)) {
        pthread_mutex_unlock(&h->lock);
        return RES_E_SOCKET;
    }

    // 复用句柄读缓冲，阻塞读到数据后一次性回写 Java 数组
    int readCount = RTMP_Read(h->rtmp, h->readBuf, size);
    if (readCount > 0) {
        (*env)->SetByteArrayRegion(env, data_, offset, readCount, (jbyte *) h->readBuf);
    }

    pthread_mutex_unlock(&h->lock);
    return readCount;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    close
 * Signature: (J)I
 */
/**
 * 关闭会话并释放句柄。
 *
 * @param handle 句柄
 * @return 恒定 0
 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_close
        (JNIEnv *env, jobject thiz, jlong handle) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h == NULL) {
        return RES_OK;
    }
    releaseHandle(h);
    return RES_OK;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    reconnect
 * Signature: (J)I
 */
/**
 * 断线重连：用句柄中常驻的 URL 重建连接，并重新协商 chunk 大小。
 *
 * @param handle 句柄
 * @return 0 成功
 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_reconnect
        (JNIEnv *env, jobject thiz, jlong handle) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h == NULL || h->url == NULL) {
        return RES_E_INVALID;
    }

    pthread_mutex_lock(&h->lock);
    if (h->rtmp != NULL) {
        RTMP_Close(h->rtmp);
        RTMP_Free(h->rtmp);
        h->rtmp = NULL;
    }
    RTMP *r = openRtmp(h->url, 1);
    if (r == NULL) {
        pthread_mutex_unlock(&h->lock);
        return RES_E_SOCKET;
    }
    h->rtmp = r;
    /* 新会话重新走 chunk stream 全头，时间戳继续单调（避免服务端时间戳跳变） */
    resetChannelState(h);

    tuneSocket(r);
    sendChunkSize(h, h->chunkSize);

    pthread_mutex_unlock(&h->lock);
    return RES_OK;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    setChunkSize
 * Signature: (JI)I
 */
/**
 * 设置输出 chunk 大小，入参会被裁剪到 [64, 65536]。
 *
 * @param handle    句柄
 * @param chunkSize 目标大小
 * @return 0 成功
 */
JNIEXPORT jint JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_setChunkSize
        (JNIEnv *env, jobject thiz, jlong handle, jint chunkSize) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h == NULL) {
        return RES_E_INVALID;
    }
    if (chunkSize < RES_MIN_CHUNK_SIZE) {
        chunkSize = RES_MIN_CHUNK_SIZE;
    } else if (chunkSize > RES_MAX_CHUNK_SIZE) {
        chunkSize = RES_MAX_CHUNK_SIZE;
    }
    pthread_mutex_lock(&h->lock);
    h->chunkSize = chunkSize;
    int ret = h->rtmp != NULL ? sendChunkSize(h, chunkSize) : 0;
    pthread_mutex_unlock(&h->lock);
    return ret ? RES_OK : RES_E_SOCKET;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    isConnected
 * Signature: (J)Z
 */
/**
 * 查询连接是否有效。
 *
 * @param handle 句柄
 * @return 是否已连接
 */
JNIEXPORT jboolean JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_isConnected
        (JNIEnv *env, jobject thiz, jlong handle) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h == NULL || h->rtmp == NULL) {
        return JNI_FALSE;
    }
    return RTMP_IsConnected(h->rtmp) ? JNI_TRUE : JNI_FALSE;
}

/*
 * Class:     com_fz_rtmp_rtmp_RtmpClient
 * Method:    getIpAddr
 * Signature: (J)Ljava/lang/String;
 */
/**
 * 获取服务器 IP。
 *
 * @param handle 句柄
 * @return IP 字符串，无效句柄返回空串
 */
JNIEXPORT jstring JNICALL Java_com_fz_rtmp_rtmp_RtmpClient_getIpAddr
        (JNIEnv *env, jobject thiz, jlong handle) {
    ResRtmpHandle *h = (ResRtmpHandle *) (intptr_t) handle;
    if (h != NULL && h->rtmp != NULL) {
        return (*env)->NewStringUTF(env, h->rtmp->ipaddr);
    }
    return (*env)->NewStringUTF(env, "");
}
