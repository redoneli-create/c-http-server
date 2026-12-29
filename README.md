# c-http-server

一个用 C 写的静态文件 HTTP 服务器，网络编程练手项目。没有第三方依赖，主要把 socket、HTTP/1.1、非阻塞 IO、缓存这几块自己实现了一遍。

Windows 下用 Winsock，Linux/macOS 用 POSIX socket。

## 功能

- GET / HEAD 静态文件
- HTTP/1.1 keep-alive，支持同一连接上的连续请求
- 单线程 `select` 事件循环，非阻塞 socket
- 目录自动找 `index.html`，不带斜杠时 301 跳转
- 路径规范化，拒绝 `../`、`%2e%2e` 和反斜杠穿越
- 小文件 LRU cache（默认最多 16MB，单文件上限 256KB）
- `/stats` 返回请求数、连接数、缓存命中等信息
- 访问日志输出到 stdout
- `-p` / `-d` / `-c` 三个参数

## 编译

需要 gcc 或 MinGW。

```bash
make
```

Windows 下会链接 `ws2_32`。也可以用 MSYS2、Git Bash，或者手动：

```bash
gcc -std=c11 -O2 -o httpd src/*.c -lws2_32
```

Linux/macOS：

```bash
gcc -std=c11 -O2 -o httpd src/*.c
```

## 运行

```bash
./httpd -p 8080 -d www
```

Windows 下是 `httpd.exe -p 8080 -d www`，然后打开 <http://127.0.0.1:8080/>。

| 参数 | 说明 | 默认值 |
| --- | --- | --- |
| `-p` | 监听端口 | 8080 |
| `-d` | 静态文件根目录 | www |
| `-c` | 关闭文件缓存 | 开启 |
| `-h` | 帮助 | |

## 测试

```bash
python tests/test.py
# 或者
make test
```

测试会自己起一个临时服务，覆盖 GET/HEAD、404、keep-alive、pipeline、并发请求、大文件、目录跳转、路径穿越和缓存统计。

本机环境是 Windows + MinGW GCC 14.2 + Python 3.12，17 个用例全部通过。

## 目录

```
src/
  main.c      参数解析和入口
  net.c       socket 初始化、非阻塞、accept
  http.c      HTTP 请求解析、路径解码、响应头拼装、MIME
  server.c    select 事件循环、连接状态、静态文件、/stats
  cache.c     LRU 缓存（哈希表 + 双向链表）
  util.c      时间、日期、字符串、读文件等小工具
tests/
  test.py     集成测试
www/          示例站点
```

## 实现说明

### 事件循环

主循环把监听 socket 和所有连接放进 `select` 的读写集合，哪个就绪处理哪个。每个连接是一个状态机：

- `ST_READING`：从 socket 读数据，攒到 `inbuf`，尝试解析一个请求
- `ST_WRITING`：先发响应头，再发内存里的 body 或者流式读文件
- 一个响应发完后，如果还连着，就把 `inbuf` 里剩下的字节留着，继续解析下一个请求（所以 pipeline 也能处理）

这里没有用多线程，所有事情都在一个线程里按顺序做，好处是不用考虑锁；坏处是如果有慢客户端会占着连接。现在给连接设了 30 秒空闲超时，超时直接关掉。

### HTTP 解析

请求行按 `method target version` 切，只认 HTTP/1.0 和 HTTP/1.1。请求头逐行找冒号，`Connection` 决定是否 keep-alive，`Content-Length` / `Transfer-Encoding` 只要带 body 就直接拒绝，因为这里不处理 POST。

`target` 先按 `?` 截掉 query，再做百分号解码，最后按 `/` 分段规范化。`..`、反斜杠、`:` 都会被拒掉。

### 路径安全

请求路径解码后，最终会拼上文档根目录，再用 `realpath`（Windows 用 `_fullpath`）拿到绝对路径，检查它是否还在根目录下面。所以即使有软链接指到根目录外，也会返回 403。

Windows 的 `_fullpath` 只做路径规范化，不解析 junction，这一块还没处理。

### 缓存

小文件（<= 256KB）会被读进内存放进 LRU。缓存用哈希桶找 key，用双向链表维护最近使用顺序。超过 16MB 就从链表尾部淘汰。`HEAD` 请求不加载 body，也不写入缓存。

`/stats` 里的命中次数就是缓存的实际统计。

### 为什么用 select

手头这台是 Windows，Windows 没有 epoll，所以先写了 `select` 版本，保证两边代码都能跑。Linux 上如果连接多，`epoll` 会更好，事件循环的结构基本一样，后面可以换。

## 已知限制

- 只支持 GET / HEAD，不支持 POST、PUT、请求 body、chunked
- 不支持 Range、gzip 压缩、HTTPS
- 没有校验 `Host` 头（HTTP/1.1 规范里要求有，但这里为了简单先跳过了）
- `select` 受 `FD_SETSIZE` 限制，Windows 下最多 512 个 fd，代码里连接数上限是 256
- 大文件是 `fread` + `send` 分块发，没有用 `sendfile`
- POSIX 分支写了，但这台机器是 Windows，Linux 上还没实际跑过测试
- 没有把日志写到文件，也没有做日志轮转

## 接下来可以做的

- Linux 下用 `epoll` 替换 `select`
- 加线程池或 `sendfile`
- 支持 Range 请求
- 支持 gzip
- 把访问日志写到文件

## License

MIT
