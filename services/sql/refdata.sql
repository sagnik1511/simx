CREATE TABLE IF NOT EXISTS partitions (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    order_port integer NOT NULL,
    feed_port integer NOT NULL,
    PRIMARY KEY (trading_date, partition_id)
);

CREATE TABLE IF NOT EXISTS sessions (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    opened_ns bigint,
    closed_ns bigint,
    PRIMARY KEY (trading_date, partition_id)
);

CREATE TABLE IF NOT EXISTS contracts (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    instrument_id integer NOT NULL,
    symbol text NOT NULL,
    opening_ltp numeric(20, 0),
    PRIMARY KEY (trading_date, partition_id, instrument_id),
    UNIQUE (trading_date, instrument_id)
);
CREATE INDEX IF NOT EXISTS contracts_by_symbol ON contracts (symbol, trading_date);

CREATE TABLE IF NOT EXISTS journal_checkpoints (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    record_count bigint NOT NULL,
    PRIMARY KEY (trading_date, partition_id)
);
