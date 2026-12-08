-- organizer.sql - schemat ~/.7a/organizer.db (7atodo, 7acal, 7anotify -db,
-- 7async) dla nowej, pustej bazy. Zaklada go "7aconfigurator -f":
--
--     sqlite3 ~/.7a/organizer.db < organizer.sql
--
-- KOPIA migracji 1-3 z organizer/store.c (repo 7afilm-tui, 7aorganizer-tui)
-- - przy nowej migracji tam trzeba zmienic tez ten plik i ORGANIZER_SCHEMA
-- w utils/7atodo.c, 7acal.c i 7async.c. Kolumny w tej samej kolejnosci co
-- po ALTER TABLE w migracjach, user_version = numer ostatniej migracji, wiec
-- 7aorganizer-tui uzna baze za aktualna i niczego nie powtorzy.

BEGIN;

CREATE TABLE todos (
 id          INTEGER PRIMARY KEY AUTOINCREMENT,
 title       TEXT NOT NULL,
 description TEXT,
 priority    INTEGER NOT NULL DEFAULT 2 CHECK(priority IN (1,2,3)),
 status      TEXT NOT NULL DEFAULT 'open' CHECK(status IN ('open','done')),
 created_at  TEXT DEFAULT (datetime('now')),
 updated_at  TEXT DEFAULT (datetime('now')),
 done_at     TEXT,
 uuid        TEXT
);

CREATE TABLE calendar_entries (
 id                 INTEGER PRIMARY KEY AUTOINCREMENT,
 title              TEXT NOT NULL,
 description        TEXT,
 entry_date         TEXT,
 entry_time         TEXT CHECK(entry_time GLOB '[0-2][0-9]:[0-5][0-9]'),
 duration_min       INTEGER CHECK(duration_min > 0),
 recurrence_type    TEXT
     CHECK(recurrence_type IN ('daily','weekly','monthly','yearly')),
 recurrence_weekday INTEGER,
 recurrence_day     INTEGER,
 recurrence_month   INTEGER,
 todo_id            INTEGER REFERENCES todos(id) ON DELETE SET NULL,
 created_at         TEXT DEFAULT (datetime('now')),
 uuid               TEXT,
 updated_at         TEXT,
 CHECK ((entry_date IS NOT NULL AND recurrence_type IS NULL)
     OR (entry_date IS NULL AND recurrence_type IS NOT NULL)),
 CHECK (recurrence_type IS NOT 'weekly'
     OR COALESCE(recurrence_weekday, 0) BETWEEN 1 AND 7),
 CHECK (recurrence_type NOT IN ('monthly','yearly')
     OR COALESCE(recurrence_day, 0) BETWEEN 1 AND 31),
 CHECK (recurrence_type IS NOT 'yearly'
     OR COALESCE(recurrence_month, 0) BETWEEN 1 AND 12)
);

CREATE INDEX calendar_entries_date ON calendar_entries(entry_date);
CREATE INDEX calendar_entries_todo ON calendar_entries(todo_id);
CREATE UNIQUE INDEX todos_uuid ON todos(uuid);
CREATE UNIQUE INDEX calendar_entries_uuid ON calendar_entries(uuid);

CREATE TABLE deleted_items (
 uuid       TEXT PRIMARY KEY,
 kind       TEXT NOT NULL CHECK(kind IN ('todo','entry')),
 deleted_at TEXT NOT NULL
);

-- SYNC_TRIGGERS ze store.c: nowy wiersz dostaje uuid (UUID v4), zmieniony
-- nowe updated_at (chyba ze pisarz ustawil je sam - 7async), usuniety
-- zostawia uuid w deleted_items.
CREATE TRIGGER todos_new AFTER INSERT ON todos
 WHEN NEW.uuid IS NULL BEGIN
  UPDATE todos SET uuid = lower(hex(randomblob(4))) || '-' || lower(hex(randomblob(2))) || '-4' || substr(lower(hex(randomblob(2))), 2) || '-' || substr('89ab', 1 + (abs(random()) % 4), 1) || substr(lower(hex(randomblob(2))), 2) || '-' || lower(hex(randomblob(6))),
   updated_at = COALESCE(updated_at, datetime('now')) WHERE id = NEW.id;
 END;
CREATE TRIGGER todos_touch AFTER UPDATE ON todos
 WHEN NEW.updated_at IS OLD.updated_at AND NEW.uuid IS OLD.uuid BEGIN
  UPDATE todos SET updated_at = datetime('now') WHERE id = NEW.id;
 END;
CREATE TRIGGER todos_gone AFTER DELETE ON todos
 WHEN OLD.uuid IS NOT NULL BEGIN
  INSERT OR IGNORE INTO deleted_items (uuid, kind, deleted_at)
  VALUES (OLD.uuid, 'todo', datetime('now'));
 END;

CREATE TRIGGER calendar_entries_new AFTER INSERT ON calendar_entries
 WHEN NEW.uuid IS NULL BEGIN
  UPDATE calendar_entries SET uuid = lower(hex(randomblob(4))) || '-' || lower(hex(randomblob(2))) || '-4' || substr(lower(hex(randomblob(2))), 2) || '-' || substr('89ab', 1 + (abs(random()) % 4), 1) || substr(lower(hex(randomblob(2))), 2) || '-' || lower(hex(randomblob(6))),
   updated_at = COALESCE(updated_at, datetime('now')) WHERE id = NEW.id;
 END;
CREATE TRIGGER calendar_entries_touch AFTER UPDATE ON calendar_entries
 WHEN NEW.updated_at IS OLD.updated_at AND NEW.uuid IS OLD.uuid BEGIN
  UPDATE calendar_entries SET updated_at = datetime('now') WHERE id = NEW.id;
 END;
CREATE TRIGGER calendar_entries_gone AFTER DELETE ON calendar_entries
 WHEN OLD.uuid IS NOT NULL BEGIN
  INSERT OR IGNORE INTO deleted_items (uuid, kind, deleted_at)
  VALUES (OLD.uuid, 'entry', datetime('now'));
 END;

PRAGMA user_version = 3;

COMMIT;
