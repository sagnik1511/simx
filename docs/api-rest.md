# REST API reference

[Client API overview](api-reference.md) · [TCP order entry](api-rest-tcp.md#authenticate-and-send-orders-over-tcp) · [Co-located SHM](api-colo.md)

Start the [configured REST service](partition-services.md#start-one-or-more-partitions).
The default local base URL is `http://127.0.0.1:8000`. The examples
use that base URL and an ALPHA session dated December 13, 2026. The running
server exposes its OpenAPI description at `/openapi.json` and interactive
reference at `/docs`.

REST reads from PostgreSQL. Use the private [TCP or SHM order result](api-reference.md#private-result-semantics)
for the immediate matching outcome and the [public TCP feed](market-data.md)
for live quotes and trades. To submit, cancel, or replace an order, use
[TCP order entry](api-rest-tcp.md#authenticate-and-send-orders-over-tcp)
or the [SHM command ring](api-colo.md#native-order-and-result-records).

## Authentication and formats

| Access | Request requirements |
| --- | --- |
| Public | No credentials. Applies to partitions, contracts, sessions, trades, and quotes. |
| Private | `Authorization: Bearer <token>`, using your 32-byte participant token as 64 hex characters. The token determines the participant. Successful private responses have `Cache-Control: no-store`. |

Set `SIMX_TOKEN` to your own hexadecimal participant token for the
authenticated shell examples.

Orders, trade prices, and quotes use unsigned integer price units.
Field names such as `price_ticks` are retained. Each live or historical
contract returns these fields:

| Field | Type | Meaning |
| --- | --- | --- |
| `price_multiplier` | Decimal string | Display value of one price unit. Multiply wire prices by this value. |
| `tick_size` | Positive integer | Smallest price increment in unsigned wire units. |

With `price_multiplier: "0.01"` and `tick_size: 5`, the display step
is `0.05`. A price of `505` displays as `5.05`.
A limit New or Replace at `501` is off-grid. Clients use exact decimal arithmetic
to convert a user-entered price before submitting an unsigned integer. Traded value
(`ttv`) is the sum of wire price times executed quantity. Multiply it by
`price_multiplier` to get displayed traded value.

The endpoint responses below illustrate a unit-step contract. Its
`price_multiplier` is `"0.05"`, so its displayed tick size is also `"0.05"`.
Unix epoch timestamps are nanoseconds. Use a lossless JSON parser for
timestamps and other integers that may exceed the safe integer range in
your client language. Current endpoints use `YYYYMMDD` in responses.
Historical endpoints accept and return `YYYY-MM-DD`.

## Reference data

Contract summaries return the same partition ID and TCP ports inside
`partition` and at the top level. Route by partition and send its
`instrument_id` with orders. A recorded session can be `unavailable`,
`open`, or `closed`. Routing is available before open. LTP, traded
quantity, traded value, and last trade time are null while unavailable.
After open, LTP starts at the opening price and `traded_quantity` and
`ttv` start at zero. `last_trade_ns` stays null until the first trade.
`counters_at_limit` is a compatibility field and currently returns false.

### List partitions

**GET** `/v1/partitions` · **Public**

Returns configured partitions and their symbols for the REST instance’s trading date. No parameters.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/partitions"
```

**200 response**

```json
[
  {
    "partition_id": 3,
    "order_port": 59980,
    "feed_port": 59981,
    "symbols": [
      "ALPHA"
    ],
    "trading_date": "20261213"
  }
]
```

### List contracts

**GET** `/v1/contracts` · **Public**

Returns contract summaries ordered by partition and instrument. No parameters.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/contracts"
```

**200 response**

```json
[
  {
    "symbol": "ALPHA",
    "instrument_id": 0,
    "partition_id": 3,
    "order_port": 59980,
    "feed_port": 59981,
    "partition": {
      "partition_id": 3,
      "order_port": 59980,
      "feed_port": 59981
    },
    "trading_date": "20261213",
    "session_state": "open",
    "tick_size": 1,
    "price_multiplier": "0.05",
    "ltp": 101,
    "traded_quantity": 2,
    "ttv": 202,
    "last_trade_ns": 1797138774935775000,
    "counters_at_limit": false
  }
]
```

### Get contract

**GET** `/v1/contracts/{symbol}` · **Public**

`symbol` is a required, case-insensitive path parameter. Returns HTTP 404 if it is unknown.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/contracts/ALPHA"
```

**200 response**

```json
{
  "symbol": "ALPHA",
  "instrument_id": 0,
  "partition_id": 3,
  "order_port": 59980,
  "feed_port": 59981,
  "partition": {
    "partition_id": 3,
    "order_port": 59980,
    "feed_port": 59981
  },
  "trading_date": "20261213",
  "session_state": "open",
  "tick_size": 1,
  "price_multiplier": "0.05",
  "ltp": 101,
  "traded_quantity": 2,
  "ttv": 202,
  "last_trade_ns": 1797138774935775000,
  "counters_at_limit": false
}
```

## Account data

### Get current account positions

**GET** `/v1/accounts/me` · **Bearer**

No parameters. Returns session states and positions with recorded fills for the authenticated participant. Returns HTTP 503 if any configured partition has not opened.

**Request**

```sh
curl -sS -H "Authorization: Bearer $SIMX_TOKEN" \
  "http://127.0.0.1:8000/v1/accounts/me"
```

**200 response**

```json
{
  "participant_id": 7,
  "trading_date": "20261213",
  "partitions": [
    {
      "partition_id": 3,
      "session_state": "open"
    }
  ],
  "positions": [
    {
      "partition_id": 3,
      "instrument_id": 0,
      "bought_quantity": 2,
      "sold_quantity": 0,
      "net_quantity": 2,
      "symbol": "ALPHA",
      "counters_at_limit": false
    }
  ]
}
```

## Historical reads

Every history route requires `trading_date` in ISO date form. Symbol
lookups are case-insensitive within the requested date.

### Pagination

| Routes | Optional parameters | Next page |
| --- | --- | --- |
| Trades and quotes | `after_seq` (default 0) and `limit` (default 100, range 1–1,000) | Set `after_seq` to the last row's `journal_seq`. The next page contains rows strictly above that value for the same symbol and date. |
| Private order events and executions | `offset` (default 0) and `limit` (default 100, range 1–1,000) | Add the number of rows returned to `offset`. Results are ordered by partition and journal sequence. Executions break ties by side. Use a closed, fully ingested session for stable offset paging. |

Both `after_seq` and `offset` must be nonnegative. A page may be empty.
The public feed's `feed_sequence` and the HTTP `journal_seq` are
separate counters.

### List archived sessions

**GET** `/v1/history/sessions` · **Public**

Required query parameter `trading_date`. `closed_ns` is null until a clean close record is ingested.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/history/sessions?trading_date=2026-12-13"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "opened_ns": 1797138774516439000,
    "closed_ns": null
  }
]
```

### List archived contracts

**GET** `/v1/history/contracts` · **Public**

Required query parameter `trading_date`. Returns archived instruments with their opening LTP.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/history/contracts?trading_date=2026-12-13"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "instrument_id": 0,
    "symbol": "ALPHA",
    "opening_ltp": 0,
    "tick_size": 1,
    "price_multiplier": "0.05"
  }
]
```

### Get archived contract

**GET** `/v1/history/contracts/{symbol}` · **Public**

Required path parameter `symbol` (case-insensitive) and query parameter `trading_date`. Returns HTTP 404 for a missing contract on that date.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/history/contracts/ALPHA?trading_date=2026-12-13"
```

**200 response**

```json
{
  "trading_date": "2026-12-13",
  "partition_id": 3,
  "instrument_id": 0,
  "symbol": "ALPHA",
  "opening_ltp": 0,
  "tick_size": 1,
  "price_multiplier": "0.05",
  "ltp": 101,
  "traded_quantity": 2,
  "ttv": 202,
  "last_trade_ns": 1797138774935775000
}
```

### List trades

**GET** `/v1/history/trades` · **Public**

Required query parameters `symbol` and `trading_date`. Optional `after_seq` and `limit`. Public records contain no participant or order IDs.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/history/trades?trading_date=2026-12-13&symbol=ALPHA&limit=1&after_seq=0"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "journal_seq": 13,
    "event_ns": 1797138774935775000,
    "instrument_id": 0,
    "trade_id": 1,
    "price_ticks": 101,
    "quantity": 2
  }
]
```

### List quotes

**GET** `/v1/history/quotes` · **Public**

Required query parameters `symbol` and `trading_date`. Optional `after_seq` and `limit`. `feed_sequence` identifies the live event. A side with zero quantity is empty.

**Request**

```sh
curl -sS "http://127.0.0.1:8000/v1/history/quotes?trading_date=2026-12-13&symbol=ALPHA&limit=1&after_seq=0"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "journal_seq": 6,
    "event_ns": 1797138774885069000,
    "instrument_id": 0,
    "feed_sequence": 1,
    "bid_price_ticks": 100,
    "bid_quantity": 10,
    "ask_price_ticks": 0,
    "ask_quantity": 0
  }
]
```

### List account order events

**GET** `/v1/history/accounts/me/orders` · **Bearer**

Required query parameter `trading_date`. Optional `offset` and `limit`. The result includes the submitted fields
and [matching outcome](api-reference.md#private-result-semantics).
`gateway_receive_ns` is producer-side monotonic time.

**Request**

```sh
curl -sS -H "Authorization: Bearer $SIMX_TOKEN" \
  "http://127.0.0.1:8000/v1/history/accounts/me/orders?trading_date=2026-12-13&limit=1&offset=0"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "journal_seq": 5,
    "ingress_sequence": 1,
    "response_ns": 1797138774885069000,
    "instrument_id": 0,
    "participant_id": 7,
    "session_id": 1,
    "request_id": 1,
    "requested_order_id": 0,
    "order_id": 1,
    "action": 1,
    "side": 1,
    "kind": 1,
    "price_ticks": 100,
    "quantity": 10,
    "status": 1,
    "reject_reason": 0,
    "filled_quantity": 0,
    "working_quantity": 10,
    "gateway_receive_ns": 2149231990691125
  }
]
```

### List account executions

**GET** `/v1/history/accounts/me/executions` · **Bearer**

Required query parameter `trading_date`. Optional `offset` and `limit`. `side` is 1 for Buy or 2 for Sell. Both resting and aggressing executions can appear in the authenticated participant’s history.

**Request**

```sh
curl -sS -H "Authorization: Bearer $SIMX_TOKEN" \
  "http://127.0.0.1:8000/v1/history/accounts/me/executions?trading_date=2026-12-13&limit=1&offset=0"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "journal_seq": 13,
    "side": 1,
    "trade_id": 1,
    "event_ns": 1797138774935775000,
    "instrument_id": 0,
    "price_ticks": 101,
    "quantity": 2,
    "participant_id": 7,
    "order_id": 3,
    "aggressor_ingress_sequence": 5
  }
]
```

### List archived account positions

**GET** `/v1/history/accounts/me/positions` · **Bearer**

Required query parameter `trading_date`. Returns buy, sell, and net filled quantity grouped by partition and instrument.

**Request**

```sh
curl -sS -H "Authorization: Bearer $SIMX_TOKEN" \
  "http://127.0.0.1:8000/v1/history/accounts/me/positions?trading_date=2026-12-13"
```

**200 response**

```json
[
  {
    "trading_date": "2026-12-13",
    "partition_id": 3,
    "instrument_id": 0,
    "bought_quantity": 2,
    "sold_quantity": 0,
    "net_quantity": 2
  }
]
```

## HTTP errors

| Status | Meaning |
| --- | --- |
| 401 | Missing or invalid bearer token. The response includes `WWW-Authenticate: Bearer`. |
| 404 | Contract lookup found no matching symbol on the requested day. |
| 422 | Request parameters are missing or invalid. Check the array in `detail` for the parameters that failed validation. |
| 503 | PostgreSQL history is unavailable, or current account data is waiting for partitions to open. |

For example, an unknown current contract returns HTTP 404 with this
JSON body.

```json
{
  "detail": "Unknown contract"
}
```

**401 response — Missing bearer token**

```json
{
  "detail": "Valid participant bearer token required"
}
```

**422 response — Missing symbol and date on a trades request**

```json
{
  "detail": [
    {
      "type": "missing",
      "loc": [
        "query",
        "symbol"
      ],
      "msg": "Field required",
      "input": null
    },
    {
      "type": "missing",
      "loc": [
        "query",
        "trading_date"
      ],
      "msg": "Field required",
      "input": null
    }
  ]
}
```
