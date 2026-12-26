<p align="center">
  <img src=".github/mira.svg" alt="EFMR 图标" width="144" />
</p>

<h1 align="center">EFMR</h1>

<p align="center">
  适用于 NVIDIA 显卡的《明日方舟：终末地》<a href="docs/loader.md">原生 Vulkan Mod 加载器</a>，支持模型、骨骼、贴图和材质替换。
</p>

## 使用提示

- 两个 Mod 同时响应一个按键时，在要停用快捷键的 Mod 文件夹里新建空文件 `efmr-menu-only.txt`，再按 F10。删除文件并按 F10 即可恢复。作用范围包括子文件夹，原生菜单和 [Mira 控制通道](docs/control.md#menu-only-setting)继续可用。用 `[Key…]` 实现的旧菜单也会一起停用。
- 多个 Mod 使用相同的[材质贴图](docs/materials.md#applying-textures)时，硬链接和文件内容完全相同的独立副本均可共享显存。独立副本的比较上限为 512 MiB，颜色格式与缩图设置须一致。
- 打开 Mira 游戏悬浮窗，在角色名旁点「角色搭配」，为当前角色保存和切换整组 EFMR Mod。搭配记录启用的 Mod，每个 Mod 沿用最近一次保存的选项。其他角色和加载器不变。
- 在悬浮窗「控件」页暂停、继续或调整[脚本动画](docs/animation.md)的倍速。作者可以声明互斥组，同组动作一次只播放一个，切换回来时从上次的位置继续。

## 脚本兼容

[资源和资源池查询](docs/resource-queries.md)支持读取纹理层数、缓冲区大小、资源池容量、槽位和身份。查询文件缓冲区大小时无需载入完整文件。

表达式支持 `tan`、`asin`、`acos`、`atan`、`sign`、`trunc`、`rsqrt`、`exp`、`exp2`、`log`、`saturate` 和 `random`。移位按有符号 32 位整数计算。`random(x)` 产生从零到 x 方向的随机值，不能用于静态文件加载条件或受限的原生菜单命令。

`vb0->HashRegion(0, 64)` 返回当前绘制所用首顶点起 64 字节的 XXMI 标识。两个参数分别为字节偏移和字节数。索引缓冲从首个索引算起。读取到视图末尾就停止。没有可用数据时返回 `-1`，未绑定资源时返回 `-2`，贴图返回 `-3`。
