<p align="center">
  <img src=".github/mira.svg" alt="EFMR 图标" width="144" />
</p>

<h1 align="center">EFMR</h1>

<p align="center">
  适用于 NVIDIA 显卡的《明日方舟：终末地》<a href="docs/loader.md">原生 Vulkan Mod 加载器</a>，支持模型、骨骼、贴图和材质替换。
</p>

## 使用提示

- 两个 Mod 同时响应一个按键时，在要停用快捷键的 Mod 文件夹里新建空文件 `efmr-menu-only.txt`，再按 F10。删除文件并按 F10 即可恢复。作用范围包括子文件夹，原生菜单和 [Mira 控制通道](docs/control.md#menu-only-setting)继续可用。用 `[Key…]` 实现的旧菜单也会一起停用。
- 多个 Mod 可通过硬链接共用同一份[材质贴图](docs/materials.md#applying-textures)。在支持文件变更记录的卷上，EFMR 只需解码和上传一次。独立副本仍分别加载。

## 脚本兼容

表达式支持 `tan`、`asin`、`acos`、`atan`、`sign`、`trunc`、`rsqrt`、`exp`、`exp2`、`log`、`saturate` 和 `random`。移位按有符号 32 位整数计算。`random(x)` 产生从零到 x 方向的随机值，不能用于静态文件加载条件或受限的原生菜单命令。

`vb0->HashRegion(0, 64)` 返回当前绘制所用首顶点起 64 字节的 XXMI 标识。两个参数分别为字节偏移和字节数。索引缓冲从首个索引算起。读取到视图末尾就停止。没有可用数据时返回 `-1`，未绑定资源时返回 `-2`，贴图返回 `-3`。
