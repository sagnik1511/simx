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
    tick_size_units integer NOT NULL DEFAULT 1 CHECK (tick_size_units BETWEEN 1 AND 100000),
    price_multiplier text NOT NULL DEFAULT '1',
    PRIMARY KEY (trading_date, partition_id, instrument_id),
    UNIQUE (trading_date, instrument_id)
);
DO $$
BEGIN
    IF EXISTS (
        SELECT 1 FROM information_schema.columns
        WHERE table_schema = current_schema() AND table_name = 'contracts'
          AND column_name = 'tick_size' AND data_type = 'text'
    ) THEN
        ALTER TABLE contracts RENAME COLUMN tick_size TO price_multiplier;
    END IF;
END;
$$;
ALTER TABLE contracts ADD COLUMN IF NOT EXISTS tick_size_units integer
    NOT NULL DEFAULT 1 CHECK (tick_size_units BETWEEN 1 AND 100000);
ALTER TABLE contracts ADD COLUMN IF NOT EXISTS price_multiplier text NOT NULL DEFAULT '1';

CREATE INDEX IF NOT EXISTS contracts_by_symbol ON contracts (symbol, trading_date);

CREATE TABLE IF NOT EXISTS journal_checkpoints (
    trading_date date NOT NULL,
    partition_id bigint NOT NULL,
    record_count bigint NOT NULL,
    PRIMARY KEY (trading_date, partition_id)
);
