# Single-partition architecture

One matching worker owns the books and processes commands in ingress order.
The TCP order gateway owns authenticated client sessions. A separate public
distributor owns the public feed connections. Each shared-memory ring has
one producer and one consumer.

[![Single-partition map showing separate command, private reply and public feed paths](diagrams/partition-flow.svg)](diagrams/partition-flow.svg)

## One command through the exchange

The gateway supplies the authenticated participant and exact session identity.
The worker assigns order IDs for New, checks ownership on Cancel and Replace,
and returns one result per command. Trades also generate a raw-price fill for
each owner. Public messages carry instrument, price, volume, and feed metadata.

[![A New order starts at a logged-in client and fans out to a private result, private fills on execution, and public events](diagrams/command-flow.svg)](diagrams/command-flow.svg)

## Queue lifecycle

A SHM consumer advances the read position when it copies a record. The
producer reuses the slot when its write position wraps. Private commands and
events use backpressure when a ring fills. Late replies for a disconnected
session are discarded when read by the gateway.

The public ring can drop new events under backpressure. The producer still
updates the sequence watermark and quote snapshot. The distributor can
detect a gap even if no further live event arrives.

[![Public feed recovery example with live sequence 100, a gap through 103, a quote snapshot at 103 and live sequence 104](diagrams/feed-recovery.svg)](diagrams/feed-recovery.svg)

A snapshot restores current top-of-book quotes. Historical trades are
available through [PostgreSQL-backed REST](postgres-history.md#historical-rest-queries).
At session shutdown a clean drain
consumes queued orders while the private result consumer remains connected.
The next matching session creates fresh rings and loads opening LTP.

See the [SHM protocol](order-shm.md), [public recovery rules](market-data.md#sequence-and-recovery),
[session startup commands](matching-gateway.md#run-locally),
and [routing across partitions](partition-services.md).
