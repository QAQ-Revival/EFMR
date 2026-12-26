# Resource and pool queries

## Buffers and textures

`ResourceFile->Size` reads the byte count from file metadata. EFMR caches
the count until script reload. The first command that needs the bytes still
loads the file. A bound range reports its own byte length. A
`match_byte_width` predicate checks the entire allocation.

`ps-t0->Array` reads the layer count of the underlying texture, including
when the game exposes one layer through that slot. `ref` preserves the
allocation. `copy_desc` inherits the count unless the destination overrides
it. A named resource with a literal `array = N` declaration returns that
number directly, including a buffer whose declaration sets an element count.
Reading the buffer through a pipeline slot returns `-4` for `->Array`.

| Query result | Meaning |
| --- | --- |
| `-1` | The requested size or layer count is unknown. |
| `-2` | No resource is bound. |
| `-3` | A buffer size was requested from a texture. |
| `-4` | A layer count was requested from a buffer or volume. |

The upload path supports single-layer 2D Mod images. Querying a game
texture's layer count does not enable array uploads.

## Pools

```ini
[PoolParts]
pool_size = 4

[PoolMirror]

[CommandListInspect]
PoolMirror = ref PoolParts
$capacity = PoolMirror->Size
$slot = PoolMirror[-1]->Index
$same = @PoolMirror === @PoolParts
$bytes = PoolMirror[-1]->Size
```

Here the capacity is four, the wrapped slot is three, and both pool
identities compare equal. `$bytes` reads the buffer size in slot three.
`#PoolParts` is shorthand for the capacity and `#PoolParts[-1]` for the
resolved slot. A declared pool defaults to one slot. Pool identities are
valid for comparisons within one script load.

An unassigned FIFO key returns `-1` for `->Index` unless the pool allocates
on a read miss. An ordinary custom resource returns `-2` and a pipeline
slot returns `-3`. `@PoolParts[3]` identifies the resource held in the slot,
so two slots referencing the same resource compare equal.
