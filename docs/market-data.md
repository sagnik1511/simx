# Public TCP market data

`market-data-distributor` consumes the matching worker's public SHM ring and
fans out trades and top-of-book quotes over a separate TCP port. It reads
one matching-engine partition. Feed sequences, gaps, and snapshots are
local to that partition. Future partitions can have independent streams.

Follow the [matching gateway run guide](matching-gateway.md#run-locally) to
start the matching worker, then run the distributor with the same public
control socket. The listener binds to IPv4 loopback. Connect to the printed
port and read the stream without sending orders or credentials.

```sh
./bin/market-data-distributor "$control_dir/market" 9001
```

## Sequence and recovery

1. A new connection receives Snapshot Begin, one Snapshot Quote per
   instrument, and Snapshot End. All snapshot records carry the same
   sequence. Apply the snapshot as a replacement when Snapshot End arrives.
2. Live Trade and Quote frames advance by one sequence each. A quote
   replaces the best bid and ask for its instrument. A side with zero
   quantity is empty.
3. If the upstream SHM ring loses events, the distributor sends a Gap and a
   fresh quote snapshot. The Gap gives the first skipped sequence and the
   snapshot watermark. The distributor resumes live updates above that
   watermark. It can detect a gap at the tail even when trading stops.
4. Reconnect after a socket failure or unexpected sequence. Every connection
   starts with a fresh snapshot. Quote recovery restores top of book.
   Missed trades remain unavailable because the feed has no trade replay.

[![A subscriber sees sequence 100, then a gap through 103, a quote snapshot at 103, and live sequence 104.](diagrams/feed-recovery.svg)](diagrams/feed-recovery.svg)

The matching worker records quote state even when the live ring fills.
Subscriber writes are nonblocking. With multiple subscribers, the distributor
checks TCP readiness on a 25 µs cadence and keeps consuming SHM events between
checks. It coalesces live frames for up to a nominal 12 µs window or until its
batch reaches 3,264 bytes. With a single subscriber it sends each available
batch immediately. When its SHM ring is empty, that distributor can wait
for a wake-up on the existing Unix control socket. The matching worker sends
one nonblocking notification when a waiting distributor has work. The
four-subscriber polling and batching path uses no wake-up notifications. It disconnects a subscriber that exceeds
64 KiB of queued output. The private order and reply
rings have their own gateway and remain outside this feed. The current
matching process accepts one distributor attachment per session. Replacing
the distributor process requires restarting the matching session. Rebuild
the matching worker and distributor together for the updated public SHM ABI.

[![One subscriber gets live frames without a coalescing delay and can wake when new data arrives. Multiple subscribers use a socket poll cadence and coalesce live frames.](diagrams/public-feed-send-paths.svg)](diagrams/public-feed-send-paths.svg)

## Wire format

Every frame begins with a one-byte type. The type determines the complete
wire length. Integers are unsigned and big-endian. Prices use
[unscaled wire units](api-rest.md#authentication-and-formats). Clients
multiply them by the contract's `price_multiplier` for display.
Times are Unix epoch nanoseconds. Snapshot Quote uses the last quote's timestamp, or zero for
an instrument that has never quoted.

| Type | Frame bytes | Remaining fields in order |
|---|---:|---|
| 1 Trade | 35 | Sequence (8), time (8), instrument (2), price (8), quantity (8) |
| 2 Quote | 51 | Sequence (8), time (8), instrument (2), bid price (8), bid quantity (8), ask price (8), ask quantity (8) |
| 3 Snapshot Begin | 9 | Snapshot sequence (8) |
| 4 Snapshot Quote | 51 | Same fields as Quote with the snapshot sequence |
| 5 Snapshot End | 9 | Snapshot sequence (8) |
| 6 Gap | 17 | First skipped sequence (8), snapshot sequence (8) |

Public frames contain no participant, session, request, or order IDs.

## Subscribe from Python

Start the public distributor on port 9001, then run this frame reader.
It prints the type and its decoded fields. The sequence and snapshot rules
above describe how to maintain a local quote cache.

```python
import socket
import struct

formats = {1: "!QQHQQ", 2: "!QQH4Q", 3: "!Q", 4: "!QQH4Q", 5: "!Q", 6: "!QQ"}

with socket.create_connection(("127.0.0.1", 9001)) as client, client.makefile("rb") as feed:
    while kind := feed.read(1):
        fmt = formats[kind[0]]
        payload = feed.read(struct.calcsize(fmt))
        if len(payload) != struct.calcsize(fmt):
            raise EOFError("Public connection closed during a frame")
        print(kind[0], *struct.unpack(fmt, payload))
```

Run `make run-market-data-test` from the repository root. The integration
test exercises two subscribers, late join, an upstream gap caused by a full
ring, recovered quotes, resumed live events, and private replies during the
gap.
