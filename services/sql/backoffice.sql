CREATE TABLE IF NOT EXISTS participants (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    participant_id bigint NOT NULL,
    PRIMARY KEY (trading_date, partition_id, participant_id)
);

CREATE TABLE IF NOT EXISTS order_events (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    journal_seq bigint NOT NULL,
    ingress_sequence numeric(20, 0) NOT NULL,
    response_ns bigint NOT NULL,
    instrument_id integer NOT NULL,
    participant_id bigint NOT NULL,
    session_id bigint NOT NULL,
    request_id numeric(20, 0) NOT NULL,
    requested_order_id numeric(20, 0) NOT NULL,
    order_id numeric(20, 0) NOT NULL,
    action smallint NOT NULL,
    side smallint NOT NULL,
    kind smallint NOT NULL,
    price_ticks numeric(20, 0) NOT NULL,
    quantity numeric(20, 0) NOT NULL,
    status smallint NOT NULL,
    reject_reason smallint NOT NULL,
    filled_quantity numeric(20, 0) NOT NULL,
    working_quantity numeric(20, 0) NOT NULL,
    gateway_receive_ns bigint NOT NULL,
    PRIMARY KEY (trading_date, partition_id, journal_seq)
);
CREATE INDEX IF NOT EXISTS order_events_by_account
    ON order_events (participant_id, trading_date, partition_id, journal_seq);

CREATE TABLE IF NOT EXISTS executions (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    journal_seq bigint NOT NULL,
    side smallint NOT NULL,
    trade_id numeric(20, 0) NOT NULL,
    event_ns bigint NOT NULL,
    instrument_id integer NOT NULL,
    price_ticks numeric(20, 0) NOT NULL,
    quantity numeric(20, 0) NOT NULL,
    participant_id bigint NOT NULL,
    order_id numeric(20, 0) NOT NULL,
    aggressor_ingress_sequence numeric(20, 0) NOT NULL,
    PRIMARY KEY (trading_date, partition_id, journal_seq, side)
);
CREATE INDEX IF NOT EXISTS executions_by_account
    ON executions (participant_id, trading_date, partition_id, journal_seq, side);

CREATE TABLE IF NOT EXISTS positions (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    participant_id bigint NOT NULL,
    instrument_id integer NOT NULL,
    bought_quantity numeric NOT NULL,
    sold_quantity numeric NOT NULL,
    PRIMARY KEY (trading_date, partition_id, participant_id, instrument_id)
);
CREATE INDEX IF NOT EXISTS positions_by_account ON positions (participant_id, trading_date, partition_id);
