-- Enforce foreign key constraints on every SQLite connection
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS users (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    username TEXT NOT NULL UNIQUE,
    email TEXT NOT NULL UNIQUE,
    password_hash TEXT NOT NULL DEFAULT '',
    photo_url TEXT NOT NULL DEFAULT '',
    bio TEXT NOT NULL DEFAULT '',
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE IF NOT EXISTS sessions (
    token TEXT PRIMARY KEY,
    user_id INTEGER NOT NULL,
    expires_at INTEGER NOT NULL,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_sessions_user_id ON sessions(user_id);

CREATE TABLE IF NOT EXISTS groups (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    name       TEXT    NOT NULL,
    created_at INTEGER NOT NULL DEFAULT (unixepoch())
);

-- Many-to-many relationship between users and groups
CREATE TABLE IF NOT EXISTS group_members (
    group_id   INTEGER NOT NULL,
    user_id    INTEGER NOT NULL,
    joined_at  INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY (group_id, user_id),
    FOREIGN KEY (group_id) REFERENCES groups(id) ON DELETE CASCADE,
    FOREIGN KEY (user_id)  REFERENCES users(id)  ON DELETE CASCADE
);

-- Parent receipt / expense event (group_id NULL = direct / non-group bill)
CREATE TABLE IF NOT EXISTS bills (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    group_id    INTEGER,
    payer_id    INTEGER NOT NULL,
    total_cents INTEGER NOT NULL CHECK (total_cents > 0),
    split_mode  TEXT    NOT NULL DEFAULT 'equal'
                CHECK (split_mode IN ('equal', 'percent', 'claim')),
    note        TEXT    NOT NULL DEFAULT '',
    created_at  INTEGER NOT NULL DEFAULT (unixepoch()),
    FOREIGN KEY (group_id) REFERENCES groups(id) ON DELETE CASCADE,
    FOREIGN KEY (payer_id) REFERENCES users(id)  ON DELETE RESTRICT
);

-- Used when split_mode = 'percent' (10000 bps = 100.00%)
CREATE TABLE IF NOT EXISTS bill_shares (
    bill_id INTEGER NOT NULL,
    user_id INTEGER NOT NULL,
    bps     INTEGER NOT NULL CHECK (bps >= 0 AND bps <= 10000),
    PRIMARY KEY (bill_id, user_id),
    FOREIGN KEY (bill_id) REFERENCES bills(id) ON DELETE CASCADE,
    FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE RESTRICT
);

-- Used when split_mode = 'claim'
CREATE TABLE IF NOT EXISTS bill_items (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    bill_id     INTEGER NOT NULL,
    name        TEXT    NOT NULL,
    price_cents INTEGER NOT NULL CHECK (price_cents > 0),
    FOREIGN KEY (bill_id) REFERENCES bills(id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS item_claims (
    item_id INTEGER NOT NULL,
    user_id INTEGER NOT NULL,
    PRIMARY KEY (item_id, user_id),
    FOREIGN KEY (item_id) REFERENCES bill_items(id) ON DELETE CASCADE,
    FOREIGN KEY (user_id) REFERENCES users(id)      ON DELETE RESTRICT
);

-- Derived per-borrower obligations generated from a bill's split mode
CREATE TABLE IF NOT EXISTS charges (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    bill_id      INTEGER NOT NULL,
    group_id     INTEGER,
    lender_id    INTEGER NOT NULL,
    borrower_id  INTEGER NOT NULL,
    amount_cents INTEGER NOT NULL CHECK (amount_cents >= 0),
    note         TEXT    NOT NULL DEFAULT '',
    FOREIGN KEY (bill_id)     REFERENCES bills(id)  ON DELETE CASCADE,
    FOREIGN KEY (group_id)    REFERENCES groups(id) ON DELETE CASCADE,
    FOREIGN KEY (lender_id)   REFERENCES users(id)  ON DELETE RESTRICT,
    FOREIGN KEY (borrower_id) REFERENCES users(id)  ON DELETE RESTRICT,
    CHECK (lender_id != borrower_id)
);

-- Actual money sent from one user to another to settle balances
CREATE TABLE IF NOT EXISTS transfers (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    group_id     INTEGER,
    from_user_id INTEGER NOT NULL,
    to_user_id   INTEGER NOT NULL,
    amount_cents INTEGER NOT NULL CHECK (amount_cents > 0),
    note         TEXT    NOT NULL DEFAULT '',
    created_at   INTEGER NOT NULL DEFAULT (unixepoch()),
    FOREIGN KEY (group_id)     REFERENCES groups(id) ON DELETE CASCADE,
    FOREIGN KEY (from_user_id) REFERENCES users(id)  ON DELETE RESTRICT,
    FOREIGN KEY (to_user_id)   REFERENCES users(id)  ON DELETE RESTRICT,
    CHECK (from_user_id != to_user_id)
);

CREATE TABLE IF NOT EXISTS friendships (
    user_low_id  INTEGER NOT NULL,
    user_high_id INTEGER NOT NULL,
    created_at   INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY (user_low_id, user_high_id),
    FOREIGN KEY (user_low_id)  REFERENCES users(id) ON DELETE CASCADE,
    FOREIGN KEY (user_high_id) REFERENCES users(id) ON DELETE CASCADE,
    CHECK (user_low_id < user_high_id)
);

CREATE INDEX IF NOT EXISTS idx_friendships_high ON friendships(user_high_id);

-- Group & general lookup indexes
CREATE INDEX IF NOT EXISTS idx_group_members_user   ON group_members(user_id);
CREATE INDEX IF NOT EXISTS idx_bills_group_id       ON bills(group_id) WHERE group_id IS NOT NULL;
CREATE INDEX IF NOT EXISTS idx_bill_items_bill_id   ON bill_items(bill_id);
CREATE INDEX IF NOT EXISTS idx_item_claims_user_id  ON item_claims(user_id);
CREATE INDEX IF NOT EXISTS idx_charges_bill_id      ON charges(bill_id);
CREATE INDEX IF NOT EXISTS idx_charges_group_pair   ON charges(group_id, borrower_id, lender_id) WHERE group_id IS NOT NULL;
CREATE INDEX IF NOT EXISTS idx_transfers_group_pair ON transfers(group_id, from_user_id, to_user_id) WHERE group_id IS NOT NULL;

-- Direct (non-group) lookup indexes
CREATE INDEX IF NOT EXISTS idx_bills_direct         ON bills(payer_id, created_at) WHERE group_id IS NULL;
CREATE INDEX IF NOT EXISTS idx_charges_direct_pair  ON charges(borrower_id, lender_id) WHERE group_id IS NULL;
CREATE INDEX IF NOT EXISTS idx_transfers_direct_pair ON transfers(from_user_id, to_user_id) WHERE group_id IS NULL;

-- "Remind" nudges sent inside the app (one per sender/recipient per hour).
CREATE TABLE IF NOT EXISTS reminders (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    from_user_id INTEGER NOT NULL,
    to_user_id   INTEGER NOT NULL,
    amount_cents INTEGER NOT NULL DEFAULT 0 CHECK (amount_cents >= 0),
    note         TEXT    NOT NULL DEFAULT '',
    created_at   INTEGER NOT NULL DEFAULT (unixepoch()),
    FOREIGN KEY (from_user_id) REFERENCES users(id) ON DELETE CASCADE,
    FOREIGN KEY (to_user_id)   REFERENCES users(id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_reminders_to ON reminders(to_user_id, created_at);

-- In-app notifications (bell on Home). Amounts are from the recipient's point of view.
CREATE TABLE IF NOT EXISTS notifications (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id      INTEGER NOT NULL,
    actor_id     INTEGER NOT NULL,
    kind         TEXT    NOT NULL CHECK (kind IN ('expense', 'claim', 'payment', 'reminder')),
    group_id     INTEGER NULL,
    bill_id      INTEGER NULL,
    amount_cents INTEGER NOT NULL DEFAULT 0,
    note         TEXT    NOT NULL DEFAULT '',
    created_at   INTEGER NOT NULL DEFAULT (unixepoch()),
    read_at      INTEGER NULL,
    FOREIGN KEY (user_id)  REFERENCES users(id)  ON DELETE CASCADE,
    FOREIGN KEY (actor_id) REFERENCES users(id)  ON DELETE CASCADE,
    FOREIGN KEY (group_id) REFERENCES groups(id) ON DELETE SET NULL,
    FOREIGN KEY (bill_id)  REFERENCES bills(id)  ON DELETE SET NULL
);

CREATE INDEX IF NOT EXISTS idx_notifications_user ON notifications(user_id, created_at);
