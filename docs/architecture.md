# EpsilonDB architecture

An ordered key-value store: a Bε-tree on copy-on-write pages, with a write-ahead log
in front and a Redis-protocol server on top.

```
 redis-cli / any Redis library / epsilondb cli
                     |  RESP over TCP
                server/        one thread per connection
                     |
                  db/DB        readers share the tree, group commit
                 /     \
          wal/Wal     core/BEpsilon      puts, deletes, gets, range scans
             |             |
        wal/WalFile   core/NodeStore     node cache, free pages, superblocks
             |             |
          wal.log     storage/Pager  ->  data.edb
```

The core is header only. `codec/` turns nodes into bytes and back; `utils/` has CRC32.

## The idea: a Bε-tree

A B+tree writes every change all the way down to a leaf, rewriting a whole page for a
few bytes. A Bε-tree gives each internal node a **message buffer**. A write is a
message (`upsert` or `delete`) added to the root's buffer. When a buffer overflows,
the messages for the child that has the most of them move down one level together.
A leaf applies them when they arrive. One page write then carries many changes.

The price is on reads: a lookup has to check the buffer at each level on the way
down. The newest message wins, and higher up is always newer.

```
              [ root: pivots g, p | buffer: put(a), del(q), put(h) ... ]
             /                     |                        \
   [ buffer ... ]           [ buffer ... ]             [ buffer ... ]
    /    |    \              /    |    \                /    |    \
  leaf  leaf  leaf         leaf  leaf  leaf            leaf  leaf  leaf
```

The rules:

- A key equal to a pivot belongs to the child on its right.
- A leaf splits when its encoding no longer fits a page.
- An internal node splits above `max_children`.
- An internal node flushes while its buffer is larger than `buffer_bytes`, always to
  the child with the most messages.
- Nodes are not merged when keys are deleted.

The original design sketch is below. Page pins and BSON values were not built; where
it differs from this text, the text is right.

![Early sketch of the insert path](images/image.png)

## Writing

1. `DB::put` checks the sizes and takes the tree lock.
2. The record is appended to the log buffer and gets a log sequence number (LSN).
3. The message goes into the tree in memory. Changed nodes are marked dirty.
4. The lock is released, and the writer waits until its LSN is on disk.

**Group commit.** The first writer to wait becomes the leader: it writes the log
buffer and calls `fdatasync` without holding any lock that stops others from
appending. Everyone whose record was in that buffer is released by the one sync. A
writer that arrives during a sync waits for the next one. There is no log thread.

`put_async` and `wait_durable` let a caller make a whole batch durable with one wait;
the server uses them for pipelined commands.

With `sync_writes` off, a write returns once the OS has it: it survives a crash of the
database but not a power cut.

## Reading

`get` walks from the root. At each internal node it looks in the buffer first and
returns at once on a hit. Above the leaves it may ask the leaf's Bloom filter whether
the leaf can hold the key at all, and skip reading the leaf if not.

`range_scan` works one leaf at a time: it walks down to the leaf holding the current
position, takes that leaf's entries, applies the buffered messages along the path
from the bottom up, and moves on to the next pivot. A limit therefore bounds the work.

## Checkpoints and copy-on-write

A checkpoint folds the log into the data file. It runs when the log passes
`wal_limit_bytes`, on `SAVE`, and on a clean shutdown.

First the log is synced, so that it is complete on disk before anything is cleared.

1. Every dirty node is written to a **new** page. Its parent then points somewhere
   new, so the parent is rewritten too, up to the root.
2. `fdatasync`.
3. The superblock, holding the new root id, is written to the older of its two slots.
4. `fdatasync`.
5. The pages that were replaced become free, and the log starts over.

## The log's file

The file grows 1 MiB at a time, filled with zeros. A sync then has no new file size or
blocks to record, which roughly doubled syncs per second on ext4.

A checkpoint taken because the log is full **recycles** the file: the next records are
written over the old ones, from the start, so the file is not grown again. A marker
record goes first, and records are numbered without a break, so the log ends at the
first record whose number does not follow on: everything left over from earlier has a
lower number. A checkpoint from `SAVE` or a clean shutdown empties the file instead.

Nothing the current superblock can reach is ever overwritten, so a crash at any point
leaves a complete tree: the old one before step 3, the new one after it. A torn
superblock write is caught by its checksum, and the other slot is used.

The list of free pages is not stored. On open it is everything the tree does not point
to, found by reading the internal nodes (leaves are listed by their parents).

## Recovery

Opening a database picks the newest intact superblock and replays the log on top of
that tree. The log ends at a damaged or half-written record, at zeros, or at a number
that does not follow on; the rest of the file is cut off before anything is appended. Replaying a whole log over a tree that already has it ends at the same
values, which is why the log is synced before a checkpoint: if a power cut undoes the
emptying or recycling of the log, it then does no harm.

If both superblocks are damaged or blank, opening fails rather than starting an empty
database. If one is damaged, the other is used and a warning is printed.

## Node cache

Internal nodes are decoded once and kept in a hash table. A leaf that is only read
is kept as the bytes of its page and searched in place, for gets and range scans; it
is decoded when a write reaches it. Decoding every leaf to find one key was where most
of the time of a read went.

When there is more in memory than the cache allows, a second-chance queue drops
unchanged entries that have not been used since it last looked at them. Dirty nodes
stay until a checkpoint writes them. Each trim looks at a bounded number of entries,
so no single operation pays for a full sweep.

## Concurrency

- A readers-writer lock in `DB`: `get` and range scans share the tree, a write has it
  to itself. A waiting writer goes ahead of new readers, so reads cannot starve it.
- Reads also change the node cache. A separate mutex guards the record of what is in
  memory, held only to look something up or add it, not while a leaf is read from disk
  or searched. Readers get shared pointers, so dropping an entry under them is safe.
- With one mutex around the tree, 4 reading threads managed fewer reads than 1 did
  (233k/s against 568k). Sharing it gave 700k/s, at about 9% off a single thread.
- The log has its own mutex, so appending does not wait for a sync.
- Writers wait for the disk outside the tree lock, which is where group commit gets
  its batching.
- `get` can see a write a moment before it is durable.
- A second process (or a second `DB`) on the same directory is refused with `flock`.

If a write fails half way (a full disk, say), the database refuses both reads and
writes, and reopening it recovers from the data file and the log. A failed log write
is never retried, as the file may end in half a record.

## Server limits

A request may be 16 MiB (64 KiB before `AUTH`), an argument 1 MiB, and one `RANGE`
returns at most 10,000 pairs. Large replies are sent as they are built. A pipeline
shares one log sync.

## On-disk formats

All integers are in the machine's byte order (little endian on x86-64 and ARM64).

**data.edb** is an array of pages of `page_size` bytes. Pages 0 and 1 are the two
superblock slots:

| Field (u64 each) | Meaning |
|---|---|
| magic | `EPSILON1` |
| page_size, max_children, buffer_bytes | the tree's shape, fixed at creation |
| save_number | the higher of the two valid slots wins |
| root_id | page of the root |
| next_page_id | pages at or past this have never been used |
| crc32 | over the fields above |

**A node page:**

```
header:    magic u32 | crc32 u32 | length u32 | page_id u64 | height u64
leaf:      count u32, then  klen u32 | vlen u32 | key | value
internal:  pivots:    count u32, then  klen u32 | key
           children:  count u32, then  page_id u64
           messages:  count u32, then  type u8 | klen u32 | vlen u32 | key | value
```

**wal.log** is a sequence of records:

```
magic u64 | payload length u64 | lsn u64 | crc32 u32 | type u8 | 3 spare bytes
payload:   klen u32 | key | value
```

## Limits

| | |
|---|---|
| Page size | 4 KiB to 64 KiB, a power of two |
| Largest key | page_size / 32, at most 256 bytes |
| Largest value | page_size / 4 (4 KiB at the default page size) |

## What is not here

Transactions over several keys, replication, TLS, compression, merging of nearly
empty nodes and a stored free list.
