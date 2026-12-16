# proj63-rc2 参赛冻结基线

2026-12-16，Linux 5.10.274 x86-64。主版为 rc2，rc2-debug 只验证正确性，rc2-short 用于对照。此处的 *.config 是完整内核配置。从对应的 EFI 内核提取的配置与这里的文件逐字节相同。images.sha256 相对于发布包的 usb 目录。

| 构建参数 | 配置 | 按应用顺序排列的补丁清单 |
| --- | --- | --- |
| rc2 | batch.config | batch.sha256 |
| rc2-debug | debug.config | debug.sha256 |
| rc2-short | short.config | short.sha256 |

源码以 Linux stable 3a323bc22b881a5bdc1646080f93f5ecb22850bf 为基线，已包含项目的基础内核增量。构建脚本在私有副本顺序应用清单中的补丁，主版和调试版使用五项，对照版省略批量交接。请勿在构建前手工重复打补丁。根目录 OS_LOCK_BASELINE.config 是生成配置的起点。

在此标签的干净源码根目录重建主版。编译环境为 GCC 11.4.0、GNU ld 2.38、x86-64 和静态 BusyBox。构建目录需位于源码树外。校验时保留配置中的编译器信息。

```bash
set -e
out=$(mktemp -d)
lock=os-lock/rc2/frozen
sha256sum -c "$lock/batch.sha256"
./os-lock/build-contest.sh rc2 "$out/rc2"
cmp "$out/rc2/patches.sha256" "$lock/batch.sha256"
cmp "$out/rc2/demo/.config" "$lock/batch.config"
./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt "$out/rc2/demo/bzImage" "$out/rc2/demo/initramfs.cpio.gz"
```

发布包另存为 proj63-rc2.tar.gz。编译时间和初始内存盘元数据可能改变重建产物的散列。发布包内预构建镜像以 images.sha256 为准。

锁语义和运行限制见[参赛说明](../README.md)。测试采用虚拟机。默认多核 KCSAN 严格检查有报告，本次冻结保留这一限制。读者登记分配失败且应急池用尽时，计数读者无法逐个提权。
