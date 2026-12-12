CREATE TABLE IF NOT EXISTS trades (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    journal_seq bigint NOT NULL,
    trade_id numeric(20, 0) NOT NULL,
    event_ns bigint NOT NULL,
    instrument_id integer NOT NULL,
    price_ticks numeric(20, 0) NOT NULL,
    quantity numeric(20, 0) NOT NULL,
    PRIMARY KEY (trading_date, partition_id, journal_seq)
);
CREATE INDEX IF NOT EXISTS trades_by_contract
    ON trades (trading_date, partition_id, instrument_id, journal_seq);

CREATE TABLE IF NOT EXISTS quotes (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    journal_seq bigint NOT NULL,
    feed_sequence numeric(20, 0) NOT NULL,
    event_ns bigint NOT NULL,
    instrument_id integer NOT NULL,
    bid_price_ticks numeric(20, 0) NOT NULL,
    bid_quantity numeric(20, 0) NOT NULL,
    ask_price_ticks numeric(20, 0) NOT NULL,
    ask_quantity numeric(20, 0) NOT NULL,
    PRIMARY KEY (trading_date, partition_id, journal_seq)
);
CREATE INDEX IF NOT EXISTS quotes_by_contract
    ON quotes (trading_date, partition_id, instrument_id, journal_seq);

CREATE TABLE IF NOT EXISTS contract_totals (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    instrument_id integer NOT NULL,
    ltp numeric(20, 0) NOT NULL,
    traded_quantity numeric NOT NULL,
    ttv numeric NOT NULL,
    last_trade_ns bigint NOT NULL,
    last_journal_seq bigint NOT NULL,
    PRIMARY KEY (trading_date, partition_id, instrument_id)
);
