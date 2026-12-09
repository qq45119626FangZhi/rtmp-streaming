# RTMP 推流 / 拉流内核（lib_rtmp / cpp）

本目录是 `lib_rtmp` 的全部 native 实现：推流方向把 Android 端采集编码后的音视频按 RTMP 协议送到流媒体服务器，拉流方向把服务器上的 RTMP 流读回 FLV tag 交给上层解析。构建产物是两个 `.so`：

| 产物 | 源文件 | 职责 |
| --- | --- | --- |
| `libresrtmp.so` | `libresrtmp.c` + `librtmp/*` | RTMP 协议栈：连接、握手、chunk 收发（推流 `write` / 拉流 `read`）、重连 |
| `librestreaming.so` | `restreaming.c` + `colorConvert.c` | 像素格式转换、旋转/镜像、`ANativeWindow` 直写，供采集与渲染链路使用 |

Java 侧使用 `System.loadLibrary("resrtmp")` / `System.loadLibrary("restreaming")` 加载，对应类为 `com.fz.rtmp.rtmp.RtmpClient`、`com.fz.rtmp.core.ColorHelper`、`com.fz.rtmp.render.NativeRender`、`com.fz.rtmp.render.GLESRender`。

## 目录结构

```
cpp/
├── CMakeLists.txt      # 两个 so 的构建入口（Gradle externalNativeBuild 指向它）
├── libresrtmp.c/.h     # 推流/拉流 JNI 层：句柄、写包、读包、重连
├── restreaming.c       # 渲染/转换 JNI 层：YUV 拆分、旋转、NativeWindow 直写
├── colorConvert.c/.h   # 纯 C 像素运算：NV21 与 YUV420P/ARGB 互转、旋转翻转
├── log.h               # 两个 so 共用的 LOGD 宏（logcat 标签 RESRTMP）
└── librtmp/            # 第三方 RTMP 协议库（上游代码，仅两处编译适配）
```

## 推流链路

```
Camera / AudioRecord
      │  NV21 帧 / PCM 数据
      ▼
RESSoftVideoCore / RESHardVideoCore  ── 滤镜（可选）
      │
      ▼
MediaCodec（H.264 / AAC）
      │
      ▼
VideoSenderThread / AudioSenderThread ── 打包 FLV tag（Packager 生成 AVC sequence header 等）
      │  RESFlvData（type 8/9/18 + 时间戳）
      ▼
RESRtmpSender（发送线程 + 队列，拥塞时丢视频帧、断线重连）
      │  RtmpClient.write(handle, bytes, size, type, ts)
      ▼
libresrtmp.so ── RTMPPacket ── librtmp（chunk 分片）── TCP ── 服务器
```

关键点：native 层不理解视频语义，只接收「FLV tag 的 body + 类型 + 时间戳」，因此所有编码与打包逻辑都在 Java 侧，native 只做协议传输与少量推流策略。

## 拉流链路

```
RtmpClient.open(url, false)   ── 握手 + connect + createStream + play
      ▼
read 线程循环：RtmpClient.read(handle, buf, 0, buf.length)
      ▼
libresrtmp.so ── RTMP_Read ── librtmp 解 chunk、还原 FLV tag ── 返回字节流
      ▼
上层解析 FLV tag（type 8/9/18 + 时间戳）→ MediaCodec 解码 → 渲染/播放
```

`RTMP_Read` 返回的是「FLV tag 字节流」，不是解码后的帧，tag 头解析与解码由上层负责；这与推流侧对称——native 只管协议，不管媒体语义。

## libresrtmp.so：推流 / 拉流通道

### 会话句柄

`open()` 返回的 `jlong` 是 `ResRtmpHandle*`，生命周期内保存：

- `RTMP *rtmp`：librtmp 上下文；
- `RTMPPacket packet` + `char *body`：复用的发送包与数据缓冲（提前留出 `RTMP_MAX_HEADER_SIZE` 前缀给 librtmp 写 chunk 头）；
- `char *readBuf`：拉流复用的读缓冲，首次 64KB，容量不够才扩容；
- `char *url`：常驻 URL。librtmp 内部的 `AVal` 只存指针，因此 URL 必须活得和连接一样久，这里 `strdup` 一份避免悬垂；
- 三组按频道（音频 0 / 视频 1 / 数据 2）的时间戳状态：`lastTs`、`hasTs`、`firstPkt`；
- `chunkSize`、`requireKeyFrame`、`gotKeyFrame`；
- `pthread_mutex_t lock`：`write` / `read` / `reconnect` / `setChunkSize` 互斥。

### JNI 接口

| 方法 | 说明 | 返回值 |
| --- | --- | --- |
| `open(url, isPublish)` | 建立连接：SetupURL → Connect → ConnectStream（推流额外 EnableWrite），随后调优 socket 并协商 chunk | 句柄，0 失败 |
| `write(handle, data, size, type, ts)` | 写入一个 FLV tag | 0 成功；9(EBADF) 连接失效需重连；其它为 errno |
| `read(handle, data, offset, size)` | 拉流：读取一段 FLV 数据 | >0 读取字节数；0 暂无数据/流结束；-1 参数非法；-2 内存不足；-3 连接已断 |
| `close(handle)` | 关闭连接、释放 body / readBuf / URL 与句柄 | 0 |
| `reconnect(handle)` | 用常驻 URL 重建连接，重新协商 chunk | 0 成功 |
| `setChunkSize(handle, size)` | 设置输出 chunk 大小（裁剪到 64~65536） | 0 成功 |
| `isConnected(handle)` | 查询连接状态（不加锁，只读 librtmp 标志） | boolean |
| `getIpAddr(handle)` | 服务器 IP（连接成功时由 librtmp 解析填入） | String |

### 写一个包的过程（`write`）

1. 入参校验，`size` 超过数组长度时按数组长度截断；
2. `type` 映射到 chunk stream id：metadata=0x03、video=0x04、audio=0x05；
3. 取锁，检查 `RTMP_IsConnected`；`ensureBody` 保证 body 容量（容量够就不分配）；
4. `GetByteArrayRegion` 一次性把 Java 数组拷到 native body，不 pin、不二次拷贝；
5. 关键帧门控（见下）；
6. 时间戳单调化（见下）；
7. 组装 `RTMPPacket`：首包用 `RTMP_PACKET_SIZE_LARGE`（服务端要靠完整字段初始化 chunk stream），之后用 `MEDIUM`；
8. `RTMP_SendPacket`，失败时区分「连接已断」（返回 9，让上层重建）与「一般错误」（返回 errno）。

### 读一包的过程（`read`）

1. 参数校验，并按「目标数组剩余空间」裁剪 `size`，避免上层传大导致越界写；
2. `ensureReadBuf` 拿到句柄内复用的读缓冲（容量够即复用，无 per-call `malloc/free`）；
3. 取锁，检查连接；断开直接返回 `-3`，让上层走 `reconnect`；
4. `RTMP_Read` 阻塞读取，librtmp 内部完成 chunk 重组与 FLV tag 还原；
5. 有数据时 `SetByteArrayRegion` 一次性回写 `data[offset..]`，不 pin Java 数组；
6. 返回实际字节数（0 表示当前无数据或流结束）。

调用示例：

```java
long h = RtmpClient.open("rtmp://host/app/stream", false);
byte[] buf = new byte[64 * 1024];
while (running) {
    int n = RtmpClient.read(h, buf, 0, buf.length);
    if (n > 0) {
        parseFlvTags(buf, n);          // 解析 FLV tag 并送解码
    } else if (n == 0) {
        // 暂无数据或流结束，可短暂让出线程
    } else if (n == -3) {
        RtmpClient.reconnect(h);       // 连接断开，用原 URL 重建
    } else {
        break;                         // 参数/内存错误，退出
    }
}
RtmpClient.close(h);
```

### 推流策略

- **chunk 大小**：默认 4096。librtmp 默认 128 字节，大关键帧会被切成上百个 chunk，头部开销和 syscall 次数都高。连接后先发 `Set Chunk Size(0x01)` 控制包（必须用旧 chunk 大小发），成功后才更新 `m_outChunkSize`。该控制包只影响本端输出，拉流模式下发送同样合法且无害。
- **时间戳单调**：按频道记录上一个时间戳，若本帧时间戳回退或跨度超过 2^31（视作回绕），则钳到上一个值。避免服务端因时间戳倒退出现解码抖动或 chunk 头异常。
- **首帧关键帧门控**：推流模式默认开启。首个 IDR 之前，非关键视频帧直接丢弃；AVC sequence header（`(b0 & 0x0f) == 7 && body[1] == 0`）放行，因为它不是画面帧但服务端需要它。保证服务端起播第一帧就能解码，不花屏。
- **重连**：`reconnect` 复用 URL 重新握手，并 `resetChannelState` 让新会话三路都从 LARGE 头开始。

### socket 调优（`tuneSocket`）

librtmp 连接完成后会把 socket 置为非阻塞，瞬时拥塞返回 `EAGAIN` 就被当成错误断链。这里改为：

- 清掉 `O_NONBLOCK`，改回阻塞模式，写由 `SO_SNDTIMEO`（4s）兜底、读按阻塞语义等待数据 —— 网络抖动时等待而不是直接断流；
- `TCP_NODELAY`：小包（音频、metadata、控制消息）不被 Nagle 算法拖延，降低端到端时延；
- `SO_SNDBUF` 提到 512KB：吸收关键帧带来的瞬时突发；
- `SO_SNDTIMEO` 4s：超时才失败，交回上层重连。

### 其它

- 连接时 `RTMP_LogSetLevel(RTMP_LOGCRIT)`，热路径不再逐帧打印 logcat；
- 句柄不做逐帧统计，需要观测时用 Java 侧的 `RESByteSpeedometer` / `RESFrameRateMeter`。

## librestreaming.so：像素处理

| 方法 | 说明 |
| --- | --- |
| `ColorHelper.NV21TOYUV420SP` | NV21 → NV12（UV 交错顺序交换） |
| `ColorHelper.NV21TOYUV420P` | NV21 → I420（U/V 拆成独立平面） |
| `ColorHelper.YUV420SPTOYUV420P` | NV12 → I420 |
| `ColorHelper.NV21TOARGB` | NV21 → ARGB8888，BT.601 定点系数（整数运算） |
| `ColorHelper.NV21Transform` | NV21 旋转/翻转（0/90/180/270 × 水平/垂直镜像），CPU 实现 |
| `ColorHelper.FIXGLPIXEL` | glReadPixels 结果上下翻转 + RGBA → ARGB，用于截图 |
| `GLESRender.NV21TOYUV` | NV21 拆成 Y/U/V 三个平面，上传三张纹理给 GLES 渲染 |
| `NativeRender.renderingSurface` | 直接锁 `ANativeWindow` 写 NV21，零拷贝上屏（按 stride 处理对齐） |

这些函数都是逐行/按块 `memcpy` 加指针步进，避免除法和取模；`colorConvert.c` 里的对齐告警在 CMake 中单独屏蔽。

## 编译

Gradle 入口：`lib_rtmp/build.gradle` 的 `externalNativeBuild.cmake.path = src/main/cpp/CMakeLists.txt`。

```groovy
ndkVersion '28.2.13676358'
abiFilters 'armeabi-v7a', 'arm64-v8a'   // 只出两个 ABI
```

`CMakeLists.txt` 里两个 target 的关键配置：

- `resrtmp`：定义 `NO_CRYPTO`（不启用 RTMPE/SWF 校验，避免引入 OpenSSL）、`__FLOAT_WORD_ORDER=__LITTLE_ENDIAN`（Android 各 ABI 均为小端，消除上游 `#warning`）、`-fcommon`（librtmp 的 `int sockerr` 是暂定定义，新 clang 默认 `-fno-common` 会重复定义）；链接 `log`；
- `restreaming`：链接 `log`、`jnigraphics`（`AndroidBitmap` 读写）、`android`（`ANativeWindow`）；
- 两者都开 `-O2 -ffunction-sections -fdata-sections` 并配合 `--gc-sections` 裁剪未引用代码；
- `librtmp/hashswf.c` **未参与编译**：它只在 `CRYPTO` 宏下被调用，本工程属死代码。

命令行构建（本机 Gradle 需显式指定 `-g`，默认目录是 junction）：

```powershell
gradle :demo:assembleDebug --no-daemon -g "C:\Users\Administrator\.gradle_g"
```

## 注意事项

1. **推流 / 拉流二选一**：`open(url, true)` 走 `write`，`open(url, false)` 走 `read`；同一句柄不要同时读写——两者共用一把锁与一条 socket，交叉调用会互相阻塞。
2. **`read` 是阻塞调用**：没有数据时线程会停在里面，请放在独立读线程循环读取，并自行做停止标志检查；不要在 UI 线程调用。
3. **线程模型**：`write` / `read` / `reconnect` / `setChunkSize` 有锁保护；`isConnected` / `getIpAddr` 无锁只读。
4. **失败语义**：`write` 返回 9 表示 socket 已断，应调用 `reconnect`（`RESRtmpSender` 就是这么做的：最多 3 次原地重连）；`read` 返回 -3 同理。其它非 0 值按 errno / 错误码处理。
5. **librtmp 是上游代码**：除 `rtmp.c` 两处编译适配（`getsockopt` 用 `socklen_t`、裸表达式 `flags;` 改 `(void) flags;`）外未改动逻辑，升级上游时只需重新贴这两处。
6. **日志**：所有 native 日志走 `log.h` 的 `LOGD`（标签 `RESRTMP`），`ENABLE_LOG` 置 0 可在编译期整体关闭。
