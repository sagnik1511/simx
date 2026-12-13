# Client API reference

Choose the order transport based on where the client runs and which
endpoints it can access. Both transports reach the same partition
matching engine.

| Use case | Submit and manage orders | Read results and data |
| --- | --- | --- |
| Co-located process with access to a partition's control sockets | Write New, Cancel, and Replace into the native SHM command ring | Read private results and fills from the SHM response ring. Consume the public SHM ring directly if you own that endpoint. |
| Client using HTTP for discovery and account data | Look up the contract over REST, then send orders over authenticated TCP to its partition | Read immediate private results on the order socket, subscribe to live quotes and trades on the feed socket, and query ingested account and history data over REST. |

- [Co-located shared-memory API](api-colo.md) covers control socket handoff, native records, and a runnable C++ order cycle.
- [TCP order entry](api-rest-tcp.md) covers discovery, login, binary request and response frames, and a runnable Python order cycle.
- [REST endpoint reference](api-rest.md) lists public and authenticated HTTP requests, response examples, errors, and pagination.
- [Public TCP feed](market-data.md) covers quote snapshots, trade frames, and sequence gap recovery.

The current FastAPI service serves read-only data. Order entry uses SHM or
TCP. The [partition routing diagram](partition-services.md) shows how a
contract lookup leads to the partition's separate order and feed ports.

## Order operations

| Operation | Required order values | Effect |
| --- | --- | --- |
| New limit | Instrument, side, price in integer ticks, positive quantity | Matches immediately when marketable. Any remaining quantity can rest. |
| New market | Instrument, side, positive quantity | Takes available liquidity. Unfilled quantity expires. |
| Cancel | Instrument and live exchange order ID | Removes the remaining quantity owned by the participant. |
| Replace | Instrument, live exchange order ID, new limit price and new positive quantity | Keeps the side and exchange order ID. Matches again and queues any remainder at the back of its price level. |

For each operation, supply a client request ID to correlate the result.
Keep IDs distinct among pending commands in your session. Request IDs are
correlation values. The engine can process repeated commands with the
same request ID.

Get the instrument's `price_multiplier` and integer `tick_size` from the [contract reference](api-rest.md#authentication-and-formats).
Divide the display price by the multiplier to obtain an unsigned wire
price. A limit New or Replace is valid when that price is in the engine
range of 0 through 100,000 and is a multiple of `tick_size`.
Off-grid orders return `Rejected` with `EngineRejected`. A rejected
Replace keeps the original order live. Cancel and Replace must target the original instrument, participant, and live
order. Keep the trading session and partition ID with the exchange order
ID. An ID can be reused by a later session or by a different partition.

## Private result semantics

| Status | Code | Meaning |
| --- | ---: | --- |
| Accepted | 1 | A limit order or replacement is working without an immediate fill. |
| PartiallyFilled | 2 | The command filled some quantity. Check working quantity to see how much still rests. |
| Filled | 3 | The submitted or replacement quantity filled entirely. |
| Cancelled | 4 | The remaining quantity was removed. |
| Rejected | 5 | Inspect the rejection reason. |

| Rejection reason | Code | Meaning |
| --- | ---: | --- |
| None | 0 | The command succeeded. |
| InvalidCommand | 1 | An unsupported order field, invalid identity or instrument, or a zero required quantity. |
| UnknownOrder | 2 | A Cancel or Replace targeted an order missing from that book or owned by another participant. |
| EngineRejected | 3 | The engine rejected the operation, for example an out-of-range or off-grid price, or a market order with no executable liquidity. |

`filledQuantity` is the quantity executed by that command. `workingQuantity`
is the quantity still resting on that order. A partially filled market
order and a successful Cancel both have zero working quantity. A rejected
Replace can report the original working quantity when it found the order.

The private stream carries one result per command and one fill for each
side of each execution. A fill identifies your order, instrument, side,
trade, raw unsigned execution price, executed quantity, ingress sequence,
and event time. Fills caused by a command precede its result on the
submitting connection. A resting order can receive fills while its owner
has no command pending.

TCP routes a resting fill to the session that entered the order or last
successfully replaced it. Live fills for a closed session can be recovered
from [authenticated execution history](api-rest.md#list-account-executions)
after ingestion. The public feed reports anonymous trades and quotes.

A successful write confirms transport submission. Wait for the matching
result to confirm the outcome. If a connection drops before a result
arrives, the command's outcome is unknown from that connection. Reconcile
against history when it becomes available before deciding whether to
resend.
