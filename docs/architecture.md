# Single-partition architecture

One matching worker owns the books and processes commands in ingress order.
The TCP order gateway owns authenticated client sessions. A separate public
distributor owns the public feed connections. Each shared-memory ring has
one producer and one consumer.

```mermaid
flowchart LR
    OrderClient["Order client"]
    Gateway["TCP order gateway"]
    Orders[("SHM orders")]
    Worker["Matching worker"]
    Results[("SHM private results")]
    Market[("SHM public market data")]
    Publisher["Public TCP distributor"]
    Subscriber["Public subscribers"]

    OrderClient -->|Login and orders| Gateway
    Gateway -->|Private replies| OrderClient
    Gateway --> Orders --> Worker
    Worker --> Results --> Gateway
    Worker --> Market --> Publisher --> Subscriber
```

## One command through the exchange

The gateway supplies the authenticated participant and exact session identity.
The worker assigns order IDs for New, checks ownership on Cancel and Replace,
and returns one result per command. Public messages carry instrument, price,
volume, and feed metadata.

```mermaid
sequenceDiagram
    participant C as Order client
    participant G as Order gateway
    participant W as Matching worker
    participant P as Public distributor
    participant S as Public subscriber

    C->>G: Login
    G-->>C: Login ACK
    C->>G: New, Cancel, or Replace
    G->>W: SHM command with ingress sequence
    W->>W: Validate and apply command
    par Private result
        W->>G: Correlated result via private SHM
        G-->>C: Reply on the originating session
    and Public events when generated
        W->>P: Trades and top-of-book updates via public SHM
        P-->>S: Sequenced TCP frames
    end
```

## Queue lifecycle

A SHM consumer advances the read position when it copies a record. The
producer reuses the slot when its write position wraps. Private commands and
results use backpressure when a ring fills. Late replies for a disconnected
session are discarded when read by the gateway.

The public ring can drop new events under backpressure. The producer still
updates the sequence watermark and quote snapshot. The distributor can
detect a gap even if no further live event arrives.

```mermaid
sequenceDiagram
    participant W as Matching worker
    participant M as Public SHM
    participant P as Public distributor
    participant S as Public subscriber

    W->>M: Publish live events through sequence N
    M-->>P: Read events through N
    P->>S: Forward live events through N
    Note over W,M: Public ring fills and drops updates
    W->>M: Update the quote snapshot and watermark
    P->>M: Read committed state at S
    M-->>P: Quote snapshot and watermark at S
    P->>S: Gap notice and snapshot at S
    S->>S: Replace cached quotes
    P->>S: Resume live events from S + 1
```

A snapshot restores current top-of-book quotes. Trade replay is a separate
capability and is currently unavailable. At session shutdown a clean drain
consumes queued orders while the private result consumer remains connected.
The next matching session creates fresh rings and loads opening LTP.

See the [SHM protocol](order-shm.md), [public recovery rules](market-data.md#sequence-and-recovery),
and [session startup commands](matching-gateway.md#run-locally).
